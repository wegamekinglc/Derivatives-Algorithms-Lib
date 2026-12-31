#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

#include <dal/math/aad/aad.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/gsr.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        using Dal::AAD::Adjoint;
        using Dal::AAD::Clear;
        using Dal::AAD::Mark;
        using Dal::AAD::NewRecording;
        using Dal::AAD::Number_;
        using Dal::AAD::PropagateMarkToStart;
        using Dal::AAD::PropagateToMark;
        using Dal::AAD::PropagateToStart;
        using Dal::AAD::PutOnTape;
        using Dal::AAD::RewindToMark;
        using Dal::AAD::Tape;
        using Dal::AAD::Value;

        String_ LowerAscii(const String_& input) {
            std::string out(input.begin(), input.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateRiskGenerator(const XvaSimulationSettings_& settings, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAscii(settings.rsg_);
            if (rsg == "mrg32") {
                auto gen = New(RNGType_("MRG32"), settings.seed_, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "irn") {
                auto gen = New(RNGType_("IRN"), settings.seed_, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(settings.seed_), true, false);
            THROW("InvalidXvaSimulationSettings: unsupported rsg '" + settings.rsg_ + "'");
        }

        Number_ DotActive(const Vector_<Number_>& lhs, const Vector_<Number_>& rhs) {
            Number_ sum(0.0);
            for (size_t i = 0; i < lhs.size(); ++i)
                sum += lhs[i] * rhs[i];
            return sum;
        }

        Number_ QuadraticActive(const Vector_<Number_>& v, const Matrix_<Number_>& m) {
            Number_ sum(0.0);
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    sum += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return sum;
        }

        Number_ BilinearActive(const Vector_<Number_>& lhs, const Matrix_<Number_>& m, const Vector_<Number_>& rhs) {
            Number_ sum(0.0);
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    sum += lhs[static_cast<size_t>(i)] * m(i, j) * rhs[static_cast<size_t>(j)];
            return sum;
        }

        Vector_<Number_> DiffActive(const Vector_<Number_>& lhs, const Vector_<Number_>& rhs) {
            Vector_<Number_> out(lhs.size(), Number_(0.0));
            for (size_t i = 0; i < lhs.size(); ++i)
                out[i] = lhs[i] - rhs[i];
            return out;
        }

        Number_ SmoothPositivePart(const Number_& x, double eps) {
            const double v = Value(x);
            if (eps <= 0.0)
                return v > 0.0 ? x : Number_(0.0);
            if (v >= eps)
                return x;
            if (v <= -eps)
                return Number_(0.0);
            const Number_ shifted = x + Number_(eps);
            return (shifted * shifted) / Number_(4.0 * eps);
        }

        Number_ SmoothNegativePart(const Number_& x, double eps) {
            // min(x, 0) = -max(-x, 0).
            return -SmoothPositivePart(-x, eps);
        }

        struct ActiveStep_ {
            Vector_<Number_> loading_;
            Vector_<Number_> stateVol_;
            Vector_<Number_> normals_;
            Number_ bridgeVol_ = Number_(0.0);
            Number_ drift_ = Number_(0.0);
        };

        struct ActiveBond_ {
            Vector_<Number_> loading_;
            Number_ intercept_ = Number_(0.0);
        };

        Number_ EvalActiveBond(const ActiveBond_& bond, const Vector_<Number_>& state) {
            Number_ exponent = bond.intercept_;
            for (size_t i = 0; i < bond.loading_.size(); ++i)
                exponent -= bond.loading_[i] * state[i];
            return Dal::exp(exponent);
        }

        ActiveBond_ CombineActiveRatioAndPay(const ActiveBond_& startBond, const ActiveBond_& endBond, const ActiveBond_& payBond) {
            ActiveBond_ out;
            const size_t n = payBond.loading_.size();
            out.loading_.Resize(n);
            for (size_t i = 0; i < n; ++i)
                out.loading_[i] = startBond.loading_[i] - endBond.loading_[i] + payBond.loading_[i];
            out.intercept_ = startBond.intercept_ - endBond.intercept_ + payBond.intercept_;
            return out;
        }

        Vector_<Number_> ActiveDiscountedMean(const AAD::GSR_<Number_>& kernel, double time) {
            const size_t n = kernel.NumFactors();
            Vector_<Number_> result(n, Number_(0.0));
            if (time <= 0.0)
                return result;
            const auto knots = kernel.RateKnots(time);
            const auto& corr = kernel.FactorCorrelations();
            Vector_<Number_> loading(n, Number_(0.0));
            for (size_t piece = knots.size(); piece-- > 1;) {
                const double width = knots[piece] - knots[piece - 1];
                const auto g = kernel.FactorVolatilities(knots[piece - 1]);
                const auto h = kernel.ShortRateLoadings(knots[piece - 1]);
                for (size_t i = 0; i < n; ++i)
                    for (size_t j = 0; j < n; ++j)
                        result[i] -= g[i] * g[j] * corr(static_cast<int>(i), static_cast<int>(j)) * (width * loading[j] + 0.5 * width * width * h[j]);
                for (size_t i = 0; i < n; ++i)
                    loading[i] += width * h[i];
            }
            return result;
        }

        Matrix_<Number_> ActiveStateVariance(const AAD::GSR_<Number_>& kernel, double from, double to) {
            const auto vTo = kernel.GaussianVariance(to);
            if (from <= 0.0)
                return vTo;
            const auto vFrom = kernel.GaussianVariance(from);
            Matrix_<Number_> diff(vTo.Rows(), vTo.Cols(), Number_(0.0));
            for (int i = 0; i < vTo.Rows(); ++i)
                for (int j = 0; j < vTo.Cols(); ++j)
                    diff(i, j) = vTo(i, j) - vFrom(i, j);
            return diff;
        }

        ActiveBond_ PrepareActiveBond(const AAD::GSR_<Number_>& kernel, const Date_& evalDate, const Date_& obsDate, const Date_& maturity) {
            const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
            const double tMat = (maturity - evalDate) / DAYS_PER_YEAR;
            if (tMat == tObs)
                return {Vector_<Number_>(kernel.NumFactors(), Number_(0.0)), Number_(0.0)};
            auto loading = kernel.GaussianBondLoading(tObs, tMat);
            const auto mean = ActiveDiscountedMean(kernel, tObs);
            const auto var = kernel.GaussianVariance(tObs);
            const Number_ intercept = kernel.InitialLogDiscount(tMat) - kernel.InitialLogDiscount(tObs) + DotActive(loading, mean) -
                                      Number_(0.5) * QuadraticActive(loading, var);
            return {std::move(loading), intercept};
        }

        Number_ ActiveProjectionScale(const AAD::GSR_<Number_>& kernel, const Date_& evalDate, const Date_& start, const Date_& end, const String_& tenor) {
            if (tenor.empty() || String::Equivalent(tenor, "OIS"))
                return Number_(1.0);
            const double ts = (start - evalDate) / DAYS_PER_YEAR;
            const double te = (end - evalDate) / DAYS_PER_YEAR;
            const Number_ logProj = kernel.InitialLogProjection(ts, tenor) - kernel.InitialLogProjection(te, tenor);
            const Number_ logDisc = kernel.InitialLogDiscount(ts) - kernel.InitialLogDiscount(te);
            return Dal::exp(logProj - logDisc);
        }

        struct ActiveFixed_ {
            size_t tradeIdx_ = 0;
            double amount_ = 0.0;
            ActiveBond_ payBond_;
        };

        struct ActiveFloatFixed_ {
            size_t tradeIdx_ = 0;
            size_t fixSimIdx_ = 0;
            bool hasKnownRate_ = false;
            Number_ knownRate_ = Number_(0.0);
            double notional_ = 0.0;
            double rateAccrual_ = 0.0;
            double payAccrual_ = 0.0;
            double spread_ = 0.0;
            Number_ scale_ = Number_(1.0);
            ActiveBond_ fixStart_;
            ActiveBond_ fixEnd_;
            ActiveBond_ payBond_;
        };

        struct ActiveFloatUnfixed_ {
            size_t tradeIdx_ = 0;
            double notional_ = 0.0;
            double rateAccrual_ = 0.0;
            double payAccrual_ = 0.0;
            double spread_ = 0.0;
            Number_ scaledConvexity_ = Number_(1.0);
            ActiveBond_ fwdRatioBond_;
            ActiveBond_ payBond_;
        };

        struct ActiveFraFixed_ {
            size_t tradeIdx_ = 0;
            size_t fixSimIdx_ = 0;
            bool hasKnownRate_ = false;
            Number_ knownRate_ = Number_(0.0);
            bool inAdvanceDiscounted_ = true;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            Number_ scale_ = Number_(1.0);
            ActiveBond_ fixStart_;
            ActiveBond_ fixEnd_;
            ActiveBond_ payBond_;
        };

        struct ActiveFraUnfixed_ {
            size_t tradeIdx_ = 0;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            Number_ scaledConvexity_ = Number_(1.0);
            ActiveBond_ fwdRatioBond_;
            ActiveBond_ payBond_;
        };

        struct ActiveOisSimFix_ {
            size_t simIdx_ = 0;
            double rateAccrual_ = 0.0;
            double compAccrual_ = 0.0;
            ActiveBond_ overnightBond_;
        };

        struct ActiveOis_ {
            size_t tradeIdx_ = 0;
            double notional_ = 0.0;
            double spreadTerm_ = 0.0;
            Number_ histFactor_ = Number_(1.0);
            bool useBankAccount_ = false;
            size_t bankStartSimIdx_ = 0;
            size_t bankEndSimIdx_ = 0;
            Vector_<ActiveOisSimFix_> simFixings_;
            ActiveBond_ tailBond_;
            ActiveBond_ payBond_;
        };

        bool CanUseActiveOisTelescoping(const OisCouponSpec_& coupon, const Date_& valDate) {
            if (!coupon.useBankAccountTelescoping_ || coupon.observations_.empty() || coupon.accrualStart_ < valDate)
                return false;
            if (coupon.observations_.front().rateStart_ != coupon.accrualStart_ || coupon.observations_.back().rateEnd_ != coupon.accrualEnd_)
                return false;
            for (size_t k = 0; k < coupon.observations_.size(); ++k) {
                const auto& obs = coupon.observations_[k];
                if (obs.historicalFixing_.has_value())
                    return false;
                if (std::abs(obs.compoundingAccrual_ - obs.rateAccrual_) > 1e-12)
                    return false;
                if (k > 0 && obs.rateStart_ != coupon.observations_[k - 1].rateEnd_)
                    return false;
            }
            return true;
        }

        Number_ ComputeActiveContiguousOisConvexity(const AAD::GSR_<Number_>& kernel,
                                                    const Vector_<>& simTimes,
                                                    double tObs,
                                                    double tStart,
                                                    double tEnd,
                                                    double tPay) {
            if (std::abs(tPay - tEnd) <= 1e-12 || tEnd <= tStart)
                return Number_(0.0);
            const auto bEndPay = kernel.GaussianBondLoading(tEnd, tPay);
            Number_ gamma(0.0);
            if (tStart > tObs) {
                const auto bStartEnd = kernel.GaussianBondLoading(tStart, tEnd);
                const auto vObsStart = ActiveStateVariance(kernel, tObs, tStart);
                gamma -= BilinearActive(bStartEnd, vObsStart, bEndPay);
            }
            Vector_<> subTimes{tStart, tEnd};
            for (const double s : simTimes)
                if (tStart < s && s < tEnd)
                    subTimes.push_back(s);
            std::sort(subTimes.begin(), subTimes.end());
            subTimes.erase(std::unique(subTimes.begin(), subTimes.end()), subTimes.end());
            for (size_t i = 1; i < subTimes.size(); ++i) {
                const double a = subTimes[i - 1];
                const double b = subTimes[i];
                const double mid = 0.5 * (a + b);
                const auto bMidEnd = kernel.GaussianBondLoading(mid, tEnd);
                const auto vSub = ActiveStateVariance(kernel, a, b);
                gamma -= BilinearActive(bMidEnd, vSub, bEndPay);
            }
            return gamma;
        }

        struct ActiveObsPlan_ {
            size_t obsSimIdx_ = 0;
            Vector_<ActiveFixed_> fixed_;
            Vector_<ActiveFloatFixed_> floatFixed_;
            Vector_<ActiveFloatUnfixed_> floatUnfixed_;
            Vector_<ActiveFraFixed_> fraFixed_;
            Vector_<ActiveFraUnfixed_> fraUnfixed_;
            Vector_<ActiveOis_> ois_;
        };

        struct ActiveSweepOutput_ {
            double value_ = 0.0;
            Vector_<String_> labels_;
            Vector_<> sensitivities_;
        };

        template <class ModelDataT_>
        ActiveSweepOutput_ RunMarketAadSweep(const ModelDataT_& modelData,
                                             const Vector_<XvaTrade_>& trades,
                                             const XvaEvaluationConfig_& config,
                                             const XvaMarketRiskSettings_& riskSettings,
                                             bool computeCva) {
            const auto groupings = BuildNettingSetGroupings(trades);
            const Date_ evalDate = config.clockGrid_.valuationDate_;
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            const size_t nTrades = trades.size();
            const size_t nNs = groupings.size();

            // Build simulation timeline identical to GsrPathEngine_.
            const auto requiredDates = CollectRequiredSimulationDates(trades, obsDates, evalDate);
            const GsrPathEngine_ refEngine(modelData, requiredDates, config.simulation_, config.paymentBoundary_);
            const auto& simDates = refEngine.SimDates();
            const auto& simTimes = refEngine.SimTimes();
            const size_t nSim = simDates.size();
            const size_t nFactors = refEngine.NumFactors();
            const Matrix_<> corrLower = AAD::CovarianceFactor(refEngine.FactorCorrelations());

            // Precompute constant observation credit weights (Unilateral or BilateralFirstToDefault).
            const size_t nIntervals = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
            Vector_<> obsWeights(nObs, 0.0);
            const auto& party = computeCva ? config.counterpartyCredit_ : config.ownCredit_;
            const auto& otherParty = computeCva ? config.ownCredit_ : config.counterpartyCredit_;
            if (party.has_value() && nIntervals > 0) {
                const double lgd = 1.0 - party->recoveryRate_;
                const SurvivalCurve_* otherPtr = otherParty.has_value() ? &otherParty->survivalCurve_ : nullptr;
                const auto probs = ComputeIntervalDefaultProbabilities<double>(party->survivalCurve_, otherPtr, config.clockGrid_.defaultGrid_,
                                                                               config.defaultWeightMode_);
                const double rho = config.integrationRightWeight_;
                const auto& co = config.clockGrid_.closeoutDateIndex_;
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double w = lgd * probs[k];
                    obsWeights[co[k]] += (1.0 - rho) * w;
                    obsWeights[co[k + 1]] += rho * w;
                }
            }

            const double signScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;

            // 1. Prefix recording on AAD tape (executed ONCE regardless of nPaths -> O(1) in parameter count M!).
            Clear(*Tape());
            AAD::GSR_<Number_> kernel(modelData);
            const auto& params = kernel.Parameters();
            for (Number_* p : params)
                PutOnTape(*p);
            NewRecording(*Tape());
            kernel.ResetAnchorsForRecording();

            Vector_<ActiveStep_> steps(nSim);
            for (size_t k = 1; k < nSim; ++k) {
                const double from = simTimes[k - 1];
                const double to = simTimes[k];
                const double dt = to - from;
                const double sqrtDt = std::sqrt(dt);

                ActiveStep_ step;
                step.loading_ = kernel.GaussianBondLoading(from, to);
                step.stateVol_.Resize(nFactors);
                step.normals_.Resize(nFactors);
                const auto g = kernel.FactorVolatilities(from);
                for (size_t i = 0; i < nFactors; ++i) {
                    step.stateVol_[i] = g[i] * sqrtDt;
                    step.normals_[i] = Number_(0.5) * step.loading_[i] * step.stateVol_[i];
                }
                Number_ variance(0.0);
                for (size_t col = 0; col < nFactors; ++col) {
                    Number_ proj(0.0);
                    for (size_t row = col; row < nFactors; ++row)
                        proj += step.normals_[row] * corrLower(static_cast<int>(row), static_cast<int>(col));
                    variance += proj * proj;
                }
                step.bridgeVol_ = Value(variance) > 0.0 ? Number_(Dal::sqrt(variance / Number_(3.0))) : Number_(0.0);
                const auto meanFrom = ActiveDiscountedMean(kernel, from);
                const auto varFrom = kernel.GaussianVariance(from);
                step.drift_ = kernel.InitialLogDiscount(from) - kernel.InitialLogDiscount(to) - DotActive(step.loading_, meanFrom) +
                              Number_(0.5) * QuadraticActive(step.loading_, varFrom) + Number_(2.0 / 3.0) * variance;
                steps[k] = std::move(step);
            }

            const auto isAlive = [&](const Date_& payDate, const Date_& obsDate) {
                return config.paymentBoundary_ == PaymentBoundary_::Value_::PrePayment ? (payDate >= obsDate) : (payDate > obsDate);
            };

            Vector_<ActiveObsPlan_> plans(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                const Date_ obsDate = obsDates[o];
                const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
                auto& plan = plans[o];
                plan.obsSimIdx_ = refEngine.DateIndex(obsDate);

                for (size_t t = 0; t < nTrades; ++t) {
                    const auto& trade = trades[t];
                    for (const auto& fix : trade.fixedCoupons_) {
                        if (!isAlive(fix.paymentDate_, obsDate))
                            continue;
                        plan.fixed_.push_back({t, fix.amount_, PrepareActiveBond(kernel, evalDate, obsDate, fix.paymentDate_)});
                    }
                    for (const auto& flt : trade.floatCoupons_) {
                        if (!isAlive(flt.paymentDate_, obsDate))
                            continue;
                        const Number_ scale = ActiveProjectionScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
                        const auto payBond = PrepareActiveBond(kernel, evalDate, obsDate, flt.paymentDate_);
                        if (flt.fixingDate_ <= obsDate) {
                            ActiveFloatFixed_ entry;
                            entry.tradeIdx_ = t;
                            entry.notional_ = flt.notional_;
                            entry.rateAccrual_ = flt.rateAccrual_;
                            entry.payAccrual_ = flt.payAccrual_;
                            entry.spread_ = flt.spread_;
                            entry.scale_ = scale;
                            entry.payBond_ = payBond;
                            if (flt.historicalFixing_.has_value()) {
                                entry.hasKnownRate_ = true;
                                entry.knownRate_ = Number_(*flt.historicalFixing_);
                            } else if (flt.fixingDate_ == evalDate) {
                                entry.hasKnownRate_ = true;
                                const Number_ pS = Dal::exp(kernel.InitialLogDiscount((flt.accrualStart_ - evalDate) / DAYS_PER_YEAR));
                                const Number_ pE = Dal::exp(kernel.InitialLogDiscount((flt.accrualEnd_ - evalDate) / DAYS_PER_YEAR));
                                entry.knownRate_ = (scale * pS / pE - Number_(1.0)) / flt.rateAccrual_;
                            } else {
                                entry.hasKnownRate_ = false;
                                entry.fixSimIdx_ = refEngine.DateIndex(flt.fixingDate_);
                                entry.fixStart_ = PrepareActiveBond(kernel, evalDate, flt.fixingDate_, flt.accrualStart_);
                                entry.fixEnd_ = PrepareActiveBond(kernel, evalDate, flt.fixingDate_, flt.accrualEnd_);
                            }
                            plan.floatFixed_.push_back(std::move(entry));
                        } else {
                            const double tFix = (flt.fixingDate_ - evalDate) / DAYS_PER_YEAR;
                            const double tStart = (flt.accrualStart_ - evalDate) / DAYS_PER_YEAR;
                            const double tEnd = (flt.accrualEnd_ - evalDate) / DAYS_PER_YEAR;
                            const double tPay = (flt.paymentDate_ - evalDate) / DAYS_PER_YEAR;
                            const auto bSE = kernel.GaussianBondLoading(tStart, tEnd);
                            const auto bFE = kernel.GaussianBondLoading(tFix, tEnd);
                            const auto bFP = kernel.GaussianBondLoading(tFix, tPay);
                            const auto vOF = ActiveStateVariance(kernel, tObs, tFix);
                            const Number_ gamma = BilinearActive(bSE, vOF, DiffActive(bFE, bFP));

                            ActiveFloatUnfixed_ entry;
                            entry.tradeIdx_ = t;
                            entry.notional_ = flt.notional_;
                            entry.rateAccrual_ = flt.rateAccrual_;
                            entry.payAccrual_ = flt.payAccrual_;
                            entry.spread_ = flt.spread_;
                            entry.scaledConvexity_ = scale * Dal::exp(gamma);
                            entry.fwdRatioBond_ =
                                CombineActiveRatioAndPay(PrepareActiveBond(kernel, evalDate, obsDate, flt.accrualStart_),
                                                         PrepareActiveBond(kernel, evalDate, obsDate, flt.accrualEnd_), payBond);
                            entry.payBond_ = payBond;
                            plan.floatUnfixed_.push_back(std::move(entry));
                        }
                    }
                    for (const auto& fra : trade.fras_) {
                        if (!isAlive(fra.paymentDate_, obsDate))
                            continue;
                        const Number_ scale = ActiveProjectionScale(kernel, evalDate, fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
                        if (fra.fixingDate_ <= obsDate) {
                            ActiveFraFixed_ entry;
                            entry.tradeIdx_ = t;
                            entry.inAdvanceDiscounted_ = fra.inAdvanceDiscounted_;
                            entry.notional_ = fra.notional_;
                            entry.fixedRate_ = fra.fixedRate_;
                            entry.accrual_ = fra.accrual_;
                            entry.scale_ = scale;
                            entry.payBond_ = PrepareActiveBond(kernel, evalDate, obsDate, fra.paymentDate_);
                            if (fra.historicalFixing_.has_value()) {
                                entry.hasKnownRate_ = true;
                                entry.knownRate_ = Number_(*fra.historicalFixing_);
                            } else if (fra.fixingDate_ == evalDate) {
                                entry.hasKnownRate_ = true;
                                const Number_ pS = Dal::exp(kernel.InitialLogDiscount((fra.accrualStart_ - evalDate) / DAYS_PER_YEAR));
                                const Number_ pE = Dal::exp(kernel.InitialLogDiscount((fra.accrualEnd_ - evalDate) / DAYS_PER_YEAR));
                                entry.knownRate_ = (scale * pS / pE - Number_(1.0)) / fra.accrual_;
                            } else {
                                entry.hasKnownRate_ = false;
                                entry.fixSimIdx_ = refEngine.DateIndex(fra.fixingDate_);
                                entry.fixStart_ = PrepareActiveBond(kernel, evalDate, fra.fixingDate_, fra.accrualStart_);
                                entry.fixEnd_ = PrepareActiveBond(kernel, evalDate, fra.fixingDate_, fra.accrualEnd_);
                            }
                            plan.fraFixed_.push_back(std::move(entry));
                        } else {
                            const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
                            const auto payBond = PrepareActiveBond(kernel, evalDate, obsDate, effPay);
                            const double tFix = (fra.fixingDate_ - evalDate) / DAYS_PER_YEAR;
                            const double tStart = (fra.accrualStart_ - evalDate) / DAYS_PER_YEAR;
                            const double tEnd = (fra.accrualEnd_ - evalDate) / DAYS_PER_YEAR;
                            const double tPay = (effPay - evalDate) / DAYS_PER_YEAR;
                            const auto bSE = kernel.GaussianBondLoading(tStart, tEnd);
                            const auto bFE = kernel.GaussianBondLoading(tFix, tEnd);
                            const auto bFP = kernel.GaussianBondLoading(tFix, tPay);
                            const auto vOF = ActiveStateVariance(kernel, tObs, tFix);
                            const Number_ gamma = BilinearActive(bSE, vOF, DiffActive(bFE, bFP));

                            ActiveFraUnfixed_ entry;
                            entry.tradeIdx_ = t;
                            entry.notional_ = fra.notional_;
                            entry.fixedRate_ = fra.fixedRate_;
                            entry.accrual_ = fra.accrual_;
                            entry.scaledConvexity_ = scale * Dal::exp(gamma);
                            entry.fwdRatioBond_ =
                                CombineActiveRatioAndPay(PrepareActiveBond(kernel, evalDate, obsDate, fra.accrualStart_),
                                                         PrepareActiveBond(kernel, evalDate, obsDate, fra.accrualEnd_), payBond);
                            entry.payBond_ = payBond;
                            plan.fraUnfixed_.push_back(std::move(entry));
                        }
                    }
                    for (const auto& ois : trade.oisCoupons_) {
                        if (!isAlive(ois.paymentDate_, obsDate))
                            continue;
                        double totalAccrual = 0.0;
                        for (const auto& obs : ois.observations_)
                            totalAccrual += obs.compoundingAccrual_;

                        ActiveOis_ entry;
                        entry.tradeIdx_ = t;
                        entry.notional_ = ois.notional_;
                        entry.spreadTerm_ = ois.spread_ * totalAccrual;
                        entry.payBond_ = PrepareActiveBond(kernel, evalDate, obsDate, ois.paymentDate_);

                        if (CanUseActiveOisTelescoping(ois, evalDate)) {
                            entry.useBankAccount_ = true;
                            const Date_ realizedEnd = std::min(obsDate, ois.accrualEnd_);
                            if (realizedEnd > ois.accrualStart_) {
                                entry.bankStartSimIdx_ = refEngine.DateIndex(ois.accrualStart_);
                                entry.bankEndSimIdx_ = refEngine.DateIndex(realizedEnd);
                            }
                            if (obsDate < ois.accrualEnd_) {
                                const Date_ tailStart = std::max(obsDate, ois.accrualStart_);
                                const Number_ gamma = ComputeActiveContiguousOisConvexity(
                                    kernel, simTimes, tObs, (tailStart - evalDate) / DAYS_PER_YEAR,
                                    (ois.accrualEnd_ - evalDate) / DAYS_PER_YEAR, (ois.paymentDate_ - evalDate) / DAYS_PER_YEAR);
                                ActiveBond_ tail = CombineActiveRatioAndPay(PrepareActiveBond(kernel, evalDate, obsDate, tailStart),
                                                                            PrepareActiveBond(kernel, evalDate, obsDate, ois.accrualEnd_),
                                                                            entry.payBond_);
                                tail.intercept_ += gamma;
                                entry.tailBond_ = std::move(tail);
                            } else {
                                entry.tailBond_ = entry.payBond_;
                            }
                            plan.ois_.push_back(std::move(entry));
                            continue;
                        }

                        struct Unobs_ {
                            Date_ s_, e_;
                            double ts_, te_, w_;
                        };
                        Vector_<Unobs_> unobs;
                        for (const auto& obs : ois.observations_) {
                            if (obs.rateStart_ <= obsDate) {
                                if (obs.historicalFixing_.has_value()) {
                                    entry.histFactor_ *= Number_(1.0 + obs.compoundingAccrual_ * (*obs.historicalFixing_));
                                } else if (obs.rateStart_ == evalDate) {
                                    const Number_ pS = Dal::exp(kernel.InitialLogDiscount((obs.rateStart_ - evalDate) / DAYS_PER_YEAR));
                                    const Number_ pE = Dal::exp(kernel.InitialLogDiscount((obs.rateEnd_ - evalDate) / DAYS_PER_YEAR));
                                    const Number_ rate = (pS / pE - Number_(1.0)) / obs.rateAccrual_;
                                    entry.histFactor_ *= Number_(1.0) + obs.compoundingAccrual_ * rate;
                                } else {
                                    entry.simFixings_.push_back({refEngine.DateIndex(obs.rateStart_), obs.rateAccrual_, obs.compoundingAccrual_,
                                                                 PrepareActiveBond(kernel, evalDate, obs.rateStart_, obs.rateEnd_)});
                                }
                            } else {
                                unobs.push_back({obs.rateStart_, obs.rateEnd_, (obs.rateStart_ - evalDate) / DAYS_PER_YEAR,
                                                 (obs.rateEnd_ - evalDate) / DAYS_PER_YEAR, obs.compoundingAccrual_ / obs.rateAccrual_});
                            }
                        }

                        if (unobs.empty()) {
                            entry.tailBond_ = entry.payBond_;
                        } else {
                            std::sort(unobs.begin(), unobs.end(), [](const auto& a, const auto& b) {
                                return a.ts_ != b.ts_ ? a.ts_ < b.ts_ : a.te_ < b.te_;
                            });
                            const double tPay = (ois.paymentDate_ - evalDate) / DAYS_PER_YEAR;
                            const size_t m = unobs.size();
                            Vector_<Vector_<Number_>> wLoads(m);
                            for (size_t k = 0; k < m; ++k) {
                                wLoads[k] = kernel.GaussianBondLoading(unobs[k].ts_, unobs[k].te_);
                                for (auto& x : wLoads[k])
                                    x *= unobs[k].w_;
                            }
                            Vector_<Number_> suffix(nFactors, Number_(0.0));
                            Number_ gamma(0.0);
                            for (size_t k = m; k-- > 0;) {
                                const auto vOS = ActiveStateVariance(kernel, tObs, unobs[k].ts_);
                                const auto bRow = kernel.GaussianBondLoading(unobs[k].ts_, unobs[k].te_);
                                const double w = unobs[k].w_;
                                const auto bSP = kernel.GaussianBondLoading(unobs[k].ts_, tPay);
                                gamma += Number_(0.5 * (w + w * w)) * BilinearActive(bRow, vOS, bRow);
                                gamma -= Number_(w) * BilinearActive(bRow, vOS, bSP);
                                if (k + 1 < m)
                                    gamma += BilinearActive(wLoads[k], vOS, suffix);
                                for (size_t f = 0; f < nFactors; ++f)
                                    suffix[f] += wLoads[k][f];
                            }
                            ActiveBond_ tail = entry.payBond_;
                            tail.intercept_ += gamma;
                            for (const auto& row : unobs) {
                                const auto bS = PrepareActiveBond(kernel, evalDate, obsDate, row.s_);
                                const auto bE = PrepareActiveBond(kernel, evalDate, obsDate, row.e_);
                                tail.intercept_ += Number_(row.w_) * (bS.intercept_ - bE.intercept_);
                                for (size_t f = 0; f < nFactors; ++f)
                                    tail.loading_[f] += Number_(row.w_) * (bS.loading_[f] - bE.loading_[f]);
                            }
                            entry.tailBond_ = std::move(tail);
                        }
                        plan.ois_.push_back(std::move(entry));
                    }
                }
            }

            // Mark tape after prefix preparation so per-path reverse sweeps accumulate directly onto prefix nodes!
            Mark(*Tape());

            const size_t nPaths = config.simulation_.nPaths_;
            const size_t dim = refEngine.SimDim();
            auto gen = dim > 0 ? CreateRiskGenerator(config.simulation_, dim, config.simulation_.pathOffset_) : nullptr;
            Vector_<> normals(dim);
            Vector_<> correlated(nFactors);
            Vector_<Vector_<Number_>> pathStates(nSim, Vector_<Number_>(nFactors, Number_(0.0)));
            Vector_<Number_> pathLogN(nSim, Number_(0.0));
            Vector_<Number_> tradeMtm(nTrades, Number_(0.0));

            double totalPrimal = 0.0;
            const double invPaths = 1.0 / static_cast<double>(nPaths);
            const double seedWeight = signScale * invPaths;

            for (size_t p = 0; p < nPaths; ++p) {
                if (gen)
                    gen->FillNormal(&normals);

                for (size_t f = 0; f < nFactors; ++f)
                    pathStates[0][f] = Number_(0.0);
                pathLogN[0] = Number_(0.0);

                size_t slot = 0;
                for (size_t k = 1; k < nSim; ++k) {
                    const auto& step = steps[k];
                    const double* z = &normals[slot];
                    const double zBridge = normals[slot + nFactors];
                    slot += nFactors + 1;

                    for (size_t i = 0; i < nFactors; ++i) {
                        double w = 0.0;
                        for (size_t j = 0; j <= i; ++j)
                            w += corrLower(static_cast<int>(i), static_cast<int>(j)) * z[j];
                        correlated[i] = w;
                    }

                    Number_ dLogN = step.drift_ + step.bridgeVol_ * zBridge;
                    for (size_t i = 0; i < nFactors; ++i)
                        dLogN += step.loading_[i] * pathStates[k - 1][i] + step.normals_[i] * correlated[i];
                    pathLogN[k] = pathLogN[k - 1] + dLogN;

                    for (size_t i = 0; i < nFactors; ++i)
                        pathStates[k][i] = pathStates[k - 1][i] + step.stateVol_[i] * correlated[i];
                }

                Number_ pathAdj(0.0);
                for (size_t o = 0; o < nObs; ++o) {
                    const double wCredit = obsWeights[o];
                    if (wCredit == 0.0)
                        continue;

                    const auto& plan = plans[o];
                    const auto& obsState = pathStates[plan.obsSimIdx_];
                    for (size_t t = 0; t < nTrades; ++t)
                        tradeMtm[t] = Number_(0.0);

                    for (const auto& fix : plan.fixed_)
                        tradeMtm[fix.tradeIdx_] += fix.amount_ * EvalActiveBond(fix.payBond_, obsState);

                    for (const auto& flt : plan.floatFixed_) {
                        Number_ rate = flt.knownRate_;
                        if (!flt.hasKnownRate_) {
                            const auto& fixState = pathStates[flt.fixSimIdx_];
                            const Number_ pS = EvalActiveBond(flt.fixStart_, fixState);
                            const Number_ pE = EvalActiveBond(flt.fixEnd_, fixState);
                            rate = (flt.scale_ * pS / pE - Number_(1.0)) / flt.rateAccrual_;
                        }
                        const Number_ dfPay = EvalActiveBond(flt.payBond_, obsState);
                        tradeMtm[flt.tradeIdx_] += (flt.notional_ * flt.payAccrual_) * (rate + Number_(flt.spread_)) * dfPay;
                    }

                    for (const auto& flt : plan.floatUnfixed_) {
                        const Number_ expRatioPay = flt.scaledConvexity_ * EvalActiveBond(flt.fwdRatioBond_, obsState);
                        const Number_ dfPay = EvalActiveBond(flt.payBond_, obsState);
                        const Number_ expRatePay = (expRatioPay - dfPay) / flt.rateAccrual_;
                        tradeMtm[flt.tradeIdx_] += (flt.notional_ * flt.payAccrual_) * (expRatePay + flt.spread_ * dfPay);
                    }

                    for (const auto& fra : plan.fraFixed_) {
                        Number_ rate = fra.knownRate_;
                        if (!fra.hasKnownRate_) {
                            const auto& fixState = pathStates[fra.fixSimIdx_];
                            const Number_ pS = EvalActiveBond(fra.fixStart_, fixState);
                            const Number_ pE = EvalActiveBond(fra.fixEnd_, fixState);
                            rate = (fra.scale_ * pS / pE - Number_(1.0)) / fra.accrual_;
                        }
                        const Number_ dfPay = EvalActiveBond(fra.payBond_, obsState);
                        Number_ amount = fra.accrual_ * (rate - Number_(fra.fixedRate_));
                        if (fra.inAdvanceDiscounted_)
                            amount = amount / (Number_(1.0) + fra.accrual_ * rate);
                        tradeMtm[fra.tradeIdx_] += fra.notional_ * amount * dfPay;
                    }

                    for (const auto& fra : plan.fraUnfixed_) {
                        const Number_ expRatioPay = fra.scaledConvexity_ * EvalActiveBond(fra.fwdRatioBond_, obsState);
                        const Number_ dfPay = EvalActiveBond(fra.payBond_, obsState);
                        tradeMtm[fra.tradeIdx_] += fra.notional_ * (expRatioPay - Number_(1.0 + fra.accrual_ * fra.fixedRate_) * dfPay);
                    }

                    for (const auto& ois : plan.ois_) {
                        Number_ realized = ois.histFactor_;
                        if (ois.useBankAccount_) {
                            if (ois.bankEndSimIdx_ > ois.bankStartSimIdx_)
                                realized *= Dal::exp(pathLogN[ois.bankEndSimIdx_] - pathLogN[ois.bankStartSimIdx_]);
                        } else {
                            for (const auto& fix : ois.simFixings_) {
                                const Number_ pOv = EvalActiveBond(fix.overnightBond_, pathStates[fix.simIdx_]);
                                const Number_ rate = (Number_(1.0) / pOv - Number_(1.0)) / fix.rateAccrual_;
                                realized *= Number_(1.0) + fix.compAccrual_ * rate;
                            }
                        }
                        const Number_ tailPay = EvalActiveBond(ois.tailBond_, obsState);
                        const Number_ dfPay = EvalActiveBond(ois.payBond_, obsState);
                        tradeMtm[ois.tradeIdx_] += ois.notional_ * (realized * tailPay + Number_(ois.spreadTerm_ - 1.0) * dfPay);
                    }

                    const Number_ dfObs = Dal::exp(-pathLogN[plan.obsSimIdx_]);
                    for (size_t g = 0; g < nNs; ++g) {
                        Number_ netMtm(0.0);
                        for (const size_t idx : groupings[g].tradeIndices_)
                            netMtm += tradeMtm[idx];
                        const Number_ exposure = computeCva ? SmoothPositivePart(netMtm, riskSettings.smoothEpsilon_)
                                                            : SmoothNegativePart(netMtm, riskSettings.smoothEpsilon_);
                        pathAdj += Number_(wCredit) * dfObs * exposure;
                    }
                }

                totalPrimal += seedWeight * Value(pathAdj);
                if (!pathAdj.IsPassive()) {
                    Adjoint(pathAdj) = seedWeight;
                    PropagateToMark(*Tape());
                }
                RewindToMark(*Tape());
            }

            // Single suffix propagation pushes all accumulated adjoints from Mark back to curve knots and g/H!
            PropagateMarkToStart(*Tape());

            ActiveSweepOutput_ out;
            out.value_ = totalPrimal;
            out.labels_ = kernel.ParameterLabels();
            out.sensitivities_.Resize(params.size());
            for (size_t i = 0; i < params.size(); ++i)
                out.sensitivities_[i] = Adjoint(*params[i]);
            return out;
        }

        double EvalBumpCva1F(const GSRModelData_& model,
                             const Vector_<XvaTrade_>& trades,
                             const XvaEvaluationConfig_& config,
                             const XvaMarketRiskSettings_& riskSettings,
                             size_t paramIdx,
                             double delta) {
            const auto& srcCurve = *model.curve_;
            const auto& srcVol = *model.vol_;
            Vector_<> discLogDf = srcCurve.discountLogDF_;
            Matrix_<> projLogDf = srcCurve.projectionLogDF_;
            Vector_<> gVals = srcVol.gValues_;
            Vector_<> hVals = srcVol.hValues_;

            const size_t nDisc = discLogDf.size() - 1;
            const size_t nProjPerRow = srcCurve.nodeDates_.size() - 1;
            const size_t nProjTotal = srcCurve.projectionTenors_.size() * nProjPerRow;
            const size_t nG = gVals.size();
            if (paramIdx < nDisc) {
                discLogDf[1 + paramIdx] += delta;
            } else if (paramIdx < nDisc + nProjTotal) {
                const size_t off = paramIdx - nDisc;
                const size_t row = off / nProjPerRow;
                const size_t col = 1 + (off % nProjPerRow);
                projLogDf(static_cast<int>(row), static_cast<int>(col)) += delta;
            } else if (paramIdx < nDisc + nProjTotal + nG) {
                gVals[paramIdx - nDisc - nProjTotal] += delta;
            } else {
                hVals[paramIdx - nDisc - nProjTotal - nG] += delta;
            }
            const GSRModelData_ bumped(
                model.name_,
                Handle_<GSRCurveData_>(new GSRCurveData_(srcCurve.name_, srcCurve.evaluationDate_, srcCurve.currency_, srcCurve.nodeDates_,
                                                         discLogDf, srcCurve.projectionTenors_, projLogDf)),
                Handle_<GSRVolData_>(new GSRVolData_(srcVol.name_, srcVol.gKnotDates_, gVals, srcVol.hKnotDates_, hVals)));
            if (riskSettings.smoothEpsilon_ > 0.0)
                return RunMarketAadSweep(bumped, trades, config, riskSettings, true).value_;
            return EvaluateGsrPortfolioXva(bumped, trades, config).totalCva_;
        }

        double EvalBumpCvaMF(const MultiFactorGSRModelData_& model,
                             const Vector_<XvaTrade_>& trades,
                             const XvaEvaluationConfig_& config,
                             const XvaMarketRiskSettings_& riskSettings,
                             size_t paramIdx,
                             double delta) {
            const auto& srcCurve = *model.curve_;
            const auto& srcVol = *model.vol_;
            Vector_<> discLogDf = srcCurve.discountLogDF_;
            Matrix_<> projLogDf = srcCurve.projectionLogDF_;
            Matrix_<> gVals = srcVol.gValues_;
            Matrix_<> hVals = srcVol.hValues_;

            const size_t nDisc = discLogDf.size() - 1;
            const size_t nProjPerRow = srcCurve.nodeDates_.size() - 1;
            const size_t nProjTotal = srcCurve.projectionTenors_.size() * nProjPerRow;
            const size_t nFactors = srcVol.factorNames_.size();
            const size_t nGCols = srcVol.gKnotDates_.size();
            const size_t nGTotal = nFactors * nGCols;
            const size_t nHCols = srcVol.hKnotDates_.size();
            if (paramIdx < nDisc) {
                discLogDf[1 + paramIdx] += delta;
            } else if (paramIdx < nDisc + nProjTotal) {
                const size_t off = paramIdx - nDisc;
                const size_t row = off / nProjPerRow;
                const size_t col = 1 + (off % nProjPerRow);
                projLogDf(static_cast<int>(row), static_cast<int>(col)) += delta;
            } else if (paramIdx < nDisc + nProjTotal + nGTotal) {
                const size_t off = paramIdx - nDisc - nProjTotal;
                gVals(static_cast<int>(off / nGCols), static_cast<int>(off % nGCols)) += delta;
            } else {
                const size_t off = paramIdx - nDisc - nProjTotal - nGTotal;
                hVals(static_cast<int>(off / nHCols), static_cast<int>(off % nHCols)) += delta;
            }
            const MultiFactorGSRModelData_ bumped(
                model.name_,
                Handle_<GSRCurveData_>(new GSRCurveData_(srcCurve.name_, srcCurve.evaluationDate_, srcCurve.currency_, srcCurve.nodeDates_,
                                                         discLogDf, srcCurve.projectionTenors_, projLogDf)),
                Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_(srcVol.name_, srcVol.factorNames_, srcVol.gKnotDates_, gVals,
                                                                           srcVol.hKnotDates_, hVals, srcVol.correlations_)));
            if (riskSettings.smoothEpsilon_ > 0.0)
                return RunMarketAadSweep(bumped, trades, config, riskSettings, true).value_;
            return EvaluateGsrPortfolioXva(bumped, trades, config).totalCva_;
        }

        Vector_<> MultiplyTransposeJacobian(const Matrix_<>& dHazardDSpread, const Vector_<>& dValDHazard) {
            const int m = dHazardDSpread.Cols();
            REQUIRE(dHazardDSpread.Rows() == static_cast<int>(dValDHazard.size()), "InvalidCdsQuoteRisk: hazard pillar count mismatch");
            Vector_<> out(static_cast<size_t>(m), 0.0);
            for (int col = 0; col < m; ++col) {
                double sum = 0.0;
                for (int row = col; row < dHazardDSpread.Rows(); ++row)
                    sum += dValDHazard[static_cast<size_t>(row)] * dHazardDSpread(row, col);
                out[static_cast<size_t>(col)] = sum;
            }
            return out;
        }
    } // namespace

    CreditRiskResult_ ComputeCreditCurveRisk(const PortfolioXvaResult_& baseResult,
                                             const XvaEvaluationConfig_& config,
                                             const std::optional<CdsQuoteRiskContext_>& counterpartyCds,
                                             const std::optional<CdsQuoteRiskContext_>& ownCds) {
        config.Validate();
        REQUIRE(baseResult.observationDates_ == config.clockGrid_.observationDates_,
                "InvalidCreditCurveRisk: baseResult observationDates differ from config");
        const size_t nIntervals = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
        const double sign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
        const double rho = config.integrationRightWeight_;
        const auto& co = config.clockGrid_.closeoutDateIndex_;

        CreditRiskResult_ res;
        if (nIntervals == 0)
            return res;

        const auto runCreditSweep = [&](bool isCva) {
            Clear(*Tape());
            Vector_<Number_> cHazards;
            Vector_<Number_> oHazards;
            Number_ cRec(config.counterpartyCredit_.has_value() ? config.counterpartyCredit_->recoveryRate_ : 0.0);
            Number_ oRec(config.ownCredit_.has_value() ? config.ownCredit_->recoveryRate_ : 0.0);

            if (config.counterpartyCredit_.has_value()) {
                for (const double h : config.counterpartyCredit_->survivalCurve_.Hazards())
                    cHazards.emplace_back(h);
                PutOnTape(cHazards.begin(), cHazards.end());
                PutOnTape(cRec);
            }
            if (config.ownCredit_.has_value()) {
                for (const double h : config.ownCredit_->survivalCurve_.Hazards())
                    oHazards.emplace_back(h);
                PutOnTape(oHazards.begin(), oHazards.end());
                PutOnTape(oRec);
            }
            NewRecording(*Tape());

            std::optional<Tape::SurvivalCurve_<Number_>> cCurve;
            std::optional<Tape::SurvivalCurve_<Number_>> oCurve;
            if (config.counterpartyCredit_.has_value())
                cCurve.emplace(config.counterpartyCredit_->survivalCurve_.ValuationDate(),
                               config.counterpartyCredit_->survivalCurve_.PillarDates(), cHazards);
            if (config.ownCredit_.has_value())
                oCurve.emplace(config.ownCredit_->survivalCurve_.ValuationDate(), config.ownCredit_->survivalCurve_.PillarDates(), oHazards);

            const auto& partyCurve = isCva ? cCurve : oCurve;
            const auto& otherCurve = isCva ? oCurve : cCurve;
            const Number_& rec = isCva ? cRec : oRec;
            const Vector_<>& discProfile = isCva ? baseResult.portfolioDiscountedEe_ : baseResult.portfolioDiscountedEne_;

            const auto probs = ComputeIntervalDefaultProbabilities<Number_>(*partyCurve, otherCurve.has_value() ? &(*otherCurve) : nullptr,
                                                                            config.clockGrid_.defaultGrid_, config.defaultWeightMode_);
            Number_ total(0.0);
            const Number_ lgd = Number_(1.0) - rec;
            for (size_t k = 0; k < nIntervals; ++k) {
                const double avgExp = (1.0 - rho) * discProfile[co[k]] + rho * discProfile[co[k + 1]];
                total += Number_(sign) * lgd * probs[k] * Number_(avgExp);
            }

            if (!total.IsPassive()) {
                Adjoint(total) = 1.0;
                PropagateToStart(*Tape());
            }

            if (isCva) {
                res.cva_ = Value(total);
                res.cvaCounterpartyHazardDelta_.Resize(cHazards.size());
                for (size_t i = 0; i < cHazards.size(); ++i)
                    res.cvaCounterpartyHazardDelta_[i] = Adjoint(cHazards[i]);
                res.cvaOwnHazardDelta_.Resize(oHazards.size());
                for (size_t i = 0; i < oHazards.size(); ++i)
                    res.cvaOwnHazardDelta_[i] = Adjoint(oHazards[i]);
                res.cvaCounterpartyRecoveryDelta_ = Adjoint(cRec);
            } else {
                res.dva_ = Value(total);
                res.dvaOwnHazardDelta_.Resize(oHazards.size());
                for (size_t i = 0; i < oHazards.size(); ++i)
                    res.dvaOwnHazardDelta_[i] = Adjoint(oHazards[i]);
                res.dvaCounterpartyHazardDelta_.Resize(cHazards.size());
                for (size_t i = 0; i < cHazards.size(); ++i)
                    res.dvaCounterpartyHazardDelta_[i] = Adjoint(cHazards[i]);
                res.dvaOwnRecoveryDelta_ = Adjoint(oRec);
            }
        };

        if (config.counterpartyCredit_.has_value())
            runCreditSweep(true);
        if (config.ownCredit_.has_value())
            runCreditSweep(false);

        if (counterpartyCds.has_value() && config.counterpartyCredit_.has_value()) {
            REQUIRE(bool(counterpartyCds->discount_), "InvalidCdsQuoteRisk: null counterparty discount curve");
            const auto jac = BootstrapCdsHazardJacobian(counterpartyCds->schedule_, counterpartyCds->quotes_, *counterpartyCds->discount_);
            res.cvaCounterpartyCdsSpreadDelta_ = MultiplyTransposeJacobian(jac.dHazardDSpread_, res.cvaCounterpartyHazardDelta_);
            res.cvaCounterpartyCs01_.Resize(res.cvaCounterpartyCdsSpreadDelta_.size());
            for (size_t i = 0; i < res.cvaCounterpartyCs01_.size(); ++i)
                res.cvaCounterpartyCs01_[i] = 1e-4 * res.cvaCounterpartyCdsSpreadDelta_[i];
        }
        if (ownCds.has_value() && config.ownCredit_.has_value()) {
            REQUIRE(bool(ownCds->discount_), "InvalidCdsQuoteRisk: null own discount curve");
            const auto jac = BootstrapCdsHazardJacobian(ownCds->schedule_, ownCds->quotes_, *ownCds->discount_);
            res.dvaOwnCdsSpreadDelta_ = MultiplyTransposeJacobian(jac.dHazardDSpread_, res.dvaOwnHazardDelta_);
            res.dvaOwnCs01_.Resize(res.dvaOwnCdsSpreadDelta_.size());
            for (size_t i = 0; i < res.dvaOwnCs01_.size(); ++i)
                res.dvaOwnCs01_[i] = 1e-4 * res.dvaOwnCdsSpreadDelta_[i];
        }
        return res;
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const GSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        config.Validate();
        REQUIRE(!trades.empty(), "InvalidXvaMarketRisk: trades must be non-empty");
        REQUIRE(config.csaAgreements_.empty(), "UnsupportedXvaMarketRisk: market AAD currently targets uncollateralized exposure");
        REQUIRE(std::isfinite(riskSettings.smoothEpsilon_) && riskSettings.smoothEpsilon_ >= 0.0,
                "InvalidXvaMarketRisk: smoothEpsilon must be finite and non-negative");

        XvaMarketRiskResult_ out;
        if (config.counterpartyCredit_.has_value()) {
            const auto cvaSweep = RunMarketAadSweep(model, trades, config, riskSettings, true);
            out.cva_ = cvaSweep.value_;
            out.parameterLabels_ = cvaSweep.labels_;
            out.cvaSensitivities_ = cvaSweep.sensitivities_;
        }
        if (config.ownCredit_.has_value()) {
            const auto dvaSweep = RunMarketAadSweep(model, trades, config, riskSettings, false);
            out.dva_ = dvaSweep.value_;
            if (out.parameterLabels_.empty())
                out.parameterLabels_ = dvaSweep.labels_;
            out.dvaSensitivities_ = dvaSweep.sensitivities_;
        }

        if (riskSettings.verifyWithFiniteDiff_ && config.counterpartyCredit_.has_value() && !out.cvaSensitivities_.empty()) {
            const double h = riskSettings.fdBump_;
            const size_t nCheck = std::min(riskSettings.maxFdChecks_, out.cvaSensitivities_.size());
            for (size_t i = 0; i < nCheck; ++i) {
                const double up = EvalBumpCva1F(model, trades, config, riskSettings, i, h);
                const double dn = EvalBumpCva1F(model, trades, config, riskSettings, i, -h);
                const double fd = (up - dn) / (2.0 * h);
                const double absErr = std::abs(out.cvaSensitivities_[i] - fd);
                const double relErr = absErr / std::max(1.0, std::abs(fd));
                out.maxFdCvaAbsError_ = std::max(out.maxFdCvaAbsError_, absErr);
                out.maxFdCvaRelError_ = std::max(out.maxFdCvaRelError_, relErr);
            }
        }
        return out;
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const MultiFactorGSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        config.Validate();
        REQUIRE(!trades.empty(), "InvalidXvaMarketRisk: trades must be non-empty");
        REQUIRE(config.csaAgreements_.empty(), "UnsupportedXvaMarketRisk: market AAD currently targets uncollateralized exposure");
        REQUIRE(std::isfinite(riskSettings.smoothEpsilon_) && riskSettings.smoothEpsilon_ >= 0.0,
                "InvalidXvaMarketRisk: smoothEpsilon must be finite and non-negative");

        XvaMarketRiskResult_ out;
        if (config.counterpartyCredit_.has_value()) {
            const auto cvaSweep = RunMarketAadSweep(model, trades, config, riskSettings, true);
            out.cva_ = cvaSweep.value_;
            out.parameterLabels_ = cvaSweep.labels_;
            out.cvaSensitivities_ = cvaSweep.sensitivities_;
        }
        if (config.ownCredit_.has_value()) {
            const auto dvaSweep = RunMarketAadSweep(model, trades, config, riskSettings, false);
            out.dva_ = dvaSweep.value_;
            if (out.parameterLabels_.empty())
                out.parameterLabels_ = dvaSweep.labels_;
            out.dvaSensitivities_ = dvaSweep.sensitivities_;
        }

        if (riskSettings.verifyWithFiniteDiff_ && config.counterpartyCredit_.has_value() && !out.cvaSensitivities_.empty()) {
            const double h = riskSettings.fdBump_;
            const size_t nCheck = std::min(riskSettings.maxFdChecks_, out.cvaSensitivities_.size());
            for (size_t i = 0; i < nCheck; ++i) {
                const double up = EvalBumpCvaMF(model, trades, config, riskSettings, i, h);
                const double dn = EvalBumpCvaMF(model, trades, config, riskSettings, i, -h);
                const double fd = (up - dn) / (2.0 * h);
                const double absErr = std::abs(out.cvaSensitivities_[i] - fd);
                const double relErr = absErr / std::max(1.0, std::abs(fd));
                out.maxFdCvaAbsError_ = std::max(out.maxFdCvaAbsError_, absErr);
                out.maxFdCvaRelError_ = std::max(out.maxFdCvaRelError_, relErr);
            }
        }
        return out;
    }
} // namespace Dal::Xva
