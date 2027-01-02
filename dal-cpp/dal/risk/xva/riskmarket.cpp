#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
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
#include <dal/risk/xva/riskmarket_internal.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva::Detail {
    namespace {
        using Dal::AAD::Adjoint;
        using Dal::AAD::Clear;
        using Dal::AAD::Mark;
        using Dal::AAD::NewRecording;
        using Dal::AAD::Number_;
        using Dal::AAD::PropagateMarkToStart;
        using Dal::AAD::PropagateToMark;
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
            bool isUnit_ = false;
        };

        template <class T_> T_ EvalActiveBond(const ActiveBond_<T_>& bond, const Vector_<T_>& state) {
            if (bond.isUnit_)
                return T_(1.0);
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
            out.isUnit_ = false;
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

        template <class T_> struct ActiveGsrMemo_ {
            const AAD::GSR_<T_>& kernel_;
            std::map<double, Vector_<T_>> meanCache_;
            std::map<double, Matrix_<T_>> varCache_;
            std::map<double, T_> logDfCache_;

            explicit ActiveGsrMemo_(const AAD::GSR_<T_>& kernel) : kernel_(kernel) {}

            const Vector_<T_>& Mean(double t) {
                auto it = meanCache_.find(t);
                if (it == meanCache_.end())
                    it = meanCache_.emplace(t, ActiveDiscountedMean(kernel_, t)).first;
                return it->second;
            }

            const Matrix_<T_>& Var(double t) {
                auto it = varCache_.find(t);
                if (it == varCache_.end())
                    it = varCache_.emplace(t, kernel_.GaussianVariance(t)).first;
                return it->second;
            }

            const T_& LogDf(double t) {
                auto it = logDfCache_.find(t);
                if (it == logDfCache_.end())
                    it = logDfCache_.emplace(t, kernel_.InitialLogDiscount(t)).first;
                return it->second;
            }
        };

        template <class T_> struct ObsBondCache_ {
            const AAD::GSR_<T_>& kernel_;
            ActiveGsrMemo_<T_>& memo_;
            Date_ evalDate_;
            Date_ obsDate_;
            double tObs_ = 0.0;
            const Vector_<T_>& mean_;
            const Matrix_<T_>& var_;
            const T_& logDfObs_;
            std::map<Date_, ActiveBond_<T_>> byMat_;

            ObsBondCache_(const AAD::GSR_<T_>& kernel, ActiveGsrMemo_<T_>& memo, const Date_& evalDate, const Date_& obsDate)
                : kernel_(kernel), memo_(memo), evalDate_(evalDate), obsDate_(obsDate), tObs_((obsDate - evalDate) / DAYS_PER_YEAR),
                  mean_(memo.Mean(tObs_)), var_(memo.Var(tObs_)), logDfObs_(memo.LogDf(tObs_)) {}

            const ActiveBond_<T_>& Get(const Date_& mat) {
                const auto it = byMat_.find(mat);
                if (it != byMat_.end())
                    return it->second;
                const double tMat = (mat - evalDate_) / DAYS_PER_YEAR;
                if (tMat == tObs_) {
                    auto [pos, _] = byMat_.emplace(mat, ActiveBond_<T_>{Vector_<T_>(kernel_.NumFactors(), T_(0.0)), T_(0.0), true});
                    return pos->second;
                }
                auto loading = kernel_.GaussianBondLoading(tObs_, tMat);
                const T_ intercept = memo_.LogDf(tMat) - logDfObs_ + DotActive(loading, mean_) - T_(0.5) * QuadraticActive(loading, var_);
                auto [pos, _] = byMat_.emplace(mat, ActiveBond_<T_>{std::move(loading), intercept, false});
                return pos->second;
            }
        };

        template <class T_>
        ActiveBond_<T_> PrepareActiveBond(const AAD::GSR_<T_>& kernel,
                                          ActiveGsrMemo_<T_>& memo,
                                          const Date_& evalDate,
                                          const Date_& obsDate,
                                          const Date_& mat) {
            const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
            const double tMat = (mat - evalDate) / DAYS_PER_YEAR;
            if (tMat == tObs)
                return {Vector_<T_>(kernel.NumFactors(), T_(0.0)), T_(0.0), true};
            auto loading = kernel.GaussianBondLoading(tObs, tMat);
            const T_ intercept =
                memo.LogDf(tMat) - memo.LogDf(tObs) + DotActive(loading, memo.Mean(tObs)) - T_(0.5) * QuadraticActive(loading, memo.Var(tObs));
            return {std::move(loading), intercept, false};
        }

        bool IsSingleCurveTenor(const String_& tenor) { return tenor.empty() || String::Equivalent(tenor, "OIS"); }

        template <class T_> T_ ActiveProjectionScale(const AAD::GSR_<T_>& kernel, const Date_& evalDate, const Date_& s, const Date_& e, const String_& tenor) {
            if (IsSingleCurveTenor(tenor))
                return T_(1.0);
            const double ts = (s - evalDate) / DAYS_PER_YEAR;
            const double te = (e - evalDate) / DAYS_PER_YEAR;
            const T_ logProj = kernel.InitialLogProjection(ts, tenor) - kernel.InitialLogProjection(te, tenor);
            const T_ logDisc = kernel.InitialLogDiscount(ts) - kernel.InitialLogDiscount(te);
            return Dal::exp(logProj - logDisc);
        }

        template <class T_> struct FoldedBondTerm_ {
            size_t nsIdx_ = 0;
            size_t bondIdx_ = 0;
            T_ coeff_ = T_(0.0);
        };

        template <class T_> struct ActiveSimFixRatio_ {
            size_t fixSimIdx_ = 0;
            ActiveBond_<T_> ratioBond_;
        };

        template <class T_> struct ActiveSimFloatFixed_ {
            size_t nsIdx_ = 0;
            size_t fixRatioIdx_ = 0;
            size_t payBondIdx_ = 0;
            T_ ratioCoeff_ = T_(0.0);
        };

        template <class T_> struct ActiveSimFraFixed_ {
            size_t nsIdx_ = 0;
            size_t fixSimIdx_ = 0;
            size_t payBondIdx_ = 0;
            bool inAdvanceDiscounted_ = true;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            T_ scale_ = T_(1.0);
            ActiveBond_<T_> fixStart_;
            ActiveBond_<T_> fixEnd_;
        };

        template <class T_> struct ActiveOisSimFix_ {
            size_t simIdx_ = 0;
            double rateAccrual_ = 0.0;
            double compAccrual_ = 0.0;
            ActiveBond_<T_> overnightBond_;
        };

        template <class T_> struct ActiveOis_ {
            size_t nsIdx_ = 0;
            double notional_ = 0.0;
            double spreadTerm_ = 0.0;
            T_ histFactor_ = T_(1.0);
            bool useBankAccount_ = false;
            size_t bankStartSimIdx_ = 0;
            size_t bankEndSimIdx_ = 0;
            Vector_<ActiveOisSimFix_<T_>> simFixings_;
            size_t tailBondIdx_ = 0;
            size_t payBondIdx_ = 0;
        };

        template <class T_> struct ActiveObsPlan_ {
            size_t obsSimIdx_ = 0;
            Vector_<ActiveBond_<T_>> obsBonds_;
            Vector_<ActiveSimFixRatio_<T_>> simFixRatios_;
            Vector_<FoldedBondTerm_<T_>> foldedTerms_;
            Vector_<ActiveSimFloatFixed_<T_>> simFloatFixed_;
            Vector_<ActiveSimFraFixed_<T_>> simFraFixed_;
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

        template <class T_>
        Vector_<ActiveStep_<T_>>
        BuildActiveStepsRange(const AAD::GSR_<T_>& kernel, ActiveGsrMemo_<T_>& memo, const Vector_<>& simTimes, size_t simBegin, size_t simEnd) {
            const size_t nSim = simTimes.size();
            const size_t nFactors = kernel.NumFactors();
            const auto& corr = kernel.FactorCorrelations();
            Vector_<ActiveStep_<T_>> steps(nSim);
            const size_t firstK = std::max<size_t>(1, simBegin + 1);
            const size_t lastK = std::min(simEnd, nSim > 0 ? nSim - 1 : 0);
            for (size_t k = firstK; k <= lastK; ++k) {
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
                const auto& meanFrom = memo.Mean(from);
                const auto& varFrom = memo.Var(from);
                step.drift_ = memo.LogDf(from) - memo.LogDf(to) - DotActive(step.loading_, meanFrom) +
                              T_(0.5) * QuadraticActive(step.loading_, varFrom) + T_(2.0) * bridgeVar;
                steps[k] = std::move(step);
            }
            return steps;
        }

        template <class T_> Vector_<ActiveStep_<T_>> BuildActiveSteps(const AAD::GSR_<T_>& kernel, ActiveGsrMemo_<T_>& memo, const Vector_<>& simTimes) {
            return BuildActiveStepsRange(kernel, memo, simTimes, 0, simTimes.size() > 0 ? simTimes.size() - 1 : 0);
        }

        template <class T_> struct ObsFoldBuilder_ {
            ObsBondCache_<T_> bondCache_;
            ActiveGsrMemo_<T_>& memo_;
            ActiveObsPlan_<T_>* plan_;
            std::map<Date_, size_t> pureBondIdx_;
            std::map<std::tuple<Date_, Date_, Date_>, size_t> ratioBondIdx_;
            std::map<std::tuple<size_t, Date_, Date_>, size_t> simFixRatioIdx_;
            std::map<std::pair<size_t, size_t>, double> nsBondConstCoeff_;
            std::map<std::pair<size_t, size_t>, T_> nsBondActiveCoeff_;
            std::map<std::tuple<size_t, size_t, size_t>, double> simFloatConstCoeff_;
            std::map<std::tuple<size_t, size_t, size_t>, T_> simFloatActiveCoeff_;

            ObsFoldBuilder_(const AAD::GSR_<T_>& kernel, ActiveGsrMemo_<T_>& memo, const Date_& evalDate, const Date_& obsDate, ActiveObsPlan_<T_>* plan)
                : bondCache_(kernel, memo, evalDate, obsDate), memo_(memo), plan_(plan) {}

            size_t InternPure(const Date_& mat) {
                const auto it = pureBondIdx_.find(mat);
                if (it != pureBondIdx_.end())
                    return it->second;
                const size_t idx = plan_->obsBonds_.size();
                plan_->obsBonds_.push_back(bondCache_.Get(mat));
                pureBondIdx_.emplace(mat, idx);
                return idx;
            }

            size_t InternRatioAndPay(const Date_& s, const Date_& e, const Date_& p) {
                if (p == e)
                    return InternPure(s);
                const auto key = std::make_tuple(s, e, p);
                const auto it = ratioBondIdx_.find(key);
                if (it != ratioBondIdx_.end())
                    return it->second;
                const size_t idx = plan_->obsBonds_.size();
                plan_->obsBonds_.push_back(CombineActiveRatioAndPay(bondCache_.Get(s), bondCache_.Get(e), bondCache_.Get(p)));
                ratioBondIdx_.emplace(key, idx);
                return idx;
            }

            size_t InternSimFixRatio(const AAD::GSR_<T_>& kernel,
                                     const Date_& evalDate,
                                     size_t fixSimIdx,
                                     const Date_& fixDate,
                                     const Date_& s,
                                     const Date_& e) {
                const auto key = std::make_tuple(fixSimIdx, s, e);
                const auto it = simFixRatioIdx_.find(key);
                if (it != simFixRatioIdx_.end())
                    return it->second;
                const auto bS = PrepareActiveBond(kernel, memo_, evalDate, fixDate, s);
                const auto bE = PrepareActiveBond(kernel, memo_, evalDate, fixDate, e);
                ActiveBond_<T_> ratio;
                ratio.loading_.Resize(bS.loading_.size());
                for (size_t i = 0; i < bS.loading_.size(); ++i)
                    ratio.loading_[i] = bS.loading_[i] - bE.loading_[i];
                ratio.intercept_ = bS.intercept_ - bE.intercept_;
                ratio.isUnit_ = false;
                const size_t idx = plan_->simFixRatios_.size();
                plan_->simFixRatios_.push_back({fixSimIdx, std::move(ratio)});
                simFixRatioIdx_.emplace(key, idx);
                return idx;
            }

            size_t AppendCustomBond(ActiveBond_<T_> bond) {
                const size_t idx = plan_->obsBonds_.size();
                plan_->obsBonds_.push_back(std::move(bond));
                return idx;
            }

            void AddConstTerm(size_t nsIdx, size_t bondIdx, double coeff) {
                if (coeff == 0.0)
                    return;
                nsBondConstCoeff_[std::make_pair(nsIdx, bondIdx)] += coeff;
            }

            void AddTerm(size_t nsIdx, size_t bondIdx, const T_& coeff) {
                const auto key = std::make_pair(nsIdx, bondIdx);
                const auto it = nsBondActiveCoeff_.find(key);
                if (it == nsBondActiveCoeff_.end())
                    nsBondActiveCoeff_.emplace(key, coeff);
                else
                    it->second += coeff;
            }

            void AddSimFloatConstTerm(size_t nsIdx, size_t fixRatioIdx, size_t payBondIdx, double coeff) {
                if (coeff == 0.0)
                    return;
                simFloatConstCoeff_[std::make_tuple(nsIdx, fixRatioIdx, payBondIdx)] += coeff;
            }

            void AddSimFloatTerm(size_t nsIdx, size_t fixRatioIdx, size_t payBondIdx, const T_& coeff) {
                const auto key = std::make_tuple(nsIdx, fixRatioIdx, payBondIdx);
                const auto it = simFloatActiveCoeff_.find(key);
                if (it == simFloatActiveCoeff_.end())
                    simFloatActiveCoeff_.emplace(key, coeff);
                else
                    it->second += coeff;
            }

            template <class KeyT_>
            static void MergeConstMapIntoActive(const std::map<KeyT_, double>& constMap, std::map<KeyT_, T_>* activeMap) {
                for (const auto& [key, c] : constMap) {
                    if (c == 0.0)
                        continue;
                    auto it = activeMap->find(key);
                    if (it == activeMap->end())
                        activeMap->emplace(key, T_(c));
                    else
                        it->second += T_(c);
                }
            }

            void Finalize() {
                MergeConstMapIntoActive(nsBondConstCoeff_, &nsBondActiveCoeff_);
                plan_->foldedTerms_.reserve(nsBondActiveCoeff_.size());
                for (auto& [key, coeff] : nsBondActiveCoeff_)
                    plan_->foldedTerms_.push_back({key.first, key.second, std::move(coeff)});
                MergeConstMapIntoActive(simFloatConstCoeff_, &simFloatActiveCoeff_);
                plan_->simFloatFixed_.reserve(simFloatActiveCoeff_.size());
                for (auto& [key, coeff] : simFloatActiveCoeff_)
                    plan_->simFloatFixed_.push_back({std::get<0>(key), std::get<1>(key), std::get<2>(key), std::move(coeff)});
            }
        };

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
        T_ ComputeActiveDelayGamma(const AAD::GSR_<T_>& kernel,
                                   const Date_& evalDate,
                                   const Date_& obsDate,
                                   const Date_& fixDate,
                                   const Date_& startDate,
                                   const Date_& endDate,
                                   const Date_& payDate) {
            const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
            const double tFix = (fixDate - evalDate) / DAYS_PER_YEAR;
            const double tStart = (startDate - evalDate) / DAYS_PER_YEAR;
            const double tEnd = (endDate - evalDate) / DAYS_PER_YEAR;
            const double tPay = (payDate - evalDate) / DAYS_PER_YEAR;
            return BilinearActive(kernel.GaussianBondLoading(tStart, tEnd), ActiveStateVariance(kernel, tObs, tFix),
                                  DiffActive(kernel.GaussianBondLoading(tFix, tEnd), kernel.GaussianBondLoading(tFix, tPay)));
        }

        template <class T_>
        void AddFoldedFloatFixed(const AAD::GSR_<T_>& kernel,
                                 const GsrPathEngine_& refEngine,
                                 const Date_& evalDate,
                                 size_t nsIdx,
                                 size_t payIdx,
                                 bool singleCurve,
                                 const FloatCouponSpec_& flt,
                                 ObsFoldBuilder_<T_>* fb) {
            const double payBase = flt.notional_ * flt.payAccrual_;
            if (flt.historicalFixing_.has_value()) {
                fb->AddConstTerm(nsIdx, payIdx, payBase * (*flt.historicalFixing_ + flt.spread_));
                return;
            }
            if (flt.fixingDate_ == evalDate) {
                const T_ scale = ActiveProjectionScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
                const T_ pS = Dal::exp(fb->memo_.LogDf((flt.accrualStart_ - evalDate) / DAYS_PER_YEAR));
                const T_ pE = Dal::exp(fb->memo_.LogDf((flt.accrualEnd_ - evalDate) / DAYS_PER_YEAR));
                const T_ rate = (scale * pS / pE - T_(1.0)) / flt.rateAccrual_;
                fb->AddTerm(nsIdx, payIdx, T_(payBase) * (rate + T_(flt.spread_)));
                return;
            }
            const double ratioScalar = payBase / flt.rateAccrual_;
            const size_t fixSimIdx = refEngine.DateIndex(flt.fixingDate_);
            const size_t ratioIdx = fb->InternSimFixRatio(kernel, evalDate, fixSimIdx, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_);
            if (singleCurve)
                fb->AddSimFloatConstTerm(nsIdx, ratioIdx, payIdx, ratioScalar);
            else
                fb->AddSimFloatTerm(nsIdx, ratioIdx, payIdx,
                                    T_(ratioScalar) * ActiveProjectionScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_,
                                                                            flt.projectionTenor_));
            fb->AddConstTerm(nsIdx, payIdx, payBase * (flt.spread_ - 1.0 / flt.rateAccrual_));
        }

        template <class T_>
        void AddFoldedFloat(const AAD::GSR_<T_>& kernel,
                            const GsrPathEngine_& refEngine,
                            const Date_& evalDate,
                            const Date_& obsDate,
                            size_t nsIdx,
                            const FloatCouponSpec_& flt,
                            ObsFoldBuilder_<T_>* fb) {
            const bool singleCurve = IsSingleCurveTenor(flt.projectionTenor_);
            const size_t payIdx = fb->InternPure(flt.paymentDate_);
            if (flt.fixingDate_ <= obsDate) {
                AddFoldedFloatFixed(kernel, refEngine, evalDate, nsIdx, payIdx, singleCurve, flt, fb);
                return;
            }
            const double payBase = flt.notional_ * flt.payAccrual_;
            const double ratioScalar = payBase / flt.rateAccrual_;
            const size_t fwdIdx = fb->InternRatioAndPay(flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_);
            const bool hasPayDelay = (flt.paymentDate_ != flt.accrualEnd_);
            if (singleCurve && !hasPayDelay) {
                fb->AddConstTerm(nsIdx, fwdIdx, ratioScalar);
            } else {
                T_ coeff = singleCurve ? T_(ratioScalar)
                                       : (T_(ratioScalar) * ActiveProjectionScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_,
                                                                                  flt.projectionTenor_));
                if (hasPayDelay)
                    coeff *= Dal::exp(ComputeActiveDelayGamma(kernel, evalDate, obsDate, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_,
                                                              flt.paymentDate_));
                fb->AddTerm(nsIdx, fwdIdx, coeff);
            }
            fb->AddConstTerm(nsIdx, payIdx, payBase * (flt.spread_ - 1.0 / flt.rateAccrual_));
        }

        template <class T_>
        void AddFoldedFraFixed(const AAD::GSR_<T_>& kernel,
                               const GsrPathEngine_& refEngine,
                               const Date_& evalDate,
                               size_t nsIdx,
                               const T_& scale,
                               const FraSpec_& fra,
                               ObsFoldBuilder_<T_>* fb) {
            const size_t payIdx = fb->InternPure(fra.paymentDate_);
            if (fra.historicalFixing_.has_value()) {
                const double rate = *fra.historicalFixing_;
                double amount = fra.accrual_ * (rate - fra.fixedRate_);
                if (fra.inAdvanceDiscounted_)
                    amount /= (1.0 + fra.accrual_ * rate);
                fb->AddConstTerm(nsIdx, payIdx, fra.notional_ * amount);
                return;
            }
            if (fra.fixingDate_ == evalDate) {
                const T_ rate = (scale * Dal::exp(fb->memo_.LogDf((fra.accrualStart_ - evalDate) / DAYS_PER_YEAR)) /
                                     Dal::exp(fb->memo_.LogDf((fra.accrualEnd_ - evalDate) / DAYS_PER_YEAR)) -
                                 T_(1.0)) /
                                fra.accrual_;
                T_ amount = T_(fra.accrual_) * (rate - T_(fra.fixedRate_));
                if (fra.inAdvanceDiscounted_)
                    amount = amount / (T_(1.0) + T_(fra.accrual_) * rate);
                fb->AddTerm(nsIdx, payIdx, T_(fra.notional_) * amount);
                return;
            }
            fb->plan_->simFraFixed_.push_back({nsIdx, refEngine.DateIndex(fra.fixingDate_), payIdx, fra.inAdvanceDiscounted_, fra.notional_,
                                               fra.fixedRate_, fra.accrual_, scale,
                                               PrepareActiveBond(kernel, fb->memo_, evalDate, fra.fixingDate_, fra.accrualStart_),
                                               PrepareActiveBond(kernel, fb->memo_, evalDate, fra.fixingDate_, fra.accrualEnd_)});
        }

        template <class T_>
        void AddFoldedFra(const AAD::GSR_<T_>& kernel,
                          const GsrPathEngine_& refEngine,
                          const Date_& evalDate,
                          const Date_& obsDate,
                          size_t nsIdx,
                          const FraSpec_& fra,
                          ObsFoldBuilder_<T_>* fb) {
            const bool singleCurve = IsSingleCurveTenor(fra.projectionTenor_);
            const T_ scale = ActiveProjectionScale(kernel, evalDate, fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
            if (fra.fixingDate_ <= obsDate) {
                AddFoldedFraFixed(kernel, refEngine, evalDate, nsIdx, scale, fra, fb);
                return;
            }
            const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
            const bool hasPayDelay = (effPay != fra.accrualEnd_);
            if (singleCurve && !hasPayDelay) {
                fb->AddConstTerm(nsIdx, fb->InternRatioAndPay(fra.accrualStart_, fra.accrualEnd_, effPay), fra.notional_);
            } else {
                T_ coeff = T_(fra.notional_) * scale;
                if (hasPayDelay)
                    coeff *= Dal::exp(ComputeActiveDelayGamma(kernel, evalDate, obsDate, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, effPay));
                fb->AddTerm(nsIdx, fb->InternRatioAndPay(fra.accrualStart_, fra.accrualEnd_, effPay), coeff);
            }
            fb->AddConstTerm(nsIdx, fb->InternPure(effPay), -fra.notional_ * (1.0 + fra.accrual_ * fra.fixedRate_));
        }

        template <class T_>
        void PopulateTelescopedOisEntry(const AAD::GSR_<T_>& kernel,
                                        const GsrPathEngine_& refEngine,
                                        const Date_& evalDate,
                                        const Date_& obsDate,
                                        const OisCouponSpec_& ois,
                                        const ActiveBond_<T_>& payBond,
                                        ObsFoldBuilder_<T_>* fb,
                                        ActiveOis_<T_>* entry) {
            entry->useBankAccount_ = true;
            const Date_ rEnd = std::min(obsDate, ois.accrualEnd_);
            if (rEnd > ois.accrualStart_) {
                entry->bankStartSimIdx_ = refEngine.DateIndex(ois.accrualStart_);
                entry->bankEndSimIdx_ = refEngine.DateIndex(rEnd);
            }
            if (obsDate >= ois.accrualEnd_) {
                entry->tailBondIdx_ = entry->payBondIdx_;
                return;
            }
            const Date_ tStart = std::max(obsDate, ois.accrualStart_);
            auto tb = CombineActiveRatioAndPay(fb->bondCache_.Get(tStart), fb->bondCache_.Get(ois.accrualEnd_), payBond);
            tb.intercept_ += ComputeActiveContiguousOisConvexity(kernel, refEngine.SimTimes(), (obsDate - evalDate) / DAYS_PER_YEAR,
                                                                 (tStart - evalDate) / DAYS_PER_YEAR, (ois.accrualEnd_ - evalDate) / DAYS_PER_YEAR,
                                                                 (ois.paymentDate_ - evalDate) / DAYS_PER_YEAR);
            entry->tailBondIdx_ = fb->AppendCustomBond(std::move(tb));
        }

        template <class T_>
        void ClassifyActiveOisObs(const AAD::GSR_<T_>& kernel,
                                  const GsrPathEngine_& refEngine,
                                  const Date_& evalDate,
                                  const Date_& obsDate,
                                  const OisObservationInput_& obs,
                                  ObsFoldBuilder_<T_>* fb,
                                  ActiveOis_<T_>* entry,
                                  Vector_<UnobsOisRow_>* unobs) {
            if (obs.rateStart_ > obsDate) {
                unobs->push_back({obs.rateStart_, obs.rateEnd_, (obs.rateStart_ - evalDate) / DAYS_PER_YEAR,
                                  (obs.rateEnd_ - evalDate) / DAYS_PER_YEAR, obs.compoundingAccrual_ / obs.rateAccrual_});
            } else if (obs.historicalFixing_.has_value()) {
                entry->histFactor_ *= T_(1.0 + obs.compoundingAccrual_ * (*obs.historicalFixing_));
            } else if (obs.rateStart_ == evalDate) {
                const T_ pS = Dal::exp(fb->memo_.LogDf((obs.rateStart_ - evalDate) / DAYS_PER_YEAR));
                const T_ pE = Dal::exp(fb->memo_.LogDf((obs.rateEnd_ - evalDate) / DAYS_PER_YEAR));
                entry->histFactor_ *= T_(1.0) + obs.compoundingAccrual_ * (pS / pE - T_(1.0)) / obs.rateAccrual_;
            } else {
                entry->simFixings_.push_back({refEngine.DateIndex(obs.rateStart_), obs.rateAccrual_, obs.compoundingAccrual_,
                                              PrepareActiveBond(kernel, fb->memo_, evalDate, obs.rateStart_, obs.rateEnd_)});
            }
        }

        template <class T_>
        size_t BuildActiveDiscreteOisTail(const AAD::GSR_<T_>& kernel,
                                          const Date_& evalDate,
                                          const Date_& obsDate,
                                          const Date_& payDate,
                                          const ActiveBond_<T_>& payBond,
                                          size_t payBondIdx,
                                          ObsFoldBuilder_<T_>* fb,
                                          Vector_<UnobsOisRow_>* unobs) {
            if (unobs->empty())
                return payBondIdx;
            std::sort(unobs->begin(), unobs->end(),
                      [](const auto& a, const auto& b) { return a.ts_ != b.ts_ ? a.ts_ < b.ts_ : a.te_ < b.te_; });
            ActiveBond_<T_> tb = payBond;
            tb.isUnit_ = false;
            tb.intercept_ += ComputeUnobsOisGamma(kernel, (obsDate - evalDate) / DAYS_PER_YEAR, (payDate - evalDate) / DAYS_PER_YEAR, *unobs);
            for (const auto& row : *unobs) {
                const auto& bS = fb->bondCache_.Get(row.s_);
                const auto& bE = fb->bondCache_.Get(row.e_);
                tb.intercept_ += T_(row.w_) * (bS.intercept_ - bE.intercept_);
                for (size_t f = 0; f < kernel.NumFactors(); ++f)
                    tb.loading_[f] += T_(row.w_) * (bS.loading_[f] - bE.loading_[f]);
            }
            return fb->AppendCustomBond(std::move(tb));
        }

        template <class T_>
        void AddFoldedOis(const AAD::GSR_<T_>& kernel,
                          const GsrPathEngine_& refEngine,
                          const Date_& evalDate,
                          const Date_& obsDate,
                          size_t nsIdx,
                          const OisCouponSpec_& ois,
                          ObsFoldBuilder_<T_>* fb) {
            double totalAccrual = 0.0;
            for (const auto& obs : ois.observations_)
                totalAccrual += obs.compoundingAccrual_;
            ActiveOis_<T_> entry;
            entry.nsIdx_ = nsIdx;
            entry.notional_ = ois.notional_;
            entry.spreadTerm_ = ois.spread_ * totalAccrual;
            entry.payBondIdx_ = fb->InternPure(ois.paymentDate_);
            const auto& payBond = fb->bondCache_.Get(ois.paymentDate_);
            if (CanUseActiveOisTelescoping(ois, evalDate)) {
                PopulateTelescopedOisEntry(kernel, refEngine, evalDate, obsDate, ois, payBond, fb, &entry);
                fb->plan_->ois_.push_back(std::move(entry));
                return;
            }
            Vector_<UnobsOisRow_> unobs;
            for (const auto& obs : ois.observations_)
                ClassifyActiveOisObs(kernel, refEngine, evalDate, obsDate, obs, fb, &entry, &unobs);
            entry.tailBondIdx_ = BuildActiveDiscreteOisTail(kernel, evalDate, obsDate, ois.paymentDate_, payBond, entry.payBondIdx_, fb, &unobs);
            fb->plan_->ois_.push_back(std::move(entry));
        }

        template <class T_>
        void AddTradeLinearCouponsToObsPlan(const AAD::GSR_<T_>& kernel,
                                            const GsrPathEngine_& refEngine,
                                            const Date_& evalDate,
                                            const Date_& obsDate,
                                            PaymentBoundary_ boundary,
                                            size_t nsIdx,
                                            const XvaTrade_& tr,
                                            ObsFoldBuilder_<T_>* fb) {
            for (const auto& fix : tr.fixedCoupons_)
                if (IsPaymentAlive(fix.paymentDate_, obsDate, boundary))
                    fb->AddConstTerm(nsIdx, fb->InternPure(fix.paymentDate_), fix.amount_);
            for (const auto& flt : tr.floatCoupons_)
                if (IsPaymentAlive(flt.paymentDate_, obsDate, boundary))
                    AddFoldedFloat(kernel, refEngine, evalDate, obsDate, nsIdx, flt, fb);
        }

        template <class T_>
        void AddTradeToObsPlan(const AAD::GSR_<T_>& kernel,
                               const GsrPathEngine_& refEngine,
                               const Date_& evalDate,
                               const Date_& obsDate,
                               PaymentBoundary_ boundary,
                               size_t nsIdx,
                               const XvaTrade_& tr,
                               ObsFoldBuilder_<T_>* fb) {
            AddTradeLinearCouponsToObsPlan(kernel, refEngine, evalDate, obsDate, boundary, nsIdx, tr, fb);
            for (const auto& fra : tr.fras_)
                if (IsPaymentAlive(fra.paymentDate_, obsDate, boundary))
                    AddFoldedFra(kernel, refEngine, evalDate, obsDate, nsIdx, fra, fb);
            for (const auto& ois : tr.oisCoupons_)
                if (IsPaymentAlive(ois.paymentDate_, obsDate, boundary))
                    AddFoldedOis(kernel, refEngine, evalDate, obsDate, nsIdx, ois, fb);
        }

        template <class T_>
        Vector_<ActiveObsPlan_<T_>> BuildActiveObsPlansRange(const AAD::GSR_<T_>& kernel,
                                                             ActiveGsrMemo_<T_>& memo,
                                                             const GsrPathEngine_& refEngine,
                                                             const Vector_<XvaTrade_>& trades,
                                                             const Vector_<size_t>& tradeToNs,
                                                             const XvaEvaluationConfig_& config,
                                                             const Vector_<>& cvaWeights,
                                                             const Vector_<>& dvaWeights,
                                                             size_t obsBegin,
                                                             size_t obsEnd) {
            const Date_ evalDate = config.clockGrid_.valuationDate_;
            const auto& obsDates = config.clockGrid_.observationDates_;
            Vector_<ActiveObsPlan_<T_>> plans(obsEnd - obsBegin);
            for (size_t o = obsBegin; o < obsEnd; ++o) {
                if (cvaWeights[o] == 0.0 && dvaWeights[o] == 0.0)
                    continue;
                auto& plan = plans[o - obsBegin];
                plan.obsSimIdx_ = refEngine.DateIndex(obsDates[o]);
                ObsFoldBuilder_<T_> fb(kernel, memo, evalDate, obsDates[o], &plan);
                for (size_t t = 0; t < trades.size(); ++t)
                    AddTradeToObsPlan(kernel, refEngine, evalDate, obsDates[o], config.paymentBoundary_, tradeToNs[t], trades[t], &fb);
                fb.Finalize();
            }
            return plans;
        }

        AAD::Jit::LoopBody_ BuildGsrStepLoopBody(size_t nF, const Matrix_<>& corrLower) {
            const size_t nStepIn = 3 * nF + 2;
            const size_t nCarry = nF + 1;
            const size_t nNorm = nF + 1;
            AAD::Jit::LoopBody_ lb;
            lb.invariants_ = 0;
            lb.stepInputs_ = nStepIn;
            lb.carries_ = nCarry;
            lb.stepParams_ = 0;
            lb.stepNormals_ = nNorm;
            lb.body_.active_ = nStepIn + nCarry;
            lb.body_.normals_ = nNorm;
            auto& bg = lb.body_;
            const size_t carryBase = nStepIn;
            const size_t normBase = bg.active_;

            std::vector<AAD::Jit::Scalar_> corr;
            corr.reserve(nF);
            for (size_t i = 0; i < nF; ++i) {
                AAD::Jit::Scalar_ w = bg.Literal(0.0);
                bool hasTerm = false;
                for (size_t j = 0; j <= i; ++j) {
                    const double c = corrLower(static_cast<int>(i), static_cast<int>(j));
                    if (c == 0.0)
                        continue;
                    const auto term = bg.Input(normBase + j) * c;
                    w = hasTerm ? (w + term) : term;
                    hasTerm = true;
                }
                corr.push_back(w);
            }
            AAD::Jit::Scalar_ dLogN = bg.Input(3 * nF + 1) + bg.Input(3 * nF) * bg.Input(normBase + nF);
            std::vector<AAD::Jit::Scalar_> nextState;
            nextState.reserve(nF);
            for (size_t i = 0; i < nF; ++i) {
                const auto st = bg.Input(carryBase + i);
                dLogN = dLogN + bg.Input(i) * st + bg.Input(2 * nF + i) * corr[i];
                nextState.push_back(st + bg.Input(nF + i) * corr[i]);
            }
            for (size_t i = 0; i < nF; ++i)
                bg.AddOutput(nextState[i].slot_);
            bg.AddOutput((bg.Input(carryBase + nF) + dLogN).slot_);
            return lb;
        }

        template <class T_, class NormAccess_>
        void EvolveOneGsrStep(const ActiveStep_<T_>& step,
                              const Matrix_<>& corrLower,
                              size_t nF,
                              const NormAccess_& normAt,
                              size_t slotBase,
                              const Vector_<T_>& prevState,
                              const T_& prevLogN,
                              Vector_<T_>* curState,
                              T_* curLogN) {
            Vector_<T_> correlated(nF, T_(0.0));
            for (size_t i = 0; i < nF; ++i) {
                T_ w(0.0);
                for (size_t j = 0; j <= i; ++j)
                    w += T_(corrLower(static_cast<int>(i), static_cast<int>(j))) * normAt(slotBase + j);
                correlated[i] = w;
            }
            T_ dLogN = step.drift_ + step.bridgeVol_ * normAt(slotBase + nF);
            for (size_t i = 0; i < nF; ++i) {
                dLogN += step.loading_[i] * prevState[i] + step.normals_[i] * correlated[i];
                (*curState)[i] = prevState[i] + step.stateVol_[i] * correlated[i];
            }
            *curLogN = prevLogN + dLogN;
        }

        void EmitGsrLoopRun(AAD::Jit::RecordScope_* scope,
                            size_t bodyId,
                            const Vector_<ActiveStep_<Rec_>>& steps,
                            size_t nF,
                            size_t k,
                            size_t runEnd,
                            size_t loopNormOffset,
                            Vector_<Vector_<Rec_>>* pathStates,
                            Vector_<Rec_>* pathLogN) {
            const size_t runLen = runEnd - k + 1;
            std::vector<Rec_> initCarries;
            initCarries.reserve(nF + 1);
            for (size_t i = 0; i < nF; ++i)
                initCarries.push_back((*pathStates)[k - 1][i]);
            initCarries.push_back((*pathLogN)[k - 1]);
            std::vector<Rec_> stepInputs;
            stepInputs.reserve(runLen * (3 * nF + 2));
            for (size_t s = k; s <= runEnd; ++s) {
                for (size_t i = 0; i < nF; ++i)
                    stepInputs.push_back(steps[s].loading_[i]);
                for (size_t i = 0; i < nF; ++i)
                    stepInputs.push_back(steps[s].stateVol_[i]);
                for (size_t i = 0; i < nF; ++i)
                    stepInputs.push_back(steps[s].normals_[i]);
                stepInputs.push_back(steps[s].bridgeVol_);
                stepInputs.push_back(steps[s].drift_);
            }
            const auto outs =
                scope->RecordLoop(bodyId, runLen, loopNormOffset, {}, initCarries, {}, std::vector<double>(nF + 1, 0.0), stepInputs);
            for (size_t i = 0; i < nF; ++i)
                (*pathStates)[runEnd][i] = outs[i];
            (*pathLogN)[runEnd] = outs[nF];
        }

        void EvolveGsrRangeRec(AAD::Jit::RecordScope_* scope,
                               const Vector_<ActiveStep_<Rec_>>& steps,
                               const Matrix_<>& corrLower,
                               size_t nF,
                               size_t simBegin,
                               size_t simEnd,
                               const Vector_<bool>& neededMask,
                               const Vector_<Rec_>& zVars,
                               size_t normBaseOffset,
                               Vector_<Vector_<Rec_>>* pathStates,
                               Vector_<Rec_>* pathLogN) {
            if (simEnd <= simBegin)
                return;
            size_t bodyId = AAD::Jit::NO_OPERAND;
            const auto normAt = [&](size_t idx) -> const Rec_& { return zVars[idx]; };
            for (size_t k = simBegin + 1; k <= simEnd;) {
                size_t runEnd = k;
                while (runEnd < simEnd && !neededMask[runEnd])
                    ++runEnd;
                if (runEnd > k) {
                    if (bodyId == AAD::Jit::NO_OPERAND)
                        bodyId = scope->AddLoopBody(BuildGsrStepLoopBody(nF, corrLower));
                    EmitGsrLoopRun(scope, bodyId, steps, nF, k, runEnd, normBaseOffset + (k - simBegin - 1) * (nF + 1), pathStates, pathLogN);
                } else {
                    EvolveOneGsrStep(steps[k], corrLower, nF, normAt, (k - simBegin - 1) * (nF + 1), (*pathStates)[k - 1], (*pathLogN)[k - 1],
                                     &(*pathStates)[k], &(*pathLogN)[k]);
                }
                k = runEnd + 1;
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
        void AccumActivePlanSpecials(const ActiveObsPlan_<T_>& plan,
                                     const Vector_<T_>& bondVals,
                                     const Vector_<Vector_<T_>>& pathStates,
                                     const Vector_<T_>& pathLogN,
                                     Vector_<T_>* nsMtm) {
            for (const auto& fra : plan.simFraFixed_) {
                const T_ rate = (fra.scale_ * EvalActiveBond(fra.fixStart_, pathStates[fra.fixSimIdx_]) /
                                     EvalActiveBond(fra.fixEnd_, pathStates[fra.fixSimIdx_]) -
                                 T_(1.0)) /
                                fra.accrual_;
                T_ amount = fra.accrual_ * (rate - T_(fra.fixedRate_));
                if (fra.inAdvanceDiscounted_)
                    amount = amount / (T_(1.0) + fra.accrual_ * rate);
                (*nsMtm)[fra.nsIdx_] += fra.notional_ * amount * bondVals[fra.payBondIdx_];
            }
            for (const auto& ois : plan.ois_) {
                const T_ realized = EvalActiveOisRealized(ois, pathStates, pathLogN);
                (*nsMtm)[ois.nsIdx_] +=
                    ois.notional_ * (realized * bondVals[ois.tailBondIdx_] + T_(ois.spreadTerm_ - 1.0) * bondVals[ois.payBondIdx_]);
            }
        }

        template <class T_>
        void EvaluateActivePlanNettingSets(const ActiveObsPlan_<T_>& plan,
                                           const Vector_<Vector_<T_>>& pathStates,
                                           const Vector_<T_>& pathLogN,
                                           Vector_<T_>* nsMtm) {
            const auto& obsState = pathStates[plan.obsSimIdx_];
            for (auto& v : *nsMtm)
                v = T_(0.0);
            Vector_<T_> bondVals(plan.obsBonds_.size(), T_(1.0));
            for (size_t b = 0; b < plan.obsBonds_.size(); ++b)
                bondVals[b] = EvalActiveBond(plan.obsBonds_[b], obsState);
            Vector_<T_> fixRatioVals(plan.simFixRatios_.size(), T_(1.0));
            for (size_t r = 0; r < plan.simFixRatios_.size(); ++r)
                fixRatioVals[r] = EvalActiveBond(plan.simFixRatios_[r].ratioBond_, pathStates[plan.simFixRatios_[r].fixSimIdx_]);
            for (const auto& term : plan.foldedTerms_)
                (*nsMtm)[term.nsIdx_] += term.coeff_ * bondVals[term.bondIdx_];
            for (const auto& flt : plan.simFloatFixed_)
                (*nsMtm)[flt.nsIdx_] += flt.ratioCoeff_ * fixRatioVals[flt.fixRatioIdx_] * bondVals[flt.payBondIdx_];
            AccumActivePlanSpecials(plan, bondVals, pathStates, pathLogN, nsMtm);
        }

        template <class T_>
        void AccumulatePathCvaDvaRange(const Vector_<ActiveObsPlan_<T_>>& plans,
                                       const Vector_<>& cvaWeights,
                                       const Vector_<>& dvaWeights,
                                       size_t obsBegin,
                                       size_t nNs,
                                       const Vector_<Vector_<T_>>& pathStates,
                                       const Vector_<T_>& pathLogN,
                                       double smoothEps,
                                       T_* cvaOut,
                                       T_* dvaOut) {
            Vector_<T_> nsMtm(nNs, T_(0.0));
            *cvaOut = T_(0.0);
            *dvaOut = T_(0.0);
            for (size_t i = 0; i < plans.size(); ++i) {
                const size_t o = obsBegin + i;
                const double wCva = cvaWeights[o];
                const double wDva = dvaWeights[o];
                if (wCva == 0.0 && wDva == 0.0)
                    continue;
                EvaluateActivePlanNettingSets(plans[i], pathStates, pathLogN, &nsMtm);
                const T_ dfObs = Dal::exp(-pathLogN[plans[i].obsSimIdx_]);
                for (size_t g = 0; g < nNs; ++g) {
                    if (wCva != 0.0)
                        *cvaOut += T_(wCva) * dfObs * SmoothPositivePart(nsMtm[g], smoothEps);
                    if (wDva != 0.0)
                        *dvaOut += T_(wDva) * dfObs * SmoothNegativePart(nsMtm[g], smoothEps);
                }
            }
        }

        template <class T_> void MarkPlanNeededIndices(const ActiveObsPlan_<T_>& plan, Vector_<bool>* mask) {
            (*mask)[plan.obsSimIdx_] = true;
            for (const auto& r : plan.simFixRatios_)
                (*mask)[r.fixSimIdx_] = true;
            for (const auto& f : plan.simFraFixed_)
                (*mask)[f.fixSimIdx_] = true;
            for (const auto& ois : plan.ois_) {
                if (ois.useBankAccount_ && ois.bankEndSimIdx_ > ois.bankStartSimIdx_) {
                    (*mask)[ois.bankStartSimIdx_] = true;
                    (*mask)[ois.bankEndSimIdx_] = true;
                }
                for (const auto& sf : ois.simFixings_)
                    (*mask)[sf.simIdx_] = true;
            }
        }

        template <class T_>
        void MarkNeededSimIndices(const Vector_<ActiveObsPlan_<T_>>& plans,
                                  const Vector_<>& cvaWeights,
                                  const Vector_<>& dvaWeights,
                                  size_t obsBegin,
                                  Vector_<bool>* mask) {
            for (size_t i = 0; i < plans.size(); ++i)
                if (cvaWeights[obsBegin + i] != 0.0 || dvaWeights[obsBegin + i] != 0.0)
                    MarkPlanNeededIndices(plans[i], mask);
        }

        struct DualSweepResult_ {
            double cvaVal_ = 0.0;
            double dvaVal_ = 0.0;
            Vector_<> cvaSens_;
            Vector_<> dvaSens_;
            Vector_<String_> labels_;
            XvaAadDiagnostics_ diagnostics_;
        };

        struct ChunkAadAccum_ {
            double cvaSum_ = 0.0;
            double dvaSum_ = 0.0;
            Vector_<> cvaAdj_;
            Vector_<> dvaAdj_;
        };

        struct MarketAadCtx_ {
            const GsrPathEngine_& refEngine_;
            const Vector_<XvaTrade_>& trades_;
            const Vector_<size_t>& tradeToNs_;
            size_t nNs_ = 0;
            const Vector_<>& cvaW_;
            const Vector_<>& dvaW_;
            const XvaEvaluationConfig_& config_;
            const XvaMarketRiskSettings_& riskSettings_;
            double seedWeight_ = 0.0;
            bool hasCva_ = false;
            bool hasDva_ = false;
        };

        template <class PackT_>
        void FillMaskedTailPack(Random_* gen, size_t dim, size_t remPaths, Vector_<>* draw, PackT_* tailOut) {
            for (size_t d = 0; d < dim; ++d)
                tailOut[d].fill(0.0);
            for (size_t l = 0; l < remPaths; ++l) {
                gen->FillNormal(draw);
                for (size_t d = 0; d < dim; ++d)
                    tailOut[d][l] = (*draw)[d];
            }
        }

        template <class PackT_>
        void AccumulatePackAdjoints(const AAD::Jit::Kernel_& kernel,
                                    const std::vector<PackT_>& space,
                                    size_t nParams,
                                    Vector_<>* adjSum) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            for (size_t l = 0; l < LANES; ++l)
                for (size_t i = 0; i < nParams; ++i)
                    (*adjSum)[i] += space[kernel.primalPacks_ + i][l];
        }

        template <class PackT_>
        bool RunBatchSlice(const AAD::Jit::Kernel_& kernel,
                           size_t outIdx,
                           size_t nParams,
                           size_t nPacks,
                           size_t liveLanes,
                           size_t nOut,
                           const PackT_* tilePtr,
                           std::vector<PackT_>* space,
                           double* primalSum,
                           Vector_<>* adjSum) {
            kernel.ClearSeeds(space->data());
            for (size_t l = 0; l < liveLanes; ++l)
                (*space)[kernel.outputSeeds_[outIdx]][l] = 1.0;
            kernel.ClearAdjoints(space->data());
            std::vector<PackT_> outAcc(nOut);
            for (auto& a : outAcc)
                a.fill(0.0);
            if (kernel.RunBatch(space->data(), tilePtr, nPacks, outAcc.data()) != 0)
                return false;
            for (size_t l = 0; l < liveLanes; ++l)
                *primalSum += outAcc[outIdx][l];
            AccumulatePackAdjoints(kernel, *space, nParams, adjSum);
            return true;
        }

        template <class PackT_>
        bool RunSingleOutputBatchChunk(const AAD::Jit::Kernel_& kernel,
                                       size_t outIdx,
                                       size_t nParams,
                                       size_t fullPacks,
                                       size_t remPaths,
                                       size_t nOut,
                                       const std::vector<PackT_>& tile,
                                       const PackT_* tailTile,
                                       std::vector<PackT_>* space,
                                       double* primalSum,
                                       Vector_<>* adjSum) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            if (fullPacks > 0 && !RunBatchSlice(kernel, outIdx, nParams, fullPacks, LANES, nOut, tile.data(), space, primalSum, adjSum))
                return false;
            if (remPaths > 0 && !RunBatchSlice(kernel, outIdx, nParams, 1, remPaths, nOut, tailTile, space, primalSum, adjSum))
                return false;
            return true;
        }

        void InitChunkAadAccum(size_t nParams, bool hasCva, bool hasDva, ChunkAadAccum_* out) {
            out->cvaAdj_.Resize(hasCva ? nParams : 0);
            out->dvaAdj_.Resize(hasDva ? nParams : 0);
            out->cvaAdj_.Fill(0.0);
            out->dvaAdj_.Fill(0.0);
        }

        template <class PackT_>
        void InitPreparedSpace(const AAD::Jit::Kernel_& kernel, const Vector_<>& paramValues, std::vector<PackT_>* space) {
            space->resize(kernel.workspacePacks_);
            for (size_t i = 0; i < paramValues.size(); ++i)
                (*space)[i].fill(paramValues[i]);
            kernel.Prepare(space->data());
        }

        template <class PackT_>
        bool ExecuteSingleSegmentChunk(const AAD::Jit::Kernel_& kernel,
                                       const Vector_<>& paramValues,
                                       size_t dim,
                                       const XvaSimulationSettings_& simSettings,
                                       size_t pathStart,
                                       size_t pathCount,
                                       bool hasCva,
                                       bool hasDva,
                                       ChunkAadAccum_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramValues.size();
            const size_t nOut = static_cast<size_t>(hasCva) + static_cast<size_t>(hasDva);
            InitChunkAadAccum(nParams, hasCva, hasDva, out);

            std::vector<PackT_> space;
            InitPreparedSpace(kernel, paramValues, &space);
            auto gen = CreateRiskGenerator(simSettings, dim, simSettings.pathOffset_ + pathStart);
            Vector_<> draw(dim);
            const size_t fullPacks = pathCount / LANES;
            const size_t remPaths = pathCount % LANES;
            std::vector<PackT_> tile(fullPacks * dim);
            FillSimdNormalsTile(gen.get(), dim, fullPacks, &draw, &tile);
            std::vector<PackT_> tailTile(remPaths > 0 ? dim : 0);
            if (remPaths > 0)
                FillMaskedTailPack(gen.get(), dim, remPaths, &draw, tailTile.data());

            size_t outIdx = 0;
            bool ok = true;
            if (hasCva)
                ok = RunSingleOutputBatchChunk(kernel, outIdx++, nParams, fullPacks, remPaths, nOut, tile, tailTile.data(), &space, &out->cvaSum_,
                                               &out->cvaAdj_);
            if (ok && hasDva)
                ok = RunSingleOutputBatchChunk(kernel, outIdx++, nParams, fullPacks, remPaths, nOut, tile, tailTile.data(), &space, &out->dvaSum_,
                                               &out->dvaAdj_);
            return ok;
        }

        template <class PackT_>
        bool ExecuteZeroDimSingleSegment(const AAD::Jit::Kernel_& kernel,
                                         const Vector_<>& paramValues,
                                         size_t nPaths,
                                         double seedWeight,
                                         bool hasCva,
                                         bool hasDva,
                                         DualSweepResult_* out) {
            const size_t nParams = paramValues.size();
            const double scale = seedWeight * static_cast<double>(nPaths);
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < nParams; ++i)
                space[i].fill(paramValues[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            size_t idx = 0;
            const auto runOut = [&](double* val, Vector_<>* sens) {
                kernel.ClearSeeds(space.data());
                space[kernel.outputSeeds_[idx]][0] = 1.0;
                kernel.ClearAdjoints(space.data());
                kernel.Reverse(space.data());
                *val = scale * space[kernel.outputs_[idx]][0];
                sens->Resize(nParams);
                for (size_t i = 0; i < nParams; ++i)
                    (*sens)[i] = scale * space[kernel.primalPacks_ + i][0];
                ++idx;
            };
            if (hasCva)
                runOut(&out->cvaVal_, &out->cvaSens_);
            if (hasDva)
                runOut(&out->dvaVal_, &out->dvaSens_);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        void ScaleVectorInPlace(double scale, Vector_<>* v) {
            for (double& x : *v)
                x *= scale;
        }

        void AccumSideFromChunk(double chunkSum, const Vector_<>& chunkAdj, double* valOut, Vector_<>* sensOut) {
            *valOut += chunkSum;
            for (size_t i = 0; i < chunkAdj.size(); ++i)
                (*sensOut)[i] += chunkAdj[i];
        }

        void ReduceChunkAadResults(const std::vector<ChunkAadAccum_>& chunks,
                                   size_t nParams,
                                   double seedWeight,
                                   bool hasCva,
                                   bool hasDva,
                                   DualSweepResult_* out) {
            out->cvaVal_ = 0.0;
            out->dvaVal_ = 0.0;
            if (hasCva)
                out->cvaSens_ = Vector_<>(nParams, 0.0);
            if (hasDva)
                out->dvaSens_ = Vector_<>(nParams, 0.0);
            for (const auto& c : chunks) {
                if (hasCva)
                    AccumSideFromChunk(c.cvaSum_, c.cvaAdj_, &out->cvaVal_, &out->cvaSens_);
                if (hasDva)
                    AccumSideFromChunk(c.dvaSum_, c.dvaAdj_, &out->dvaVal_, &out->dvaSens_);
            }
            out->cvaVal_ *= seedWeight;
            out->dvaVal_ *= seedWeight;
            ScaleVectorInPlace(seedWeight, &out->cvaSens_);
            ScaleVectorInPlace(seedWeight, &out->dvaSens_);
        }

        std::pair<size_t, size_t> PlanAadParallelChunks(size_t nPaths, size_t lanes) {
            const size_t minBlock = lanes * 8;
            const size_t target = ShouldUseXvaParallel(nPaths / minBlock) ? std::max<size_t>(1, 4 * ThreadPool_::GetInstance()->NumThreads()) : 1;
            const size_t chunkPaths =
                target > 1 ? std::max<size_t>(minBlock, (((nPaths + target - 1) / target) + lanes - 1) & ~(lanes - 1)) : nPaths;
            return {chunkPaths, (nPaths + chunkPaths - 1) / chunkPaths};
        }

        template <class PackT_>
        bool ExecuteSingleSegmentTyped(const AAD::Jit::Kernel_& kernel,
                                       const Vector_<>& paramValues,
                                       size_t dim,
                                       const XvaSimulationSettings_& simSettings,
                                       double seedWeight,
                                       bool hasCva,
                                       bool hasDva,
                                       DualSweepResult_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            if (dim == 0)
                return ExecuteZeroDimSingleSegment<PackT_>(kernel, paramValues, simSettings.nPaths_, seedWeight, hasCva, hasDva, out);
            const size_t nPaths = simSettings.nPaths_;
            const auto [chunkPaths, nChunks] = PlanAadParallelChunks(nPaths, LANES);
            std::vector<ChunkAadAccum_> chunks(nChunks);
            std::vector<uint8_t> okFlags(nChunks, 0);
            const auto runRange = [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t start = c * chunkPaths;
                    okFlags[c] = ExecuteSingleSegmentChunk<PackT_>(kernel, paramValues, dim, simSettings, start,
                                                                   std::min(chunkPaths, nPaths - start), hasCva, hasDva, &chunks[c])
                                     ? 1
                                     : 0;
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            if (std::any_of(okFlags.begin(), okFlags.end(), [](uint8_t ok) { return !ok; }))
                return false;
            ReduceChunkAadResults(chunks, paramValues.size(), seedWeight, hasCva, hasDva, out);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        template <class ModelDataT_>
        AAD::Jit::Kernel_ CompileSingleSegmentKernel(const ModelDataT_& modelData,
                                                     const MarketAadCtx_& ctx,
                                                     Vector_<>* paramValues,
                                                     Vector_<String_>* labels) {
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            AAD::GSR_<Rec_> kernel(modelData);
            const auto& params = kernel.Parameters();
            paramValues->clear();
            paramValues->reserve(params.size());
            for (Rec_* p : params) {
                const double v = p->PrimalValue();
                paramValues->push_back(v);
                *p = scope.MarkInput(v);
            }
            kernel.ResetAnchorsForRecording();
            ActiveGsrMemo_<Rec_> memo(kernel);
            const auto steps = BuildActiveSteps(kernel, memo, ctx.refEngine_.SimTimes());
            const auto plans = BuildActiveObsPlansRange(kernel, memo, ctx.refEngine_, ctx.trades_, ctx.tradeToNs_, ctx.config_, ctx.cvaW_, ctx.dvaW_,
                                                        0, ctx.config_.clockGrid_.observationDates_.size());
            Vector_<bool> neededMask(ctx.refEngine_.SimDates().size(), false);
            neededMask[0] = true;
            MarkNeededSimIndices(plans, ctx.cvaW_, ctx.dvaW_, 0, &neededMask);
            const size_t dim = ctx.refEngine_.SimDim();
            Vector_<Rec_> zVars;
            zVars.reserve(dim);
            for (size_t d = 0; d < dim; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const Matrix_<> corrLower = AAD::CovarianceFactor(ctx.refEngine_.FactorCorrelations());
            Vector_<Vector_<Rec_>> pathStates(ctx.refEngine_.SimDates().size(), Vector_<Rec_>(ctx.refEngine_.NumFactors(), Rec_(0.0)));
            Vector_<Rec_> pathLogN(ctx.refEngine_.SimDates().size(), Rec_(0.0));
            const size_t lastSim = ctx.refEngine_.SimDates().size() > 0 ? ctx.refEngine_.SimDates().size() - 1 : 0;
            EvolveGsrRangeRec(&scope, steps, corrLower, ctx.refEngine_.NumFactors(), 0, lastSim, neededMask, zVars, 0, &pathStates, &pathLogN);
            Rec_ cvaOut(0.0), dvaOut(0.0);
            AccumulatePathCvaDvaRange(plans, ctx.cvaW_, ctx.dvaW_, 0, ctx.nNs_, pathStates, pathLogN, ctx.riskSettings_.smoothEpsilon_, &cvaOut,
                                      &dvaOut);
            if (ctx.hasCva_)
                scope.MarkOutput(cvaOut);
            if (ctx.hasDva_)
                scope.MarkOutput(dvaOut);
            *labels = kernel.ParameterLabels();
            return AAD::Jit::CompileWide(scope.BuildGraph(), dim > 0 ? AAD::Jit::EntryProfile_::AAD_BATCH : AAD::Jit::EntryProfile_::ALL);
        }

        // -------------------- Checkpointed Multi-Segment Compiled JIT --------------------

        struct CompiledSegment_ {
            AAD::Jit::Kernel_ kernel_;
            size_t simBegin_ = 0;
            size_t simEnd_ = 0;
            size_t normOffset_ = 0;
            size_t segDim_ = 0;
            Vector_<size_t> inCarrySimIndices_;
            Vector_<size_t> outCarrySimIndices_;
            size_t inCarrySlots_ = 0;
            size_t outCarrySlots_ = 0;
        };

        void PushIfWithinBoundary(const GsrPathEngine_& refEngine, const Date_& d, size_t boundarySimIdx, std::vector<size_t>* indices) {
            const size_t idx = refEngine.DateIndex(d);
            if (idx <= boundarySimIdx)
                indices->push_back(idx);
        }

        void CollectOisCarryDates(const OisCouponSpec_& ois,
                                  const GsrPathEngine_& refEngine,
                                  const Date_& evalDate,
                                  const Date_& obsDate,
                                  size_t boundarySimIdx,
                                  std::vector<size_t>* indices) {
            if (CanUseActiveOisTelescoping(ois, evalDate)) {
                const Date_ rEnd = std::min(obsDate, ois.accrualEnd_);
                if (rEnd > ois.accrualStart_) {
                    PushIfWithinBoundary(refEngine, ois.accrualStart_, boundarySimIdx, indices);
                    PushIfWithinBoundary(refEngine, rEnd, boundarySimIdx, indices);
                }
                return;
            }
            for (const auto& obs : ois.observations_)
                if (obs.rateStart_ <= obsDate && !obs.historicalFixing_.has_value() && obs.rateStart_ > evalDate)
                    PushIfWithinBoundary(refEngine, obs.rateStart_, boundarySimIdx, indices);
        }

        bool NeedsSimFixingCarry(const Date_& payDate,
                                 const Date_& fixDate,
                                 const std::optional<double>& histFixing,
                                 const Date_& evalDate,
                                 const Date_& obsDate,
                                 PaymentBoundary_ boundary) {
            return IsPaymentAlive(payDate, obsDate, boundary) && fixDate <= obsDate && !histFixing.has_value() && fixDate > evalDate;
        }

        void CollectTradeCarryDates(const XvaTrade_& tr,
                                    const GsrPathEngine_& refEngine,
                                    const Date_& evalDate,
                                    const Date_& obsDate,
                                    PaymentBoundary_ boundary,
                                    size_t boundarySimIdx,
                                    std::vector<size_t>* indices) {
            for (const auto& flt : tr.floatCoupons_)
                if (NeedsSimFixingCarry(flt.paymentDate_, flt.fixingDate_, flt.historicalFixing_, evalDate, obsDate, boundary))
                    PushIfWithinBoundary(refEngine, flt.fixingDate_, boundarySimIdx, indices);
            for (const auto& fra : tr.fras_)
                if (NeedsSimFixingCarry(fra.paymentDate_, fra.fixingDate_, fra.historicalFixing_, evalDate, obsDate, boundary))
                    PushIfWithinBoundary(refEngine, fra.fixingDate_, boundarySimIdx, indices);
            for (const auto& ois : tr.oisCoupons_)
                if (IsPaymentAlive(ois.paymentDate_, obsDate, boundary))
                    CollectOisCarryDates(ois, refEngine, evalDate, obsDate, boundarySimIdx, indices);
        }

        void CollectFutureCarryDates(const MarketAadCtx_& ctx, size_t obsFrom, size_t boundarySimIdx, Vector_<size_t>* outIndices) {
            std::vector<size_t> indices;
            if (boundarySimIdx > 0)
                indices.push_back(boundarySimIdx);
            const Date_ evalDate = ctx.refEngine_.EvaluationDate();
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            for (size_t o = obsFrom; o < obsDates.size(); ++o) {
                if (ctx.cvaW_[o] == 0.0 && ctx.dvaW_[o] == 0.0)
                    continue;
                for (const auto& tr : ctx.trades_)
                    CollectTradeCarryDates(tr, ctx.refEngine_, evalDate, obsDates[o], ctx.config_.paymentBoundary_, boundarySimIdx, &indices);
            }
            std::sort(indices.begin(), indices.end());
            indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
            outIndices->Resize(indices.size());
            std::copy(indices.begin(), indices.end(), outIndices->begin());
        }

        struct SegmentBounds_ {
            size_t obsBegin_ = 0;
            size_t obsEnd_ = 0;
            size_t simBegin_ = 0;
            size_t simEnd_ = 0;
            Vector_<size_t> inCarry_;
            Vector_<size_t> outCarry_;
        };

        void MarkCarryInputsAndOutputs(AAD::Jit::RecordScope_* scope,
                                       const Vector_<size_t>& carryIndices,
                                       size_t nF,
                                       bool isInput,
                                       Vector_<Vector_<Rec_>>* pathStates,
                                       Vector_<Rec_>* pathLogN) {
            for (const size_t simIdx : carryIndices) {
                for (size_t f = 0; f < nF; ++f) {
                    if (isInput)
                        (*pathStates)[simIdx][f] = scope->MarkInput(0.0);
                    else
                        scope->MarkOutput((*pathStates)[simIdx][f]);
                }
                if (isInput)
                    (*pathLogN)[simIdx] = scope->MarkInput(0.0);
                else
                    scope->MarkOutput((*pathLogN)[simIdx]);
            }
        }

        template <class ModelDataT_>
        CompiledSegment_ CompileOneSegment(const ModelDataT_& modelData,
                                           const MarketAadCtx_& ctx,
                                           const SegmentBounds_& b,
                                           Vector_<>* paramValues,
                                           Vector_<String_>* labels) {
            const size_t nF = ctx.refEngine_.NumFactors();
            const size_t stride = nF + 1;
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            AAD::GSR_<Rec_> kernel(modelData);
            const auto& params = kernel.Parameters();
            if (paramValues->empty()) {
                paramValues->reserve(params.size());
                for (Rec_* p : params)
                    paramValues->push_back(p->PrimalValue());
                *labels = kernel.ParameterLabels();
            }
            for (Rec_* p : params)
                *p = scope.MarkInput(p->PrimalValue());
            kernel.ResetAnchorsForRecording();

            Vector_<Vector_<Rec_>> pathStates(ctx.refEngine_.SimDates().size(), Vector_<Rec_>(nF, Rec_(0.0)));
            Vector_<Rec_> pathLogN(ctx.refEngine_.SimDates().size(), Rec_(0.0));
            MarkCarryInputsAndOutputs(&scope, b.inCarry_, nF, true, &pathStates, &pathLogN);
            ActiveGsrMemo_<Rec_> memo(kernel);
            const auto steps = BuildActiveStepsRange(kernel, memo, ctx.refEngine_.SimTimes(), b.simBegin_, b.simEnd_);
            const auto plans = BuildActiveObsPlansRange(kernel, memo, ctx.refEngine_, ctx.trades_, ctx.tradeToNs_, ctx.config_, ctx.cvaW_, ctx.dvaW_,
                                                        b.obsBegin_, b.obsEnd_);
            Vector_<bool> neededMask(ctx.refEngine_.SimDates().size(), false);
            neededMask[b.simBegin_] = neededMask[b.simEnd_] = true;
            for (const size_t idx : b.outCarry_)
                neededMask[idx] = true;
            MarkNeededSimIndices(plans, ctx.cvaW_, ctx.dvaW_, b.obsBegin_, &neededMask);

            const size_t segDim = (b.simEnd_ - b.simBegin_) * stride;
            Vector_<Rec_> zVars;
            zVars.reserve(segDim);
            for (size_t d = 0; d < segDim; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const Matrix_<> corrLower = AAD::CovarianceFactor(ctx.refEngine_.FactorCorrelations());
            EvolveGsrRangeRec(&scope, steps, corrLower, nF, b.simBegin_, b.simEnd_, neededMask, zVars, 0, &pathStates, &pathLogN);

            Rec_ segCva(0.0), segDva(0.0);
            AccumulatePathCvaDvaRange(plans, ctx.cvaW_, ctx.dvaW_, b.obsBegin_, ctx.nNs_, pathStates, pathLogN, ctx.riskSettings_.smoothEpsilon_,
                                      &segCva, &segDva);
            if (ctx.hasCva_)
                scope.MarkOutput(segCva);
            if (ctx.hasDva_)
                scope.MarkOutput(segDva);
            MarkCarryInputsAndOutputs(&scope, b.outCarry_, nF, false, &pathStates, &pathLogN);
            return {scope.CompileWide(), b.simBegin_, b.simEnd_, b.simBegin_ * stride, segDim, b.inCarry_, b.outCarry_, b.inCarry_.size() * stride,
                    b.outCarry_.size() * stride};
        }

        template <class PackT_>
        void RunSegmentedReverseTarget(const std::vector<CompiledSegment_>& segs,
                                       size_t targetOutIdx,
                                       size_t nXvaOut,
                                       size_t nParams,
                                       size_t liveLanes,
                                       std::vector<std::vector<PackT_>>* spaces,
                                       Vector_<>* adjAcc) {
            std::vector<PackT_> carryAdj;
            for (size_t s = segs.size(); s-- > 0;) {
                const auto& seg = segs[s];
                auto& sp = (*spaces)[s];
                seg.kernel_.ClearSeeds(sp.data());
                for (size_t l = 0; l < liveLanes; ++l)
                    sp[seg.kernel_.outputSeeds_[targetOutIdx]][l] = 1.0;
                for (size_t c = 0; c < seg.outCarrySlots_; ++c)
                    sp[seg.kernel_.outputSeeds_[nXvaOut + c]] = carryAdj[c];
                seg.kernel_.ClearAdjoints(sp.data());
                seg.kernel_.Reverse(sp.data());
                AccumulatePackAdjoints(seg.kernel_, sp, nParams, adjAcc);
                carryAdj.resize(seg.inCarrySlots_);
                for (size_t c = 0; c < seg.inCarrySlots_; ++c)
                    carryAdj[c] = sp[seg.kernel_.primalPacks_ + nParams + c];
            }
        }

        template <class PackT_>
        void AccumLiveLanesSum(const PackT_& pack, size_t liveLanes, double* sumOut) {
            for (size_t l = 0; l < liveLanes; ++l)
                *sumOut += pack[l];
        }

        template <class PackT_>
        void RunSegmentedForwardOnePack(const std::vector<CompiledSegment_>& segs,
                                        size_t nParams,
                                        size_t nXvaOut,
                                        size_t liveLanes,
                                        bool hasCva,
                                        bool hasDva,
                                        const PackT_* normPackBase,
                                        std::vector<std::vector<PackT_>>* spaces,
                                        ChunkAadAccum_* out) {
            for (size_t s = 0; s < segs.size(); ++s) {
                const auto& seg = segs[s];
                auto& sp = (*spaces)[s];
                if (s > 0) {
                    const auto& prev = segs[s - 1];
                    for (size_t c = 0; c < seg.inCarrySlots_; ++c)
                        sp[nParams + c] = (*spaces)[s - 1][prev.kernel_.outputs_[nXvaOut + c]];
                    seg.kernel_.Prepare(sp.data());
                }
                const size_t normSlotBase = nParams + seg.inCarrySlots_;
                for (size_t d = 0; d < seg.segDim_; ++d)
                    sp[normSlotBase + d] = normPackBase[seg.normOffset_ + d];
                seg.kernel_.Forward(sp.data());
                size_t oIdx = 0;
                if (hasCva)
                    AccumLiveLanesSum(sp[seg.kernel_.outputs_[oIdx++]], liveLanes, &out->cvaSum_);
                if (hasDva)
                    AccumLiveLanesSum(sp[seg.kernel_.outputs_[oIdx]], liveLanes, &out->dvaSum_);
            }
        }

        template <class PackT_>
        void InitSegmentWorkspaces(const std::vector<CompiledSegment_>& segs,
                                   const Vector_<>& paramValues,
                                   std::vector<std::vector<PackT_>>* spaces) {
            const size_t nParams = paramValues.size();
            spaces->resize(segs.size());
            for (size_t s = 0; s < segs.size(); ++s) {
                (*spaces)[s].resize(segs[s].kernel_.workspacePacks_);
                for (size_t i = 0; i < nParams; ++i)
                    (*spaces)[s][i].fill(paramValues[i]);
                if (s == 0)
                    segs[s].kernel_.Prepare((*spaces)[s].data());
            }
        }

        template <class PackT_>
        void FillSegmentedBatchTile(Random_* gen,
                                    size_t totalDim,
                                    size_t fullInBatch,
                                    bool hasTailInBatch,
                                    size_t remPaths,
                                    Vector_<>* draw,
                                    std::vector<PackT_>* tile) {
            if (gen == nullptr)
                return;
            if (fullInBatch > 0)
                FillSimdNormalsTile(gen, totalDim, fullInBatch, draw, tile);
            if (hasTailInBatch)
                FillMaskedTailPack(gen, totalDim, remPaths, draw, tile->data() + fullInBatch * totalDim);
        }

        template <class PackT_>
        void RunSegmentedBatchPacks(const std::vector<CompiledSegment_>& segs,
                                    size_t nParams,
                                    size_t nXvaOut,
                                    size_t totalDim,
                                    size_t batchPacks,
                                    bool hasTail,
                                    size_t remPaths,
                                    bool hasCva,
                                    bool hasDva,
                                    const std::vector<PackT_>& tile,
                                    std::vector<std::vector<PackT_>>* spaces,
                                    ChunkAadAccum_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            for (size_t pk = 0; pk < batchPacks; ++pk) {
                const size_t liveLanes = (hasTail && pk + 1 == batchPacks) ? remPaths : LANES;
                RunSegmentedForwardOnePack(segs, nParams, nXvaOut, liveLanes, hasCva, hasDva, tile.data() + pk * totalDim, spaces, out);
                size_t revIdx = 0;
                if (hasCva)
                    RunSegmentedReverseTarget(segs, revIdx++, nXvaOut, nParams, liveLanes, spaces, &out->cvaAdj_);
                if (hasDva)
                    RunSegmentedReverseTarget(segs, revIdx++, nXvaOut, nParams, liveLanes, spaces, &out->dvaAdj_);
            }
        }

        template <class PackT_>
        void ExecuteSegmentedChunk(const std::vector<CompiledSegment_>& segs,
                                   const Vector_<>& paramValues,
                                   size_t totalDim,
                                   const XvaSimulationSettings_& simSettings,
                                   size_t pathStart,
                                   size_t pathCount,
                                   bool hasCva,
                                   bool hasDva,
                                   ChunkAadAccum_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramValues.size();
            const size_t nXvaOut = static_cast<size_t>(hasCva) + static_cast<size_t>(hasDva);
            InitChunkAadAccum(nParams, hasCva, hasDva, out);
            std::vector<std::vector<PackT_>> spaces;
            InitSegmentWorkspaces(segs, paramValues, &spaces);

            auto gen = totalDim > 0 ? CreateRiskGenerator(simSettings, totalDim, simSettings.pathOffset_ + pathStart) : nullptr;
            Vector_<> draw(totalDim);
            constexpr size_t TILE_PACKS = 16;
            const size_t remPaths = pathCount % LANES;
            const size_t totalPacks = (pathCount + LANES - 1) / LANES;
            std::vector<PackT_> tile(std::min(TILE_PACKS, std::max<size_t>(1, totalPacks)) * totalDim);

            for (size_t packDone = 0; packDone < totalPacks;) {
                const size_t batchPacks = std::min(TILE_PACKS, totalPacks - packDone);
                const bool hasTail = (remPaths > 0) && (packDone + batchPacks == totalPacks);
                FillSegmentedBatchTile(gen.get(), totalDim, hasTail ? batchPacks - 1 : batchPacks, hasTail, remPaths, &draw, &tile);
                RunSegmentedBatchPacks(segs, nParams, nXvaOut, totalDim, batchPacks, hasTail, remPaths, hasCva, hasDva, tile, &spaces, out);
                packDone += batchPacks;
            }
        }

        template <class PackT_>
        void ExecuteSegmentedTyped(const std::vector<CompiledSegment_>& segs,
                                   const Vector_<>& paramValues,
                                   const MarketAadCtx_& ctx,
                                   DualSweepResult_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nPaths = ctx.config_.simulation_.nPaths_;
            const auto [chunkPaths, nChunks] = PlanAadParallelChunks(nPaths, LANES);
            std::vector<ChunkAadAccum_> chunks(nChunks);
            const auto runRange = [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t start = c * chunkPaths;
                    ExecuteSegmentedChunk<PackT_>(segs, paramValues, ctx.refEngine_.SimDim(), ctx.config_.simulation_, start,
                                                  std::min(chunkPaths, nPaths - start), ctx.hasCva_, ctx.hasDva_, &chunks[c]);
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            ReduceChunkAadResults(chunks, paramValues.size(), ctx.seedWeight_, ctx.hasCva_, ctx.hasDva_, out);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

        template <class ModelDataT_>
        std::vector<CompiledSegment_> CompileSegmentChain(const ModelDataT_& modelData,
                                                          const MarketAadCtx_& ctx,
                                                          size_t segObsCap,
                                                          Vector_<>* paramValues,
                                                          Vector_<String_>* labels) {
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            std::vector<CompiledSegment_> segs;
            size_t obsBegin = 0;
            size_t simBegin = 0;
            Vector_<size_t> inCarry;
            while (obsBegin < nObs) {
                const size_t obsEnd = std::min(nObs, obsBegin + segObsCap);
                const size_t simEnd = obsEnd < nObs ? ctx.refEngine_.DateIndex(obsDates[obsEnd - 1]) : (ctx.refEngine_.SimDates().size() - 1);
                Vector_<size_t> outCarry;
                if (obsEnd < nObs)
                    CollectFutureCarryDates(ctx, obsEnd, simEnd, &outCarry);
                const SegmentBounds_ bounds{obsBegin, obsEnd, simBegin, simEnd, inCarry, outCarry};
                segs.push_back(CompileOneSegment(modelData, ctx, bounds, paramValues, labels));
                obsBegin = obsEnd;
                simBegin = simEnd;
                inCarry = std::move(outCarry);
            }
            return segs;
        }

        template <class ModelDataT_>
        bool TryRunSegmentedMarketAadJit(const ModelDataT_& modelData, const MarketAadCtx_& ctx, DualSweepResult_* out) {
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            size_t segObsCap = ctx.riskSettings_.maxObsPerSegment_ > 0 ? ctx.riskSettings_.maxObsPerSegment_ : std::max<size_t>(1, nObs / 2);
            const auto t0 = std::chrono::steady_clock::now();
            while (segObsCap >= 1) {
                try {
                    Vector_<> paramValues;
                    Vector_<String_> labels;
                    const auto segs = CompileSegmentChain(modelData, ctx, segObsCap, &paramValues, &labels);
                    const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    size_t totalBytes = 0;
                    for (const auto& s : segs)
                        totalBytes += s.kernel_.codeBytes_;
                    const size_t lanes = segs.front().kernel_.lanes_;
                    if (lanes == 8)
                        ExecuteSegmentedTyped<AAD::Jit::Pack512_>(segs, paramValues, ctx, out);
                    else
                        ExecuteSegmentedTyped<AAD::Jit::Pack_>(segs, paramValues, ctx, out);
                    out->labels_ = std::move(labels);
                    out->diagnostics_ = {true, lanes, totalBytes, compileSec, AAD::CurrentEngine(), String_(), segs.size()};
                    return true;
                } catch (const AAD::Jit::Unsupported_& e) {
                    if (segObsCap == 1) {
                        out->diagnostics_.fallbackReason_ = e.reason_;
                        return false;
                    }
                    segObsCap = std::max<size_t>(1, segObsCap / 2);
                } catch (...) {
                    out->diagnostics_.fallbackReason_ = "Segmented JIT compilation exception";
                    return false;
                }
            }
            return false;
        }

        template <class ModelDataT_>
        bool RunSingleSegmentCompiled(const ModelDataT_& modelData, const MarketAadCtx_& ctx, DualSweepResult_* out) {
            const auto t0 = std::chrono::steady_clock::now();
            Vector_<> paramValues;
            Vector_<String_> labels;
            const AAD::Jit::Kernel_ compiled = CompileSingleSegmentKernel(modelData, ctx, &paramValues, &labels);
            const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const bool ok = compiled.lanes_ == 8
                                ? ExecuteSingleSegmentTyped<AAD::Jit::Pack512_>(compiled, paramValues, ctx.refEngine_.SimDim(),
                                                                                ctx.config_.simulation_, ctx.seedWeight_, ctx.hasCva_, ctx.hasDva_,
                                                                                out)
                                : ExecuteSingleSegmentTyped<AAD::Jit::Pack_>(compiled, paramValues, ctx.refEngine_.SimDim(), ctx.config_.simulation_,
                                                                             ctx.seedWeight_, ctx.hasCva_, ctx.hasDva_, out);
            if (!ok) {
                out->diagnostics_.fallbackReason_ = "JIT runtime guard triggered";
                return false;
            }
            out->labels_ = std::move(labels);
            out->diagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
            return true;
        }

        template <class ModelDataT_>
        bool TryRunMarketAadJit(const ModelDataT_& modelData, const MarketAadCtx_& ctx, DualSweepResult_* out) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                out->diagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            if (ctx.riskSettings_.maxObsPerSegment_ > 0 && ctx.riskSettings_.maxObsPerSegment_ < ctx.config_.clockGrid_.observationDates_.size())
                return TryRunSegmentedMarketAadJit(modelData, ctx, out);
            try {
                return RunSingleSegmentCompiled(modelData, ctx, out);
            } catch (const AAD::Jit::Unsupported_&) {
                return TryRunSegmentedMarketAadJit(modelData, ctx, out);
            } catch (...) {
                out->diagnostics_.fallbackReason_ = "JIT compilation exception";
                return false;
            }
        }

        double PropagateOneTapePath(const MarketAadCtx_& ctx,
                                    const Vector_<ActiveStep_<Number_>>& steps,
                                    const Vector_<ActiveObsPlan_<Number_>>& plans,
                                    const Matrix_<>& corrLower,
                                    const Vector_<>& normals,
                                    const Vector_<>& cvaW,
                                    const Vector_<>& dvaW,
                                    bool isCva,
                                    Vector_<Vector_<Number_>>* pathStates,
                                    Vector_<Number_>* pathLogN) {
            const size_t nF = ctx.refEngine_.NumFactors();
            const auto normAt = [&](size_t idx) { return Number_(normals[idx]); };
            std::fill((*pathStates)[0].begin(), (*pathStates)[0].end(), Number_(0.0));
            (*pathLogN)[0] = Number_(0.0);
            for (size_t k = 1; k < ctx.refEngine_.SimDates().size(); ++k)
                EvolveOneGsrStep(steps[k], corrLower, nF, normAt, (k - 1) * (nF + 1), (*pathStates)[k - 1], (*pathLogN)[k - 1], &(*pathStates)[k],
                                 &(*pathLogN)[k]);
            Number_ cvaAdj(0.0), dvaAdj(0.0);
            AccumulatePathCvaDvaRange(plans, cvaW, dvaW, 0, ctx.nNs_, *pathStates, *pathLogN, ctx.riskSettings_.smoothEpsilon_, &cvaAdj, &dvaAdj);
            const Number_& pathAdj = isCva ? cvaAdj : dvaAdj;
            const double val = ctx.seedWeight_ * Value(pathAdj);
            if (!pathAdj.IsPassive()) {
                Adjoint(pathAdj) = ctx.seedWeight_;
                PropagateToMark(*Tape());
            }
            RewindToMark(*Tape());
            return val;
        }

        double RunTapePathLoop(const MarketAadCtx_& ctx,
                               const Vector_<ActiveStep_<Number_>>& steps,
                               const Vector_<ActiveObsPlan_<Number_>>& plans,
                               const Vector_<>& obsW,
                               bool isCva) {
            const size_t dim = ctx.refEngine_.SimDim();
            auto gen = dim > 0 ? CreateRiskGenerator(ctx.config_.simulation_, dim, ctx.config_.simulation_.pathOffset_) : nullptr;
            Vector_<> normals(dim);
            const Matrix_<> corrLower = AAD::CovarianceFactor(ctx.refEngine_.FactorCorrelations());
            Vector_<Vector_<Number_>> pathStates(ctx.refEngine_.SimDates().size(), Vector_<Number_>(ctx.refEngine_.NumFactors(), Number_(0.0)));
            Vector_<Number_> pathLogN(ctx.refEngine_.SimDates().size(), Number_(0.0));
            const Vector_<> zeroW(obsW.size(), 0.0);
            const Vector_<>& cvaW = isCva ? obsW : zeroW;
            const Vector_<>& dvaW = isCva ? zeroW : obsW;

            double totalPrimal = 0.0;
            for (size_t p = 0; p < ctx.config_.simulation_.nPaths_; ++p) {
                if (gen)
                    gen->FillNormal(&normals);
                totalPrimal += PropagateOneTapePath(ctx, steps, plans, corrLower, normals, cvaW, dvaW, isCva, &pathStates, &pathLogN);
            }
            return totalPrimal;
        }

        template <class ModelDataT_>
        void RunTapeFallbackSingleSide(const ModelDataT_& modelData,
                                       const MarketAadCtx_& ctx,
                                       const Vector_<>& obsW,
                                       bool isCva,
                                       double* valOut,
                                       Vector_<>* sensOut,
                                       Vector_<String_>* labelsOut) {
            Clear(*Tape());
            AAD::GSR_<Number_> kernel(modelData);
            const auto& params = kernel.Parameters();
            for (Number_* p : params)
                PutOnTape(*p);
            NewRecording(*Tape());
            kernel.ResetAnchorsForRecording();
            const Vector_<> zeroW(obsW.size(), 0.0);
            ActiveGsrMemo_<Number_> memo(kernel);
            const auto steps = BuildActiveSteps(kernel, memo, ctx.refEngine_.SimTimes());
            const auto plans = BuildActiveObsPlansRange(kernel, memo, ctx.refEngine_, ctx.trades_, ctx.tradeToNs_, ctx.config_,
                                                        isCva ? obsW : zeroW, isCva ? zeroW : obsW, 0,
                                                        ctx.config_.clockGrid_.observationDates_.size());
            Mark(*Tape());
            *valOut = RunTapePathLoop(ctx, steps, plans, obsW, isCva);
            PropagateMarkToStart(*Tape());
            *labelsOut = kernel.ParameterLabels();
            sensOut->Resize(params.size());
            for (size_t i = 0; i < params.size(); ++i)
                (*sensOut)[i] = Adjoint(*params[i]);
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

        Vector_<size_t> MapTradesToNettingSets(const Vector_<NettingSetGrouping_>& groupings, size_t nTrades) {
            Vector_<size_t> tradeToNs(nTrades, 0);
            for (size_t g = 0; g < groupings.size(); ++g)
                for (const size_t idx : groupings[g].tradeIndices_)
                    tradeToNs[idx] = g;
            return tradeToNs;
        }

        template <class ModelDataT_>
        DualSweepResult_ RunMarketAadCombined(const ModelDataT_& model,
                                              const Vector_<XvaTrade_>& trades,
                                              const XvaEvaluationConfig_& config,
                                              const XvaMarketRiskSettings_& riskSettings) {
            const auto groupings = BuildNettingSetGroupings(trades);
            const auto tradeToNs = MapTradesToNettingSets(groupings, trades.size());
            const auto requiredDates = CollectRequiredSimulationDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_);
            const GsrPathEngine_ refEngine(model, requiredDates, config.simulation_, config.paymentBoundary_);
            const bool hasCva = config.counterpartyCredit_.has_value();
            const bool hasDva = config.ownCredit_.has_value();
            const auto cvaW = ComputeObservationCreditWeights(config, true);
            const auto dvaW = ComputeObservationCreditWeights(config, false);
            const double signScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            const double seedWeight = signScale / static_cast<double>(config.simulation_.nPaths_);
            const MarketAadCtx_ ctx{refEngine, trades, tradeToNs, groupings.size(), cvaW, dvaW, config, riskSettings, seedWeight, hasCva, hasDva};

            DualSweepResult_ out;
            if (!hasCva && !hasDva)
                return out;
            if (TryRunMarketAadJit(model, ctx, &out))
                return out;
            out.diagnostics_.usedCompiledJit_ = false;
            out.diagnostics_.aadEngine_ = AAD::CurrentEngine();
            if (hasCva)
                RunTapeFallbackSingleSide(model, ctx, cvaW, true, &out.cvaVal_, &out.cvaSens_, &out.labels_);
            if (hasDva)
                RunTapeFallbackSingleSide(model, ctx, dvaW, false, &out.dvaVal_, &out.dvaSens_, &out.labels_);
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
            if (paramIdx < nDisc + nProjTotal)
                ApplyCurveBump(paramIdx, delta, nDisc, nProjPerRow, nProjTotal, &discLogDf, &projLogDf);
            else if (paramIdx < nDisc + nProjTotal + gVals.size())
                gVals[paramIdx - nDisc - nProjTotal] += delta;
            else
                hVals[paramIdx - nDisc - nProjTotal - gVals.size()] += delta;
            const GSRModelData_ bumped(
                model.name_,
                Handle_<GSRCurveData_>(new GSRCurveData_(srcCurve.name_, srcCurve.evaluationDate_, srcCurve.currency_, srcCurve.nodeDates_,
                                                         discLogDf, srcCurve.projectionTenors_, projLogDf)),
                Handle_<GSRVolData_>(new GSRVolData_(srcVol.name_, srcVol.gKnotDates_, gVals, srcVol.hKnotDates_, hVals)));
            if (riskSettings.smoothEpsilon_ > 0.0) {
                auto cvaOnly = config;
                cvaOnly.ownCredit_.reset();
                return RunMarketAadCombined(bumped, trades, cvaOnly, riskSettings).cvaVal_;
            }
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
            if (riskSettings.smoothEpsilon_ > 0.0) {
                auto cvaOnly = config;
                cvaOnly.ownCredit_.reset();
                return RunMarketAadCombined(bumped, trades, cvaOnly, riskSettings).cvaVal_;
            }
            return EvaluateGsrPortfolioXva(bumped, trades, config).totalCva_;
        }

        template <class EvalBumpFn_>
        void CheckFiniteDiffAgainstAad(const XvaMarketRiskSettings_& riskSettings, const EvalBumpFn_& evalBump, XvaMarketRiskResult_* res) {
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
        XvaMarketRiskResult_ EvaluateImpl(const ModelDataT_& model,
                                          const Vector_<XvaTrade_>& trades,
                                          const XvaEvaluationConfig_& config,
                                          const XvaMarketRiskSettings_& riskSettings,
                                          const EvalBumpFn_& evalBump) {
            config.Validate();
            REQUIRE(!trades.empty(), "InvalidXvaMarketRisk: trades must be non-empty");
            REQUIRE(riskSettings.smoothEpsilon_ >= 0.0 && riskSettings.fdBump_ > 0.0, "InvalidXvaMarketRiskSettings");
            const auto sweep = RunMarketAadCombined(model, trades, config, riskSettings);
            XvaMarketRiskResult_ res;
            res.cva_ = sweep.cvaVal_;
            res.dva_ = sweep.dvaVal_;
            res.parameterLabels_ = sweep.labels_;
            res.cvaSensitivities_ = sweep.cvaSens_;
            res.dvaSensitivities_ = sweep.dvaSens_;
            res.aadDiagnostics_ = sweep.diagnostics_;
            if (config.counterpartyCredit_.has_value())
                CheckFiniteDiffAgainstAad(riskSettings, evalBump, &res);
            return res;
        }
    } // namespace

    XvaMarketRiskResult_ EvaluateGsrMarketRisk1F(const GSRModelData_& model,
                                                 const Vector_<XvaTrade_>& trades,
                                                 const XvaEvaluationConfig_& config,
                                                 const XvaMarketRiskSettings_& riskSettings) {
        return EvaluateImpl(model, trades, config, riskSettings,
                            [&](size_t idx, double d) { return EvalBumpCva1F(model, trades, config, riskSettings, idx, d); });
    }

    XvaMarketRiskResult_ EvaluateGsrMarketRiskMF(const MultiFactorGSRModelData_& model,
                                                 const Vector_<XvaTrade_>& trades,
                                                 const XvaEvaluationConfig_& config,
                                                 const XvaMarketRiskSettings_& riskSettings) {
        return EvaluateImpl(model, trades, config, riskSettings,
                            [&](size_t idx, double d) { return EvalBumpCvaMF(model, trades, config, riskSettings, idx, d); });
    }
} // namespace Dal::Xva::Detail
