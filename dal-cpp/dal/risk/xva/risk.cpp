#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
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
        using Rec_ = Dal::AAD::Jit::RecordNumber_;

        String_ LowerAscii(const String_& input) {
            std::string out(input.begin(), input.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateRiskGenerator(const XvaSimulationSettings_& settings, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAscii(settings.rsg_);
            if (rsg == "mrg32" || rsg == "irn") {
                auto gen = New(RNGType_(rsg == "mrg32" ? "MRG32" : "IRN"), settings.seed_, dim, true);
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

        template <class T_> T_ DotActive(const Vector_<T_>& lhs, const Vector_<T_>& rhs) {
            T_ sum(0.0);
            for (size_t i = 0; i < lhs.size(); ++i)
                sum += lhs[i] * rhs[i];
            return sum;
        }

        template <class T_> T_ QuadraticActive(const Vector_<T_>& v, const Matrix_<T_>& m) {
            T_ sum(0.0);
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    sum += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return sum;
        }

        template <class T_> T_ BilinearActive(const Vector_<T_>& lhs, const Matrix_<T_>& m, const Vector_<T_>& rhs) {
            T_ sum(0.0);
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    sum += lhs[static_cast<size_t>(i)] * m(i, j) * rhs[static_cast<size_t>(j)];
            return sum;
        }

        template <class T_> Vector_<T_> DiffActive(const Vector_<T_>& lhs, const Vector_<T_>& rhs) {
            Vector_<T_> out(lhs.size(), T_(0.0));
            for (size_t i = 0; i < lhs.size(); ++i)
                out[i] = lhs[i] - rhs[i];
            return out;
        }

        template <class T_> T_ SmoothPositivePart(const T_& x, double eps) {
            if constexpr (std::is_same_v<T_, Rec_>) {
                if (eps <= 0.0)
                    return Dal::max(x, Rec_(0.0));
                const Rec_ shifted = x + Rec_(eps);
                const Rec_ quad = (shifted * shifted) / Rec_(4.0 * eps);
                return AAD::Jit::Select(x >= Rec_(eps), x, AAD::Jit::Select(x <= Rec_(-eps), Rec_(0.0), quad));
            } else {
                const double v = Value(x);
                if (eps <= 0.0)
                    return v > 0.0 ? x : T_(0.0);
                if (v >= eps)
                    return x;
                if (v <= -eps)
                    return T_(0.0);
                const T_ shifted = x + T_(eps);
                return (shifted * shifted) / T_(4.0 * eps);
            }
        }

        template <class T_> T_ SmoothNegativePart(const T_& x, double eps) {
            const T_ negX = -x;
            return -SmoothPositivePart<T_>(negX, eps);
        }

        template <class T_> struct ActiveStep_ {
            Vector_<T_> loading_;
            Vector_<T_> stateVol_;
            Vector_<T_> normals_;
            T_ bridgeVol_ = T_(0.0);
            T_ drift_ = T_(0.0);
        };

        template <class T_> struct ActiveBond_ {
            Vector_<T_> loading_;
            T_ intercept_ = T_(0.0);
        };

        template <class T_> T_ EvalActiveBond(const ActiveBond_<T_>& bond, const Vector_<T_>& state) {
            T_ exponent = bond.intercept_;
            for (size_t i = 0; i < bond.loading_.size(); ++i)
                exponent -= bond.loading_[i] * state[i];
            return Dal::exp(exponent);
        }

        template <class T_> ActiveBond_<T_> CombineActiveRatioAndPay(const ActiveBond_<T_>& s, const ActiveBond_<T_>& e, const ActiveBond_<T_>& p) {
            ActiveBond_<T_> out;
            const size_t n = p.loading_.size();
            out.loading_.Resize(n);
            for (size_t i = 0; i < n; ++i)
                out.loading_[i] = s.loading_[i] - e.loading_[i] + p.loading_[i];
            out.intercept_ = s.intercept_ - e.intercept_ + p.intercept_;
            return out;
        }

        template <class T_> Vector_<T_> ActiveDiscountedMean(const AAD::GSR_<T_>& kernel, double time) {
            const size_t n = kernel.NumFactors();
            Vector_<T_> result(n, T_(0.0));
            if (time <= 0.0)
                return result;
            const auto knots = kernel.RateKnots(time);
            const auto& corr = kernel.FactorCorrelations();
            Vector_<T_> loading(n, T_(0.0));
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

        template <class T_> Matrix_<T_> ActiveStateVariance(const AAD::GSR_<T_>& kernel, double from, double to) {
            const auto vTo = kernel.GaussianVariance(to);
            if (from <= 0.0)
                return vTo;
            const auto vFrom = kernel.GaussianVariance(from);
            Matrix_<T_> diff(vTo.Rows(), vTo.Cols(), T_(0.0));
            for (int i = 0; i < vTo.Rows(); ++i)
                for (int j = 0; j < vTo.Cols(); ++j)
                    diff(i, j) = vTo(i, j) - vFrom(i, j);
            return diff;
        }

        template <class T_> ActiveBond_<T_> PrepareActiveBond(const AAD::GSR_<T_>& kernel, const Date_& evalDate, const Date_& obsDate, const Date_& mat) {
            const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
            const double tMat = (mat - evalDate) / DAYS_PER_YEAR;
            if (tMat == tObs)
                return {Vector_<T_>(kernel.NumFactors(), T_(0.0)), T_(0.0)};
            auto loading = kernel.GaussianBondLoading(tObs, tMat);
            const auto mean = ActiveDiscountedMean(kernel, tObs);
            const auto var = kernel.GaussianVariance(tObs);
            const T_ intercept =
                kernel.InitialLogDiscount(tMat) - kernel.InitialLogDiscount(tObs) + DotActive(loading, mean) - T_(0.5) * QuadraticActive(loading, var);
            return {std::move(loading), intercept};
        }

        template <class T_> T_ ActiveProjectionScale(const AAD::GSR_<T_>& kernel, const Date_& evalDate, const Date_& s, const Date_& e, const String_& tenor) {
            if (tenor.empty() || String::Equivalent(tenor, "OIS"))
                return T_(1.0);
            const double ts = (s - evalDate) / DAYS_PER_YEAR;
            const double te = (e - evalDate) / DAYS_PER_YEAR;
            const T_ logProj = kernel.InitialLogProjection(ts, tenor) - kernel.InitialLogProjection(te, tenor);
            const T_ logDisc = kernel.InitialLogDiscount(ts) - kernel.InitialLogDiscount(te);
            return Dal::exp(logProj - logDisc);
        }

        template <class T_> struct ActiveFixed_ {
            size_t tradeIdx_ = 0;
            double amount_ = 0.0;
            ActiveBond_<T_> payBond_;
        };

        template <class T_> struct ActiveFloatFixed_ {
            size_t tradeIdx_ = 0;
            size_t fixSimIdx_ = 0;
            bool hasKnownRate_ = false;
            T_ knownRate_ = T_(0.0);
            double notional_ = 0.0;
            double rateAccrual_ = 0.0;
            double payAccrual_ = 0.0;
            double spread_ = 0.0;
            T_ scale_ = T_(1.0);
            ActiveBond_<T_> fixStart_;
            ActiveBond_<T_> fixEnd_;
            ActiveBond_<T_> payBond_;
        };

        template <class T_> struct ActiveFloatUnfixed_ {
            size_t tradeIdx_ = 0;
            double notional_ = 0.0;
            double rateAccrual_ = 0.0;
            double payAccrual_ = 0.0;
            double spread_ = 0.0;
            T_ scaledConvexity_ = T_(1.0);
            ActiveBond_<T_> fwdRatioBond_;
            ActiveBond_<T_> payBond_;
        };

        template <class T_> struct ActiveFraFixed_ {
            size_t tradeIdx_ = 0;
            size_t fixSimIdx_ = 0;
            bool hasKnownRate_ = false;
            T_ knownRate_ = T_(0.0);
            bool inAdvanceDiscounted_ = true;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            T_ scale_ = T_(1.0);
            ActiveBond_<T_> fixStart_;
            ActiveBond_<T_> fixEnd_;
            ActiveBond_<T_> payBond_;
        };

        template <class T_> struct ActiveFraUnfixed_ {
            size_t tradeIdx_ = 0;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            T_ scaledConvexity_ = T_(1.0);
            ActiveBond_<T_> fwdRatioBond_;
            ActiveBond_<T_> payBond_;
        };

        template <class T_> struct ActiveOisSimFix_ {
            size_t simIdx_ = 0;
            double rateAccrual_ = 0.0;
            double compAccrual_ = 0.0;
            ActiveBond_<T_> overnightBond_;
        };

        template <class T_> struct ActiveOis_ {
            size_t tradeIdx_ = 0;
            double notional_ = 0.0;
            double spreadTerm_ = 0.0;
            T_ histFactor_ = T_(1.0);
            bool useBankAccount_ = false;
            size_t bankStartSimIdx_ = 0;
            size_t bankEndSimIdx_ = 0;
            Vector_<ActiveOisSimFix_<T_>> simFixings_;
            ActiveBond_<T_> tailBond_;
            ActiveBond_<T_> payBond_;
        };

        template <class T_> struct ActiveObsPlan_ {
            size_t obsSimIdx_ = 0;
            Vector_<ActiveFixed_<T_>> fixed_;
            Vector_<ActiveFloatFixed_<T_>> floatFixed_;
            Vector_<ActiveFloatUnfixed_<T_>> floatUnfixed_;
            Vector_<ActiveFraFixed_<T_>> fraFixed_;
            Vector_<ActiveFraUnfixed_<T_>> fraUnfixed_;
            Vector_<ActiveOis_<T_>> ois_;
        };

        bool OisObservationsAreContiguousUnfixed(const Vector_<OisObservationInput_>& obs) {
            for (size_t k = 0; k < obs.size(); ++k) {
                if (obs[k].historicalFixing_.has_value())
                    return false;
                if (std::abs(obs[k].compoundingAccrual_ - obs[k].rateAccrual_) > 1e-12)
                    return false;
                if (k > 0 && obs[k].rateStart_ != obs[k - 1].rateEnd_)
                    return false;
            }
            return true;
        }

        bool CanUseActiveOisTelescoping(const OisCouponSpec_& coupon, const Date_& valDate) {
            if (!coupon.useBankAccountTelescoping_ || coupon.observations_.empty() || coupon.accrualStart_ < valDate)
                return false;
            if (coupon.observations_.front().rateStart_ != coupon.accrualStart_ || coupon.observations_.back().rateEnd_ != coupon.accrualEnd_)
                return false;
            return OisObservationsAreContiguousUnfixed(coupon.observations_);
        }

        Vector_<> CollectSubTimes(const Vector_<>& simTimes, double tStart, double tEnd) {
            Vector_<> subTimes{tStart, tEnd};
            for (const double s : simTimes)
                if (tStart < s && s < tEnd)
                    subTimes.push_back(s);
            std::sort(subTimes.begin(), subTimes.end());
            subTimes.erase(std::unique(subTimes.begin(), subTimes.end()), subTimes.end());
            return subTimes;
        }

        template <class T_>
        T_ ComputeActiveContiguousOisConvexity(const AAD::GSR_<T_>& kernel,
                                               const Vector_<>& simTimes,
                                               double tObs,
                                               double tStart,
                                               double tEnd,
                                               double tPay) {
            if (std::abs(tPay - tEnd) <= 1e-12 || tEnd <= tStart)
                return T_(0.0);
            const auto bEndPay = kernel.GaussianBondLoading(tEnd, tPay);
            T_ gamma(0.0);
            if (tStart > tObs)
                gamma -= BilinearActive(kernel.GaussianBondLoading(tStart, tEnd), ActiveStateVariance(kernel, tObs, tStart), bEndPay);
            const auto subTimes = CollectSubTimes(simTimes, tStart, tEnd);
            for (size_t i = 1; i < subTimes.size(); ++i) {
                const double mid = 0.5 * (subTimes[i - 1] + subTimes[i]);
                gamma -= BilinearActive(kernel.GaussianBondLoading(mid, tEnd), ActiveStateVariance(kernel, subTimes[i - 1], subTimes[i]), bEndPay);
            }
            return gamma;
        }

        bool IsPaymentAlive(const Date_& payDate, const Date_& obsDate, PaymentBoundary_ boundary) {
            return boundary == PaymentBoundary_::Value_::PrePayment ? (payDate >= obsDate) : (payDate > obsDate);
        }

        Vector_<> ComputeObservationCreditWeights(const XvaEvaluationConfig_& config, bool computeCva) {
            const size_t nObs = config.clockGrid_.observationDates_.size();
            Vector_<> obsWeights(nObs, 0.0);
            const size_t nIntervals = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
            const auto& party = computeCva ? config.counterpartyCredit_ : config.ownCredit_;
            if (!party.has_value() || nIntervals == 0)
                return obsWeights;
            const auto& otherParty = computeCva ? config.ownCredit_ : config.counterpartyCredit_;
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
            return obsWeights;
        }

        template <class T_> Vector_<ActiveStep_<T_>> BuildActiveSteps(const AAD::GSR_<T_>& kernel, const Vector_<>& simTimes) {
            const size_t nSim = simTimes.size();
            const size_t nFactors = kernel.NumFactors();
            const auto& corr = kernel.FactorCorrelations();
            Vector_<ActiveStep_<T_>> steps(nSim);
            for (size_t k = 1; k < nSim; ++k) {
                const double from = simTimes[k - 1];
                const double to = simTimes[k];
                const double dt = to - from;
                const double sqrtDt = std::sqrt(dt);
                const auto g = kernel.FactorVolatilities(from);
                const auto h = kernel.ShortRateLoadings(from);

                ActiveStep_<T_> step;
                step.loading_ = kernel.GaussianBondLoading(from, to);
                step.stateVol_.Resize(nFactors);
                step.normals_.Resize(nFactors);
                for (size_t i = 0; i < nFactors; ++i) {
                    step.stateVol_[i] = g[i] * sqrtDt;
                    step.normals_[i] = T_(0.5 * dt * sqrtDt) * h[i] * g[i];
                }
                T_ bridgeVar(0.0);
                for (size_t i = 0; i < nFactors; ++i)
                    for (size_t j = 0; j < nFactors; ++j)
                        bridgeVar += h[i] * g[i] * corr(static_cast<int>(i), static_cast<int>(j)) * h[j] * g[j];
                bridgeVar *= T_(dt * dt * dt / 12.0);
                if constexpr (std::is_same_v<T_, Rec_>) {
                    step.bridgeVol_ = AAD::Jit::Select(bridgeVar > 0.0, Dal::sqrt(Dal::max(bridgeVar, Rec_(1e-300))), Rec_(0.0));
                } else {
                    step.bridgeVol_ = Value(bridgeVar) > 0.0 ? Dal::sqrt(bridgeVar) : T_(0.0);
                }
                const auto meanFrom = ActiveDiscountedMean(kernel, from);
                const auto varFrom = kernel.GaussianVariance(from);
                step.drift_ = kernel.InitialLogDiscount(from) - kernel.InitialLogDiscount(to) - DotActive(step.loading_, meanFrom) +
                              T_(0.5) * QuadraticActive(step.loading_, varFrom) + T_(2.0) * bridgeVar;
                steps[k] = std::move(step);
            }
            return steps;
        }

        template <class T_>
        void AddActiveFloatCoupon(const AAD::GSR_<T_>& kernel,
                                  const GsrPathEngine_& refEngine,
                                  const Date_& evalDate,
                                  const Date_& obsDate,
                                  size_t tradeIdx,
                                  const FloatCouponSpec_& flt,
                                  ActiveObsPlan_<T_>* plan) {
            const T_ scale = ActiveProjectionScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
            const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
            if (flt.fixingDate_ <= obsDate) {
                ActiveFloatFixed_<T_> entry;
                entry.tradeIdx_ = tradeIdx;
                entry.notional_ = flt.notional_;
                entry.rateAccrual_ = flt.rateAccrual_;
                entry.payAccrual_ = flt.payAccrual_;
                entry.spread_ = flt.spread_;
                entry.scale_ = scale;
                entry.payBond_ = PrepareActiveBond(kernel, evalDate, obsDate, flt.paymentDate_);
                if (flt.historicalFixing_.has_value()) {
                    entry.hasKnownRate_ = true;
                    entry.knownRate_ = T_(*flt.historicalFixing_);
                } else if (flt.fixingDate_ == evalDate) {
                    entry.hasKnownRate_ = true;
                    const T_ pS = Dal::exp(kernel.InitialLogDiscount((flt.accrualStart_ - evalDate) / DAYS_PER_YEAR));
                    const T_ pE = Dal::exp(kernel.InitialLogDiscount((flt.accrualEnd_ - evalDate) / DAYS_PER_YEAR));
                    entry.knownRate_ = (scale * pS / pE - T_(1.0)) / flt.rateAccrual_;
                } else {
                    entry.fixSimIdx_ = refEngine.DateIndex(flt.fixingDate_);
                    entry.fixStart_ = PrepareActiveBond(kernel, evalDate, flt.fixingDate_, flt.accrualStart_);
                    entry.fixEnd_ = PrepareActiveBond(kernel, evalDate, flt.fixingDate_, flt.accrualEnd_);
                }
                plan->floatFixed_.push_back(std::move(entry));
                return;
            }
            const auto payBond = PrepareActiveBond(kernel, evalDate, obsDate, flt.paymentDate_);
            const double tFix = (flt.fixingDate_ - evalDate) / DAYS_PER_YEAR;
            const double tStart = (flt.accrualStart_ - evalDate) / DAYS_PER_YEAR;
            const double tEnd = (flt.accrualEnd_ - evalDate) / DAYS_PER_YEAR;
            const double tPay = (flt.paymentDate_ - evalDate) / DAYS_PER_YEAR;
            const T_ gamma = BilinearActive(kernel.GaussianBondLoading(tStart, tEnd), ActiveStateVariance(kernel, tObs, tFix),
                                            DiffActive(kernel.GaussianBondLoading(tFix, tEnd), kernel.GaussianBondLoading(tFix, tPay)));
            ActiveFloatUnfixed_<T_> entry;
            entry.tradeIdx_ = tradeIdx;
            entry.notional_ = flt.notional_;
            entry.rateAccrual_ = flt.rateAccrual_;
            entry.payAccrual_ = flt.payAccrual_;
            entry.spread_ = flt.spread_;
            entry.scaledConvexity_ = scale * Dal::exp(gamma);
            entry.fwdRatioBond_ = CombineActiveRatioAndPay(PrepareActiveBond(kernel, evalDate, obsDate, flt.accrualStart_),
                                                           PrepareActiveBond(kernel, evalDate, obsDate, flt.accrualEnd_), payBond);
            entry.payBond_ = payBond;
            plan->floatUnfixed_.push_back(std::move(entry));
        }

        template <class T_>
        void AddActiveFraCoupon(const AAD::GSR_<T_>& kernel,
                                const GsrPathEngine_& refEngine,
                                const Date_& evalDate,
                                const Date_& obsDate,
                                size_t tradeIdx,
                                const FraSpec_& fra,
                                ActiveObsPlan_<T_>* plan) {
            const T_ scale = ActiveProjectionScale(kernel, evalDate, fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
            const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
            if (fra.fixingDate_ <= obsDate) {
                ActiveFraFixed_<T_> entry;
                entry.tradeIdx_ = tradeIdx;
                entry.inAdvanceDiscounted_ = fra.inAdvanceDiscounted_;
                entry.notional_ = fra.notional_;
                entry.fixedRate_ = fra.fixedRate_;
                entry.accrual_ = fra.accrual_;
                entry.scale_ = scale;
                entry.payBond_ = PrepareActiveBond(kernel, evalDate, obsDate, fra.paymentDate_);
                if (fra.historicalFixing_.has_value()) {
                    entry.hasKnownRate_ = true;
                    entry.knownRate_ = T_(*fra.historicalFixing_);
                } else if (fra.fixingDate_ == evalDate) {
                    entry.hasKnownRate_ = true;
                    const T_ pS = Dal::exp(kernel.InitialLogDiscount((fra.accrualStart_ - evalDate) / DAYS_PER_YEAR));
                    const T_ pE = Dal::exp(kernel.InitialLogDiscount((fra.accrualEnd_ - evalDate) / DAYS_PER_YEAR));
                    entry.knownRate_ = (scale * pS / pE - T_(1.0)) / fra.accrual_;
                } else {
                    entry.fixSimIdx_ = refEngine.DateIndex(fra.fixingDate_);
                    entry.fixStart_ = PrepareActiveBond(kernel, evalDate, fra.fixingDate_, fra.accrualStart_);
                    entry.fixEnd_ = PrepareActiveBond(kernel, evalDate, fra.fixingDate_, fra.accrualEnd_);
                }
                plan->fraFixed_.push_back(std::move(entry));
                return;
            }
            const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
            const auto payBond = PrepareActiveBond(kernel, evalDate, obsDate, effPay);
            const double tFix = (fra.fixingDate_ - evalDate) / DAYS_PER_YEAR;
            const double tStart = (fra.accrualStart_ - evalDate) / DAYS_PER_YEAR;
            const double tEnd = (fra.accrualEnd_ - evalDate) / DAYS_PER_YEAR;
            const double tPay = (effPay - evalDate) / DAYS_PER_YEAR;
            const T_ gamma = BilinearActive(kernel.GaussianBondLoading(tStart, tEnd), ActiveStateVariance(kernel, tObs, tFix),
                                            DiffActive(kernel.GaussianBondLoading(tFix, tEnd), kernel.GaussianBondLoading(tFix, tPay)));
            ActiveFraUnfixed_<T_> entry;
            entry.tradeIdx_ = tradeIdx;
            entry.notional_ = fra.notional_;
            entry.fixedRate_ = fra.fixedRate_;
            entry.accrual_ = fra.accrual_;
            entry.scaledConvexity_ = scale * Dal::exp(gamma);
            entry.fwdRatioBond_ = CombineActiveRatioAndPay(PrepareActiveBond(kernel, evalDate, obsDate, fra.accrualStart_),
                                                           PrepareActiveBond(kernel, evalDate, obsDate, fra.accrualEnd_), payBond);
            entry.payBond_ = payBond;
            plan->fraUnfixed_.push_back(std::move(entry));
        }

        struct UnobsOisRow_ {
            Date_ s_, e_;
            double ts_, te_, w_;
        };

        template <class T_>
        T_ ComputeUnobsOisGamma(const AAD::GSR_<T_>& kernel, double tObs, double tPay, const Vector_<UnobsOisRow_>& unobs) {
            const size_t nFactors = kernel.NumFactors();
            const size_t m = unobs.size();
            Vector_<Vector_<T_>> wLoads(m);
            for (size_t k = 0; k < m; ++k) {
                wLoads[k] = kernel.GaussianBondLoading(unobs[k].ts_, unobs[k].te_);
                for (auto& x : wLoads[k])
                    x *= unobs[k].w_;
            }
            Vector_<T_> suffix(nFactors, T_(0.0));
            T_ gamma(0.0);
            for (size_t k = m; k-- > 0;) {
                const auto vOS = ActiveStateVariance(kernel, tObs, unobs[k].ts_);
                const auto bRow = kernel.GaussianBondLoading(unobs[k].ts_, unobs[k].te_);
                const double w = unobs[k].w_;
                gamma += T_(0.5 * (w + w * w)) * BilinearActive(bRow, vOS, bRow);
                gamma -= T_(w) * BilinearActive(bRow, vOS, kernel.GaussianBondLoading(unobs[k].ts_, tPay));
                if (k + 1 < m)
                    gamma += BilinearActive(wLoads[k], vOS, suffix);
                for (size_t f = 0; f < nFactors; ++f)
                    suffix[f] += wLoads[k][f];
            }
            return gamma;
        }

        template <class T_>
        ActiveBond_<T_> BuildUnobsOisTailBond(const AAD::GSR_<T_>& kernel,
                                              const Date_& evalDate,
                                              const Date_& obsDate,
                                              const Date_& payDate,
                                              const ActiveBond_<T_>& payBond,
                                              Vector_<UnobsOisRow_> unobs) {
            if (unobs.empty())
                return payBond;
            std::sort(unobs.begin(), unobs.end(), [](const auto& a, const auto& b) { return a.ts_ != b.ts_ ? a.ts_ < b.ts_ : a.te_ < b.te_; });
            ActiveBond_<T_> tail = payBond;
            tail.intercept_ += ComputeUnobsOisGamma(kernel, (obsDate - evalDate) / DAYS_PER_YEAR, (payDate - evalDate) / DAYS_PER_YEAR, unobs);
            for (const auto& row : unobs) {
                const auto bS = PrepareActiveBond(kernel, evalDate, obsDate, row.s_);
                const auto bE = PrepareActiveBond(kernel, evalDate, obsDate, row.e_);
                tail.intercept_ += T_(row.w_) * (bS.intercept_ - bE.intercept_);
                for (size_t f = 0; f < kernel.NumFactors(); ++f)
                    tail.loading_[f] += T_(row.w_) * (bS.loading_[f] - bE.loading_[f]);
            }
            return tail;
        }

        template <class T_>
        void PrepareActiveTelescopedOis(const AAD::GSR_<T_>& kernel,
                                        const GsrPathEngine_& refEngine,
                                        const Vector_<>& simTimes,
                                        const Date_& evalDate,
                                        const Date_& obsDate,
                                        const OisCouponSpec_& ois,
                                        ActiveOis_<T_>* entry) {
            entry->useBankAccount_ = true;
            const Date_ realizedEnd = std::min(obsDate, ois.accrualEnd_);
            if (realizedEnd > ois.accrualStart_) {
                entry->bankStartSimIdx_ = refEngine.DateIndex(ois.accrualStart_);
                entry->bankEndSimIdx_ = refEngine.DateIndex(realizedEnd);
            }
            if (obsDate >= ois.accrualEnd_) {
                entry->tailBond_ = entry->payBond_;
                return;
            }
            const Date_ tailStart = std::max(obsDate, ois.accrualStart_);
            const T_ gamma = ComputeActiveContiguousOisConvexity(kernel, simTimes, (obsDate - evalDate) / DAYS_PER_YEAR,
                                                                 (tailStart - evalDate) / DAYS_PER_YEAR,
                                                                 (ois.accrualEnd_ - evalDate) / DAYS_PER_YEAR,
                                                                 (ois.paymentDate_ - evalDate) / DAYS_PER_YEAR);
            entry->tailBond_ = CombineActiveRatioAndPay(PrepareActiveBond(kernel, evalDate, obsDate, tailStart),
                                                        PrepareActiveBond(kernel, evalDate, obsDate, ois.accrualEnd_), entry->payBond_);
            entry->tailBond_.intercept_ += gamma;
        }

        template <class T_>
        void AddActiveOisCoupon(const AAD::GSR_<T_>& kernel,
                                const GsrPathEngine_& refEngine,
                                const Vector_<>& simTimes,
                                const Date_& evalDate,
                                const Date_& obsDate,
                                size_t tradeIdx,
                                const OisCouponSpec_& ois,
                                ActiveObsPlan_<T_>* plan) {
            double totalAccrual = 0.0;
            for (const auto& obs : ois.observations_)
                totalAccrual += obs.compoundingAccrual_;

            ActiveOis_<T_> entry;
            entry.tradeIdx_ = tradeIdx;
            entry.notional_ = ois.notional_;
            entry.spreadTerm_ = ois.spread_ * totalAccrual;
            entry.payBond_ = PrepareActiveBond(kernel, evalDate, obsDate, ois.paymentDate_);
            if (CanUseActiveOisTelescoping(ois, evalDate)) {
                PrepareActiveTelescopedOis(kernel, refEngine, simTimes, evalDate, obsDate, ois, &entry);
                plan->ois_.push_back(std::move(entry));
                return;
            }
            Vector_<UnobsOisRow_> unobs;
            for (const auto& obs : ois.observations_) {
                if (obs.rateStart_ > obsDate) {
                    unobs.push_back({obs.rateStart_, obs.rateEnd_, (obs.rateStart_ - evalDate) / DAYS_PER_YEAR,
                                     (obs.rateEnd_ - evalDate) / DAYS_PER_YEAR, obs.compoundingAccrual_ / obs.rateAccrual_});
                } else if (obs.historicalFixing_.has_value()) {
                    entry.histFactor_ *= T_(1.0 + obs.compoundingAccrual_ * (*obs.historicalFixing_));
                } else if (obs.rateStart_ == evalDate) {
                    const T_ pS = Dal::exp(kernel.InitialLogDiscount((obs.rateStart_ - evalDate) / DAYS_PER_YEAR));
                    const T_ pE = Dal::exp(kernel.InitialLogDiscount((obs.rateEnd_ - evalDate) / DAYS_PER_YEAR));
                    entry.histFactor_ *= T_(1.0) + obs.compoundingAccrual_ * (pS / pE - T_(1.0)) / obs.rateAccrual_;
                } else {
                    entry.simFixings_.push_back({refEngine.DateIndex(obs.rateStart_), obs.rateAccrual_, obs.compoundingAccrual_,
                                                 PrepareActiveBond(kernel, evalDate, obs.rateStart_, obs.rateEnd_)});
                }
            }
            entry.tailBond_ = BuildUnobsOisTailBond(kernel, evalDate, obsDate, ois.paymentDate_, entry.payBond_, std::move(unobs));
            plan->ois_.push_back(std::move(entry));
        }

        template <class T_>
        void AddActiveFixedAndFloat(const AAD::GSR_<T_>& kernel,
                                    const GsrPathEngine_& refEngine,
                                    const Date_& evalDate,
                                    const Date_& obsDate,
                                    PaymentBoundary_ boundary,
                                    size_t tradeIdx,
                                    const XvaTrade_& tr,
                                    ActiveObsPlan_<T_>* plan) {
            for (const auto& fix : tr.fixedCoupons_)
                if (IsPaymentAlive(fix.paymentDate_, obsDate, boundary))
                    plan->fixed_.push_back({tradeIdx, fix.amount_, PrepareActiveBond(kernel, evalDate, obsDate, fix.paymentDate_)});
            for (const auto& flt : tr.floatCoupons_)
                if (IsPaymentAlive(flt.paymentDate_, obsDate, boundary))
                    AddActiveFloatCoupon(kernel, refEngine, evalDate, obsDate, tradeIdx, flt, plan);
        }

        template <class T_>
        void AddTradeToActiveObsPlan(const AAD::GSR_<T_>& kernel,
                                     const GsrPathEngine_& refEngine,
                                     const Date_& evalDate,
                                     const Date_& obsDate,
                                     PaymentBoundary_ boundary,
                                     size_t tradeIdx,
                                     const XvaTrade_& tr,
                                     ActiveObsPlan_<T_>* plan) {
            AddActiveFixedAndFloat(kernel, refEngine, evalDate, obsDate, boundary, tradeIdx, tr, plan);
            for (const auto& fra : tr.fras_)
                if (IsPaymentAlive(fra.paymentDate_, obsDate, boundary))
                    AddActiveFraCoupon(kernel, refEngine, evalDate, obsDate, tradeIdx, fra, plan);
            for (const auto& ois : tr.oisCoupons_)
                if (IsPaymentAlive(ois.paymentDate_, obsDate, boundary))
                    AddActiveOisCoupon(kernel, refEngine, refEngine.SimTimes(), evalDate, obsDate, tradeIdx, ois, plan);
        }

        template <class T_>
        Vector_<ActiveObsPlan_<T_>> BuildActiveObsPlans(const AAD::GSR_<T_>& kernel,
                                                        const GsrPathEngine_& refEngine,
                                                        const Vector_<XvaTrade_>& trades,
                                                        const XvaEvaluationConfig_& config,
                                                        const Vector_<>& obsWeights) {
            const Date_ evalDate = config.clockGrid_.valuationDate_;
            const auto& obsDates = config.clockGrid_.observationDates_;
            Vector_<ActiveObsPlan_<T_>> plans(obsDates.size());
            for (size_t o = 0; o < obsDates.size(); ++o) {
                if (obsWeights[o] == 0.0)
                    continue;
                plans[o].obsSimIdx_ = refEngine.DateIndex(obsDates[o]);
                for (size_t t = 0; t < trades.size(); ++t)
                    AddTradeToActiveObsPlan(kernel, refEngine, evalDate, obsDates[o], config.paymentBoundary_, t, trades[t], &plans[o]);
            }
            return plans;
        }

        template <class T_, class NormAccess_>
        void EvolveActiveGsrPath(const Vector_<ActiveStep_<T_>>& steps,
                                 const Matrix_<>& corrLower,
                                 size_t nFactors,
                                 const NormAccess_& normAt,
                                 Vector_<Vector_<T_>>* pathStates,
                                 Vector_<T_>* pathLogN) {
            const size_t nSim = steps.size();
            for (size_t f = 0; f < nFactors; ++f)
                (*pathStates)[0][f] = T_(0.0);
            (*pathLogN)[0] = T_(0.0);

            Vector_<T_> correlated(nFactors, T_(0.0));
            size_t slot = 0;
            for (size_t k = 1; k < nSim; ++k) {
                const auto& step = steps[k];
                for (size_t i = 0; i < nFactors; ++i) {
                    T_ w(0.0);
                    for (size_t j = 0; j <= i; ++j)
                        w += T_(corrLower(static_cast<int>(i), static_cast<int>(j))) * normAt(slot + j);
                    correlated[i] = w;
                }
                T_ dLogN = step.drift_ + step.bridgeVol_ * normAt(slot + nFactors);
                for (size_t i = 0; i < nFactors; ++i) {
                    dLogN += step.loading_[i] * (*pathStates)[k - 1][i] + step.normals_[i] * correlated[i];
                    (*pathStates)[k][i] = (*pathStates)[k - 1][i] + step.stateVol_[i] * correlated[i];
                }
                (*pathLogN)[k] = (*pathLogN)[k - 1] + dLogN;
                slot += nFactors + 1;
            }
        }

        template <class T_>
        void EvalActiveFloatAndFra(const ActiveObsPlan_<T_>& plan,
                                   const Vector_<Vector_<T_>>& pathStates,
                                   const Vector_<T_>& obsState,
                                   Vector_<T_>* tradeMtm) {
            for (const auto& flt : plan.floatFixed_) {
                T_ rate = flt.knownRate_;
                if (!flt.hasKnownRate_)
                    rate = (flt.scale_ * EvalActiveBond(flt.fixStart_, pathStates[flt.fixSimIdx_]) /
                                EvalActiveBond(flt.fixEnd_, pathStates[flt.fixSimIdx_]) -
                            T_(1.0)) /
                           flt.rateAccrual_;
                (*tradeMtm)[flt.tradeIdx_] += (flt.notional_ * flt.payAccrual_) * (rate + T_(flt.spread_)) * EvalActiveBond(flt.payBond_, obsState);
            }
            for (const auto& flt : plan.floatUnfixed_) {
                const T_ dfPay = EvalActiveBond(flt.payBond_, obsState);
                const T_ expRatePay = (flt.scaledConvexity_ * EvalActiveBond(flt.fwdRatioBond_, obsState) - dfPay) / flt.rateAccrual_;
                (*tradeMtm)[flt.tradeIdx_] += (flt.notional_ * flt.payAccrual_) * (expRatePay + flt.spread_ * dfPay);
            }
            for (const auto& fra : plan.fraFixed_) {
                T_ rate = fra.knownRate_;
                if (!fra.hasKnownRate_)
                    rate = (fra.scale_ * EvalActiveBond(fra.fixStart_, pathStates[fra.fixSimIdx_]) /
                                EvalActiveBond(fra.fixEnd_, pathStates[fra.fixSimIdx_]) -
                            T_(1.0)) /
                           fra.accrual_;
                T_ amount = fra.accrual_ * (rate - T_(fra.fixedRate_));
                if (fra.inAdvanceDiscounted_)
                    amount = amount / (T_(1.0) + fra.accrual_ * rate);
                (*tradeMtm)[fra.tradeIdx_] += fra.notional_ * amount * EvalActiveBond(fra.payBond_, obsState);
            }
        }

        template <class T_>
        T_ EvalActiveOisRealized(const ActiveOis_<T_>& ois, const Vector_<Vector_<T_>>& pathStates, const Vector_<T_>& pathLogN) {
            T_ realized = ois.histFactor_;
            if (ois.useBankAccount_) {
                if (ois.bankEndSimIdx_ > ois.bankStartSimIdx_)
                    realized *= Dal::exp(pathLogN[ois.bankEndSimIdx_] - pathLogN[ois.bankStartSimIdx_]);
                return realized;
            }
            for (const auto& fix : ois.simFixings_) {
                const T_ pOv = EvalActiveBond(fix.overnightBond_, pathStates[fix.simIdx_]);
                realized *= T_(1.0) + fix.compAccrual_ * (T_(1.0) / pOv - T_(1.0)) / fix.rateAccrual_;
            }
            return realized;
        }

        template <class T_>
        void EvaluateActivePlanTrades(const ActiveObsPlan_<T_>& plan,
                                      const Vector_<Vector_<T_>>& pathStates,
                                      const Vector_<T_>& pathLogN,
                                      Vector_<T_>* tradeMtm) {
            const auto& obsState = pathStates[plan.obsSimIdx_];
            for (auto& v : *tradeMtm)
                v = T_(0.0);
            for (const auto& fix : plan.fixed_)
                (*tradeMtm)[fix.tradeIdx_] += fix.amount_ * EvalActiveBond(fix.payBond_, obsState);
            EvalActiveFloatAndFra(plan, pathStates, obsState, tradeMtm);
            for (const auto& fra : plan.fraUnfixed_) {
                const T_ expRatioPay = fra.scaledConvexity_ * EvalActiveBond(fra.fwdRatioBond_, obsState);
                const T_ dfPay = EvalActiveBond(fra.payBond_, obsState);
                (*tradeMtm)[fra.tradeIdx_] += fra.notional_ * (expRatioPay - T_(1.0 + fra.accrual_ * fra.fixedRate_) * dfPay);
            }
            for (const auto& ois : plan.ois_) {
                const T_ realized = EvalActiveOisRealized(ois, pathStates, pathLogN);
                (*tradeMtm)[ois.tradeIdx_] +=
                    ois.notional_ * (realized * EvalActiveBond(ois.tailBond_, obsState) + T_(ois.spreadTerm_ - 1.0) * EvalActiveBond(ois.payBond_, obsState));
            }
        }

        template <class T_>
        T_ AccumulatePathXva(const Vector_<ActiveObsPlan_<T_>>& plans,
                             const Vector_<>& obsWeights,
                             const Vector_<NettingSetGrouping_>& groupings,
                             const Vector_<Vector_<T_>>& pathStates,
                             const Vector_<T_>& pathLogN,
                             size_t nTrades,
                             double smoothEps,
                             bool computeCva) {
            Vector_<T_> tradeMtm(nTrades, T_(0.0));
            T_ pathAdj(0.0);
            for (size_t o = 0; o < plans.size(); ++o) {
                if (obsWeights[o] == 0.0)
                    continue;
                EvaluateActivePlanTrades(plans[o], pathStates, pathLogN, &tradeMtm);
                const T_ dfObs = Dal::exp(-pathLogN[plans[o].obsSimIdx_]);
                for (const auto& g : groupings) {
                    T_ netMtm(0.0);
                    for (const size_t idx : g.tradeIndices_)
                        netMtm += tradeMtm[idx];
                    const T_ expVal = computeCva ? SmoothPositivePart(netMtm, smoothEps) : SmoothNegativePart(netMtm, smoothEps);
                    pathAdj += T_(obsWeights[o]) * dfObs * expVal;
                }
            }
            return pathAdj;
        }

        struct ActiveSweepOutput_ {
            double value_ = 0.0;
            Vector_<String_> labels_;
            Vector_<> sensitivities_;
            XvaAadDiagnostics_ diagnostics_;
        };

        template <class PackT_>
        void FillSimdNormalsTile(Random_* gen, size_t dim, size_t packs, Vector_<>* scratch, std::vector<PackT_>* tile) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            for (size_t p = 0; p < packs; ++p) {
                for (size_t l = 0; l < LANES; ++l) {
                    gen->FillNormal(scratch);
                    for (size_t d = 0; d < dim; ++d)
                        (*tile)[p * dim + d][l] = (*scratch)[d];
                }
            }
        }

        template <class PackT_>
        void AccumulateRemainderPaths(const AAD::Jit::Kernel_& kernel,
                                      Random_* gen,
                                      size_t nParams,
                                      size_t dim,
                                      size_t remPaths,
                                      Vector_<>* draw,
                                      std::vector<PackT_>* space,
                                      double* primalSum,
                                      Vector_<>* adjSum) {
            for (size_t d = 0; d < dim; ++d)
                (*space)[nParams + d].fill(0.0);
            for (size_t l = 0; l < remPaths; ++l) {
                gen->FillNormal(draw);
                for (size_t d = 0; d < dim; ++d)
                    (*space)[nParams + d][l] = (*draw)[d];
            }
            kernel.Forward(space->data());
            kernel.ClearSeeds(space->data());
            for (size_t l = 0; l < remPaths; ++l)
                (*space)[kernel.outputSeeds_[0]][l] = 1.0;
            kernel.ClearAdjoints(space->data());
            kernel.Reverse(space->data());
            for (size_t l = 0; l < remPaths; ++l) {
                *primalSum += (*space)[kernel.outputs_[0]][l];
                for (size_t i = 0; i < nParams; ++i)
                    (*adjSum)[i] += (*space)[kernel.primalPacks_ + i][l];
            }
        }

        template <class PackT_>
        bool ExecuteCompiledZeroDimKernel(const AAD::Jit::Kernel_& kernel,
                                          size_t nParams,
                                          double scale,
                                          std::vector<PackT_>* space,
                                          double* valueOut,
                                          Vector_<>* sensOut) {
            kernel.Forward(space->data());
            kernel.ClearSeeds(space->data());
            (*space)[kernel.outputSeeds_[0]][0] = 1.0;
            kernel.ClearAdjoints(space->data());
            kernel.Reverse(space->data());
            *valueOut = scale * (*space)[kernel.outputs_[0]][0];
            sensOut->Resize(nParams);
            for (size_t i = 0; i < nParams; ++i)
                (*sensOut)[i] = scale * (*space)[kernel.primalPacks_ + i][0];
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        template <class PackT_>
        void ReducePackOutputsAndAdjoints(const AAD::Jit::Kernel_& kernel,
                                          const PackT_& outAcc,
                                          const std::vector<PackT_>& space,
                                          size_t nParams,
                                          double* primalSum,
                                          Vector_<>* adjSum) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            for (size_t l = 0; l < LANES; ++l) {
                *primalSum += outAcc[l];
                for (size_t i = 0; i < nParams; ++i)
                    (*adjSum)[i] += space[kernel.primalPacks_ + i][l];
            }
        }

        template <class PackT_>
        bool ExecuteCompiledMarketKernelTyped(const AAD::Jit::Kernel_& kernel,
                                              const Vector_<>& paramValues,
                                              size_t dim,
                                              const XvaSimulationSettings_& simSettings,
                                              double seedWeight,
                                              double* valueOut,
                                              Vector_<>* sensOut) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramValues.size();
            const size_t nPaths = simSettings.nPaths_;
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < nParams; ++i)
                space[i].fill(paramValues[i]);
            kernel.Prepare(space.data());
            if (dim == 0)
                return ExecuteCompiledZeroDimKernel(kernel, nParams, seedWeight * static_cast<double>(nPaths), &space, valueOut, sensOut);

            auto gen = CreateRiskGenerator(simSettings, dim, simSettings.pathOffset_);
            Vector_<> draw(dim);
            const size_t fullPacks = nPaths / LANES;
            const size_t remPaths = nPaths % LANES;
            constexpr size_t TILE_PACKS = 32;
            std::vector<PackT_> tile(std::min(TILE_PACKS, std::max<size_t>(1, fullPacks)) * dim);

            kernel.ClearSeeds(space.data());
            space[kernel.outputSeeds_[0]].fill(1.0);
            kernel.ClearAdjoints(space.data());
            PackT_ outAcc{};
            outAcc.fill(0.0);
            for (size_t done = 0; done < fullPacks; done += TILE_PACKS) {
                const size_t packs = std::min(TILE_PACKS, fullPacks - done);
                FillSimdNormalsTile(gen.get(), dim, packs, &draw, &tile);
                if (kernel.RunBatch(space.data(), tile.data(), packs, &outAcc) != 0)
                    return false;
            }
            double primalSum = 0.0;
            Vector_<> adjSum(nParams, 0.0);
            ReducePackOutputsAndAdjoints(kernel, outAcc, space, nParams, &primalSum, &adjSum);
            if (remPaths > 0)
                AccumulateRemainderPaths(kernel, gen.get(), nParams, dim, remPaths, &draw, &space, &primalSum, &adjSum);

            *valueOut = seedWeight * primalSum;
            sensOut->Resize(nParams);
            for (size_t i = 0; i < nParams; ++i)
                (*sensOut)[i] = seedWeight * adjSum[i];
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        template <class ModelDataT_>
        AAD::Jit::Kernel_ CompileMarketXvaKernel(const ModelDataT_& modelData,
                                                 const GsrPathEngine_& refEngine,
                                                 const Vector_<XvaTrade_>& trades,
                                                 const Vector_<NettingSetGrouping_>& groupings,
                                                 const Vector_<>& obsWeights,
                                                 const XvaEvaluationConfig_& config,
                                                 const XvaMarketRiskSettings_& riskSettings,
                                                 bool computeCva,
                                                 Vector_<>* paramValues,
                                                 Vector_<String_>* labels) {
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            AAD::GSR_<Rec_> kernel(modelData);
            const auto& params = kernel.Parameters();
            paramValues->reserve(params.size());
            for (Rec_* p : params) {
                const double v = p->PrimalValue();
                paramValues->push_back(v);
                *p = scope.MarkInput(v);
            }
            kernel.ResetAnchorsForRecording();
            const auto steps = BuildActiveSteps(kernel, refEngine.SimTimes());
            const auto plans = BuildActiveObsPlans(kernel, refEngine, trades, config, obsWeights);
            const size_t dim = refEngine.SimDim();
            Vector_<Rec_> zVars;
            zVars.reserve(dim);
            for (size_t d = 0; d < dim; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const Matrix_<> corrLower = AAD::CovarianceFactor(refEngine.FactorCorrelations());
            Vector_<Vector_<Rec_>> pathStates(refEngine.SimDates().size(), Vector_<Rec_>(refEngine.NumFactors(), Rec_(0.0)));
            Vector_<Rec_> pathLogN(refEngine.SimDates().size(), Rec_(0.0));
            EvolveActiveGsrPath(steps, corrLower, refEngine.NumFactors(), [&](size_t idx) { return zVars[idx]; }, &pathStates, &pathLogN);
            scope.MarkOutput(
                AccumulatePathXva(plans, obsWeights, groupings, pathStates, pathLogN, trades.size(), riskSettings.smoothEpsilon_, computeCva));
            *labels = kernel.ParameterLabels();
            return scope.CompileWide();
        }

        template <class ModelDataT_>
        bool TryRunMarketAadJit(const ModelDataT_& modelData,
                                const GsrPathEngine_& refEngine,
                                const Vector_<XvaTrade_>& trades,
                                const Vector_<NettingSetGrouping_>& groupings,
                                const Vector_<>& obsWeights,
                                const XvaEvaluationConfig_& config,
                                const XvaMarketRiskSettings_& riskSettings,
                                double seedWeight,
                                bool computeCva,
                                ActiveSweepOutput_* out) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                out->diagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            const auto t0 = std::chrono::steady_clock::now();
            try {
                Vector_<> paramValues;
                Vector_<String_> labels;
                const AAD::Jit::Kernel_ compiled =
                    CompileMarketXvaKernel(modelData, refEngine, trades, groupings, obsWeights, config, riskSettings, computeCva, &paramValues, &labels);
                const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                const bool ok = compiled.lanes_ == 8
                                    ? ExecuteCompiledMarketKernelTyped<AAD::Jit::Pack512_>(compiled, paramValues, refEngine.SimDim(),
                                                                                           config.simulation_, seedWeight, &out->value_,
                                                                                           &out->sensitivities_)
                                    : ExecuteCompiledMarketKernelTyped<AAD::Jit::Pack_>(compiled, paramValues, refEngine.SimDim(),
                                                                                        config.simulation_, seedWeight, &out->value_,
                                                                                        &out->sensitivities_);
                if (!ok) {
                    out->diagnostics_.fallbackReason_ = "JIT runtime guard triggered";
                    return false;
                }
                out->labels_ = std::move(labels);
                out->diagnostics_.usedCompiledJit_ = true;
                out->diagnostics_.jitLanes_ = compiled.lanes_;
                out->diagnostics_.jitCodeBytes_ = compiled.codeBytes_;
                out->diagnostics_.jitCompileSeconds_ = compileSec;
                out->diagnostics_.aadEngine_ = AAD::CurrentEngine();
                return true;
            } catch (const AAD::Jit::Unsupported_& e) {
                out->diagnostics_.fallbackReason_ = e.reason_;
                return false;
            } catch (...) {
                out->diagnostics_.fallbackReason_ = "JIT compilation exception";
                return false;
            }
        }

        template <class ModelDataT_>
        ActiveSweepOutput_ RunMarketAadTapeFallback(const ModelDataT_& modelData,
                                                    const GsrPathEngine_& refEngine,
                                                    const Vector_<XvaTrade_>& trades,
                                                    const Vector_<NettingSetGrouping_>& groupings,
                                                    const Vector_<>& obsWeights,
                                                    const XvaEvaluationConfig_& config,
                                                    const XvaMarketRiskSettings_& riskSettings,
                                                    double seedWeight,
                                                    bool computeCva,
                                                    const String_& fallbackReason) {
            Clear(*Tape());
            AAD::GSR_<Number_> kernel(modelData);
            const auto& params = kernel.Parameters();
            for (Number_* p : params)
                PutOnTape(*p);
            NewRecording(*Tape());
            kernel.ResetAnchorsForRecording();

            const auto steps = BuildActiveSteps(kernel, refEngine.SimTimes());
            const auto plans = BuildActiveObsPlans(kernel, refEngine, trades, config, obsWeights);
            Mark(*Tape());

            const size_t dim = refEngine.SimDim();
            auto gen = dim > 0 ? CreateRiskGenerator(config.simulation_, dim, config.simulation_.pathOffset_) : nullptr;
            Vector_<> normals(dim);
            const Matrix_<> corrLower = AAD::CovarianceFactor(refEngine.FactorCorrelations());
            Vector_<Vector_<Number_>> pathStates(refEngine.SimDates().size(), Vector_<Number_>(refEngine.NumFactors(), Number_(0.0)));
            Vector_<Number_> pathLogN(refEngine.SimDates().size(), Number_(0.0));

            double totalPrimal = 0.0;
            for (size_t p = 0; p < config.simulation_.nPaths_; ++p) {
                if (gen)
                    gen->FillNormal(&normals);
                EvolveActiveGsrPath(steps, corrLower, refEngine.NumFactors(), [&](size_t idx) { return Number_(normals[idx]); }, &pathStates, &pathLogN);
                const Number_ pathAdj =
                    AccumulatePathXva(plans, obsWeights, groupings, pathStates, pathLogN, trades.size(), riskSettings.smoothEpsilon_, computeCva);
                totalPrimal += seedWeight * Value(pathAdj);
                if (!pathAdj.IsPassive()) {
                    Adjoint(pathAdj) = seedWeight;
                    PropagateToMark(*Tape());
                }
                RewindToMark(*Tape());
            }
            PropagateMarkToStart(*Tape());

            ActiveSweepOutput_ out;
            out.value_ = totalPrimal;
            out.labels_ = kernel.ParameterLabels();
            out.sensitivities_.Resize(params.size());
            for (size_t i = 0; i < params.size(); ++i)
                out.sensitivities_[i] = Adjoint(*params[i]);
            out.diagnostics_.usedCompiledJit_ = false;
            out.diagnostics_.aadEngine_ = AAD::CurrentEngine();
            out.diagnostics_.fallbackReason_ = fallbackReason;
            return out;
        }

        template <class ModelDataT_>
        ActiveSweepOutput_ RunMarketAadSweep(const ModelDataT_& modelData,
                                             const Vector_<XvaTrade_>& trades,
                                             const XvaEvaluationConfig_& config,
                                             const XvaMarketRiskSettings_& riskSettings,
                                             bool computeCva) {
            const auto groupings = BuildNettingSetGroupings(trades);
            const auto requiredDates = CollectRequiredSimulationDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_);
            const GsrPathEngine_ refEngine(modelData, requiredDates, config.simulation_, config.paymentBoundary_);
            const auto obsWeights = ComputeObservationCreditWeights(config, computeCva);
            const double signScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            const double seedWeight = signScale / static_cast<double>(config.simulation_.nPaths_);

            ActiveSweepOutput_ out;
            if (TryRunMarketAadJit(modelData, refEngine, trades, groupings, obsWeights, config, riskSettings, seedWeight, computeCva, &out))
                return out;
            return RunMarketAadTapeFallback(modelData, refEngine, trades, groupings, obsWeights, config, riskSettings, seedWeight, computeCva,
                                            out.diagnostics_.fallbackReason_);
        }

        void ApplyCurveBump(size_t paramIdx,
                            double delta,
                            size_t nDisc,
                            size_t nProjPerRow,
                            size_t nProjTotal,
                            Vector_<>* discLogDf,
                            Matrix_<>* projLogDf) {
            if (paramIdx < nDisc) {
                (*discLogDf)[1 + paramIdx] += delta;
            } else if (paramIdx < nDisc + nProjTotal) {
                const size_t off = paramIdx - nDisc;
                (*projLogDf)(static_cast<int>(off / nProjPerRow), static_cast<int>(1 + (off % nProjPerRow))) += delta;
            }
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
            if (paramIdx < nDisc + nProjTotal)
                ApplyCurveBump(paramIdx, delta, nDisc, nProjPerRow, nProjTotal, &discLogDf, &projLogDf);
            else if (paramIdx < nDisc + nProjTotal + nG)
                gVals[paramIdx - nDisc - nProjTotal] += delta;
            else
                hVals[paramIdx - nDisc - nProjTotal - nG] += delta;

            const GSRModelData_ bumped(
                model.name_,
                Handle_<GSRCurveData_>(new GSRCurveData_(srcCurve.name_, srcCurve.evaluationDate_, srcCurve.currency_, srcCurve.nodeDates_,
                                                         discLogDf, srcCurve.projectionTenors_, projLogDf)),
                Handle_<GSRVolData_>(new GSRVolData_(srcVol.name_, srcVol.gKnotDates_, gVals, srcVol.hKnotDates_, hVals)));
            return riskSettings.smoothEpsilon_ > 0.0 ? RunMarketAadSweep(bumped, trades, config, riskSettings, true).value_
                                                     : EvaluateGsrPortfolioXva(bumped, trades, config).totalCva_;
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
            const size_t nGCols = srcVol.gKnotDates_.size();
            const size_t nGTotal = srcVol.factorNames_.size() * nGCols;
            const size_t nHCols = srcVol.hKnotDates_.size();
            if (paramIdx < nDisc + nProjTotal) {
                ApplyCurveBump(paramIdx, delta, nDisc, nProjPerRow, nProjTotal, &discLogDf, &projLogDf);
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
            return riskSettings.smoothEpsilon_ > 0.0 ? RunMarketAadSweep(bumped, trades, config, riskSettings, true).value_
                                                     : EvaluateGsrPortfolioXva(bumped, trades, config).totalCva_;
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

        template <class T_>
        T_ EvaluateCreditTotal(const Tape::SurvivalCurve_<T_>& partyCurve,
                               const Tape::SurvivalCurve_<T_>* otherCurve,
                               const T_& rec,
                               const Vector_<>& discProfile,
                               const XvaEvaluationConfig_& config,
                               double sign) {
            const auto probs =
                ComputeIntervalDefaultProbabilities<T_>(partyCurve, otherCurve, config.clockGrid_.defaultGrid_, config.defaultWeightMode_);
            const double rho = config.integrationRightWeight_;
            const auto& co = config.clockGrid_.closeoutDateIndex_;
            T_ total(0.0);
            const T_ lgd = T_(1.0) - rec;
            for (size_t k = 0; k < probs.size(); ++k) {
                const double avgExp = (1.0 - rho) * discProfile[co[k]] + rho * discProfile[co[k + 1]];
                total += T_(sign) * lgd * probs[k] * T_(avgExp);
            }
            return total;
        }

        template <class PackT_>
        void RunCreditKernelOutput(const AAD::Jit::Kernel_& kernel,
                                   std::vector<PackT_>* space,
                                   size_t outIdx,
                                   size_t nCHaz,
                                   size_t cRecSlot,
                                   size_t oHazBase,
                                   size_t nOHaz,
                                   size_t oRecSlot,
                                   bool isCva,
                                   CreditRiskResult_* res) {
            kernel.ClearSeeds(space->data());
            (*space)[kernel.outputSeeds_[outIdx]][0] = 1.0;
            kernel.ClearAdjoints(space->data());
            kernel.Reverse(space->data());
            const double val = (*space)[kernel.outputs_[outIdx]][0];
            const size_t adjBase = kernel.primalPacks_;
            if (isCva) {
                res->cva_ = val;
                res->cvaCounterpartyHazardDelta_.Resize(nCHaz);
                for (size_t i = 0; i < nCHaz; ++i)
                    res->cvaCounterpartyHazardDelta_[i] = (*space)[adjBase + i][0];
                res->cvaOwnHazardDelta_.Resize(nOHaz);
                for (size_t i = 0; i < nOHaz; ++i)
                    res->cvaOwnHazardDelta_[i] = (*space)[adjBase + oHazBase + i][0];
                res->cvaCounterpartyRecoveryDelta_ = (*space)[adjBase + cRecSlot][0];
            } else {
                res->dva_ = val;
                res->dvaOwnHazardDelta_.Resize(nOHaz);
                for (size_t i = 0; i < nOHaz; ++i)
                    res->dvaOwnHazardDelta_[i] = (*space)[adjBase + oHazBase + i][0];
                res->dvaCounterpartyHazardDelta_.Resize(nCHaz);
                for (size_t i = 0; i < nCHaz; ++i)
                    res->dvaCounterpartyHazardDelta_[i] = (*space)[adjBase + i][0];
                res->dvaOwnRecoveryDelta_ = (*space)[adjBase + oRecSlot][0];
            }
        }

        template <class PackT_>
        void EvalCompiledCreditKernelTyped(const AAD::Jit::Kernel_& kernel,
                                           const Vector_<>& inputs,
                                           size_t nCHaz,
                                           size_t cRecSlot,
                                           size_t oHazBase,
                                           size_t nOHaz,
                                           size_t oRecSlot,
                                           bool hasCva,
                                           bool hasDva,
                                           CreditRiskResult_* res) {
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < inputs.size(); ++i)
                space[i].fill(inputs[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            size_t outIdx = 0;
            if (hasCva)
                RunCreditKernelOutput(kernel, &space, outIdx++, nCHaz, cRecSlot, oHazBase, nOHaz, oRecSlot, true, res);
            if (hasDva)
                RunCreditKernelOutput(kernel, &space, outIdx++, nCHaz, cRecSlot, oHazBase, nOHaz, oRecSlot, false, res);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

        struct CreditJitLayout_ {
            Vector_<> inputs_;
            size_t nCHaz_ = 0;
            size_t cRecSlot_ = 0;
            size_t oHazBase_ = 0;
            size_t nOHaz_ = 0;
            size_t oRecSlot_ = 0;
        };

        void MarkCreditPartyInputs(const std::optional<CreditPartyInput_>& party,
                                   AAD::Jit::RecordScope_* scope,
                                   Vector_<>* inputs,
                                   Vector_<Rec_>* hazardsOut,
                                   Rec_* recOut,
                                   size_t* recSlotOut) {
            if (!party.has_value())
                return;
            for (const double h : party->survivalCurve_.Hazards()) {
                inputs->push_back(h);
                hazardsOut->push_back(scope->MarkInput(h));
            }
            *recSlotOut = inputs->size();
            inputs->push_back(party->recoveryRate_);
            *recOut = scope->MarkInput(party->recoveryRate_);
        }

        AAD::Jit::Kernel_ CompileCreditRiskKernel(const PortfolioXvaResult_& baseResult,
                                                  const XvaEvaluationConfig_& config,
                                                  CreditJitLayout_* layout) {
            const double sign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            Vector_<Rec_> cHazards, oHazards;
            Rec_ cRec(0.0), oRec(0.0);
            MarkCreditPartyInputs(config.counterpartyCredit_, &scope, &layout->inputs_, &cHazards, &cRec, &layout->cRecSlot_);
            layout->nCHaz_ = cHazards.size();
            layout->oHazBase_ = layout->inputs_.size();
            MarkCreditPartyInputs(config.ownCredit_, &scope, &layout->inputs_, &oHazards, &oRec, &layout->oRecSlot_);
            layout->nOHaz_ = oHazards.size();

            std::optional<Tape::SurvivalCurve_<Rec_>> cCurve, oCurve;
            if (config.counterpartyCredit_)
                cCurve.emplace(config.counterpartyCredit_->survivalCurve_.ValuationDate(),
                               config.counterpartyCredit_->survivalCurve_.PillarDates(), cHazards);
            if (config.ownCredit_)
                oCurve.emplace(config.ownCredit_->survivalCurve_.ValuationDate(), config.ownCredit_->survivalCurve_.PillarDates(), oHazards);

            if (cCurve)
                scope.MarkOutput(EvaluateCreditTotal(*cCurve, oCurve ? &(*oCurve) : nullptr, cRec, baseResult.portfolioDiscountedEe_, config, sign));
            if (oCurve)
                scope.MarkOutput(EvaluateCreditTotal(*oCurve, cCurve ? &(*cCurve) : nullptr, oRec, baseResult.portfolioDiscountedEne_, config, sign));
            return scope.CompileWide();
        }

        void DispatchCreditJitKernel(const AAD::Jit::Kernel_& compiled,
                                     const CreditJitLayout_& layout,
                                     bool hasCva,
                                     bool hasDva,
                                     CreditRiskResult_* res) {
            if (compiled.lanes_ == 8)
                EvalCompiledCreditKernelTyped<AAD::Jit::Pack512_>(compiled, layout.inputs_, layout.nCHaz_, layout.cRecSlot_, layout.oHazBase_,
                                                                  layout.nOHaz_, layout.oRecSlot_, hasCva, hasDva, res);
            else
                EvalCompiledCreditKernelTyped<AAD::Jit::Pack_>(compiled, layout.inputs_, layout.nCHaz_, layout.cRecSlot_, layout.oHazBase_,
                                                               layout.nOHaz_, layout.oRecSlot_, hasCva, hasDva, res);
        }

        bool TryComputeCreditRiskJit(const PortfolioXvaResult_& baseResult, const XvaEvaluationConfig_& config, CreditRiskResult_* res) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                res->aadDiagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            const bool hasCva = config.counterpartyCredit_.has_value();
            const bool hasDva = config.ownCredit_.has_value();
            if (!hasCva && !hasDva)
                return true;
            const auto t0 = std::chrono::steady_clock::now();
            try {
                CreditJitLayout_ layout;
                const AAD::Jit::Kernel_ compiled = CompileCreditRiskKernel(baseResult, config, &layout);
                const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                DispatchCreditJitKernel(compiled, layout, hasCva, hasDva, res);
                res->aadDiagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_()};
                return true;
            } catch (const AAD::Jit::Unsupported_& e) {
                res->aadDiagnostics_.fallbackReason_ = e.reason_;
                return false;
            } catch (...) {
                res->aadDiagnostics_.fallbackReason_ = "JIT compilation exception";
                return false;
            }
        }

        void PutCreditPartyOnTape(const std::optional<CreditPartyInput_>& party, Vector_<Number_>* hazardsOut, Number_* recOut) {
            if (!party.has_value())
                return;
            hazardsOut->Resize(party->survivalCurve_.Hazards().size());
            for (size_t i = 0; i < hazardsOut->size(); ++i) {
                (*hazardsOut)[i] = Number_(party->survivalCurve_.Hazards()[i]);
                PutOnTape((*hazardsOut)[i]);
            }
            *recOut = Number_(party->recoveryRate_);
            PutOnTape(*recOut);
        }

        void CopyTapeAdjoints(const Vector_<Number_>& vars, Vector_<>* out) {
            out->Resize(vars.size());
            for (size_t i = 0; i < vars.size(); ++i)
                (*out)[i] = Adjoint(vars[i]);
        }

        std::optional<Tape::SurvivalCurve_<Number_>> MakeOptionalTapeCurve(const std::optional<CreditPartyInput_>& party,
                                                                           const Vector_<Number_>& hazards) {
            if (!party.has_value())
                return std::nullopt;
            return Tape::SurvivalCurve_<Number_>(party->survivalCurve_.ValuationDate(), party->survivalCurve_.PillarDates(), hazards);
        }

        void RunCreditTapeSweepForParty(const PortfolioXvaResult_& baseResult,
                                        const XvaEvaluationConfig_& config,
                                        bool isCva,
                                        CreditRiskResult_* res) {
            const double sign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            Clear(*Tape());
            Vector_<Number_> cHazards, oHazards;
            Number_ cRec(0.0), oRec(0.0);
            PutCreditPartyOnTape(config.counterpartyCredit_, &cHazards, &cRec);
            PutCreditPartyOnTape(config.ownCredit_, &oHazards, &oRec);
            NewRecording(*Tape());

            const auto cCurve = MakeOptionalTapeCurve(config.counterpartyCredit_, cHazards);
            const auto oCurve = MakeOptionalTapeCurve(config.ownCredit_, oHazards);
            const Number_ total = isCva
                                      ? EvaluateCreditTotal(*cCurve, oCurve ? &(*oCurve) : nullptr, cRec, baseResult.portfolioDiscountedEe_, config, sign)
                                      : EvaluateCreditTotal(*oCurve, cCurve ? &(*cCurve) : nullptr, oRec, baseResult.portfolioDiscountedEne_, config, sign);
            if (!total.IsPassive()) {
                Adjoint(total) = 1.0;
                PropagateToStart(*Tape());
            }
            if (isCva) {
                res->cva_ = Value(total);
                res->cvaCounterpartyRecoveryDelta_ = Adjoint(cRec);
                CopyTapeAdjoints(cHazards, &res->cvaCounterpartyHazardDelta_);
                CopyTapeAdjoints(oHazards, &res->cvaOwnHazardDelta_);
            } else {
                res->dva_ = Value(total);
                res->dvaOwnRecoveryDelta_ = Adjoint(oRec);
                CopyTapeAdjoints(oHazards, &res->dvaOwnHazardDelta_);
                CopyTapeAdjoints(cHazards, &res->dvaCounterpartyHazardDelta_);
            }
        }

        void PopulateCdsQuoteRisk(const CdsQuoteRiskContext_& ctx,
                                  const Vector_<>& hazardDelta,
                                  Vector_<>* spreadDelta,
                                  Vector_<>* cs01) {
            REQUIRE(bool(ctx.discount_), "InvalidCdsQuoteRisk: null discount curve");
            const auto jac = BootstrapCdsHazardJacobian(ctx.schedule_, ctx.quotes_, *ctx.discount_);
            *spreadDelta = MultiplyTransposeJacobian(jac.dHazardDSpread_, hazardDelta);
            cs01->Resize(spreadDelta->size());
            for (size_t i = 0; i < spreadDelta->size(); ++i)
                (*cs01)[i] = (*spreadDelta)[i] * 1e-4;
        }

        template <class EvalBumpFn_>
        void CheckFiniteDiffAgainstAad(const XvaMarketRiskSettings_& riskSettings,
                                       const EvalBumpFn_& evalBump,
                                       XvaMarketRiskResult_* res) {
            if (!riskSettings.verifyWithFiniteDiff_)
                return;
            const size_t nCheck = std::min(riskSettings.maxFdChecks_, res->cvaSensitivities_.size());
            const double h = riskSettings.fdBump_;
            for (size_t i = 0; i < nCheck; ++i) {
                const double fd = (evalBump(i, h) - evalBump(i, -h)) / (2.0 * h);
                const double absErr = std::abs(res->cvaSensitivities_[i] - fd);
                res->maxFdCvaAbsError_ = std::max(res->maxFdCvaAbsError_, absErr);
                res->maxFdCvaRelError_ = std::max(res->maxFdCvaRelError_, absErr / std::max(1.0, std::abs(fd)));
            }
        }

        template <class ModelDataT_, class EvalBumpFn_>
        XvaMarketRiskResult_ EvaluateGsrMarketRiskImpl(const ModelDataT_& model,
                                                       const Vector_<XvaTrade_>& trades,
                                                       const XvaEvaluationConfig_& config,
                                                       const XvaMarketRiskSettings_& riskSettings,
                                                       const EvalBumpFn_& evalBump) {
            config.Validate();
            REQUIRE(!trades.empty(), "InvalidXvaMarketRisk: trades must be non-empty");
            REQUIRE(riskSettings.smoothEpsilon_ >= 0.0 && riskSettings.fdBump_ > 0.0, "InvalidXvaMarketRiskSettings");
            XvaMarketRiskResult_ res;
            if (config.counterpartyCredit_.has_value()) {
                const auto cvaSweep = RunMarketAadSweep(model, trades, config, riskSettings, true);
                res.cva_ = cvaSweep.value_;
                res.parameterLabels_ = cvaSweep.labels_;
                res.cvaSensitivities_ = cvaSweep.sensitivities_;
                res.aadDiagnostics_ = cvaSweep.diagnostics_;
                CheckFiniteDiffAgainstAad(riskSettings, evalBump, &res);
            }
            if (config.ownCredit_.has_value()) {
                const auto dvaSweep = RunMarketAadSweep(model, trades, config, riskSettings, false);
                res.dva_ = dvaSweep.value_;
                if (res.parameterLabels_.empty()) {
                    res.parameterLabels_ = dvaSweep.labels_;
                    res.aadDiagnostics_ = dvaSweep.diagnostics_;
                }
                res.dvaSensitivities_ = dvaSweep.sensitivities_;
            }
            return res;
        }
        void RunCreditTapeFallback(const PortfolioXvaResult_& baseResult, const XvaEvaluationConfig_& config, CreditRiskResult_* res) {
            res->aadDiagnostics_.aadEngine_ = AAD::CurrentEngine();
            if (config.counterpartyCredit_.has_value())
                RunCreditTapeSweepForParty(baseResult, config, true, res);
            if (config.ownCredit_.has_value())
                RunCreditTapeSweepForParty(baseResult, config, false, res);
        }

        void ApplyOptionalCdsRisk(const std::optional<CdsQuoteRiskContext_>& cds,
                                  bool hasParty,
                                  const Vector_<>& hazDelta,
                                  Vector_<>* spreadDelta,
                                  Vector_<>* cs01) {
            if (cds.has_value() && hasParty)
                PopulateCdsQuoteRisk(*cds, hazDelta, spreadDelta, cs01);
        }
    } // namespace

    CreditRiskResult_ ComputeCreditCurveRisk(const PortfolioXvaResult_& baseResult,
                                             const XvaEvaluationConfig_& config,
                                             const std::optional<CdsQuoteRiskContext_>& counterpartyCds,
                                             const std::optional<CdsQuoteRiskContext_>& ownCds) {
        config.Validate();
        REQUIRE(baseResult.observationDates_ == config.clockGrid_.observationDates_,
                "InvalidCreditCurveRisk: baseResult observationDates differ from config");
        CreditRiskResult_ res;
        if (config.clockGrid_.defaultGrid_.size() < 2)
            return res;

        if (!TryComputeCreditRiskJit(baseResult, config, &res))
            RunCreditTapeFallback(baseResult, config, &res);
        ApplyOptionalCdsRisk(counterpartyCds, config.counterpartyCredit_.has_value(), res.cvaCounterpartyHazardDelta_,
                             &res.cvaCounterpartyCdsSpreadDelta_, &res.cvaCounterpartyCs01_);
        ApplyOptionalCdsRisk(ownCds, config.ownCredit_.has_value(), res.dvaOwnHazardDelta_, &res.dvaOwnCdsSpreadDelta_, &res.dvaOwnCs01_);
        return res;
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const GSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        return EvaluateGsrMarketRiskImpl(
            model, trades, config, riskSettings,
            [&](size_t idx, double d) { return EvalBumpCva1F(model, trades, config, riskSettings, idx, d); });
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const MultiFactorGSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        return EvaluateGsrMarketRiskImpl(
            model, trades, config, riskSettings,
            [&](size_t idx, double d) { return EvalBumpCvaMF(model, trades, config, riskSettings, idx, d); });
    }
} // namespace Dal::Xva
