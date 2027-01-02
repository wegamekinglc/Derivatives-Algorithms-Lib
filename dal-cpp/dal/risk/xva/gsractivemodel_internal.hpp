#pragma once

#include <algorithm>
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
#include <dal/risk/xva/csaaad_internal.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva::Detail {
    using Rec_ = AAD::Jit::RecordNumber_;

    inline String_ LowerAsciiRisk(const String_& input) {
        std::string out(input.begin(), input.end());
        for (char& ch : out)
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch - 'A' + 'a');
        return String_(out);
    }

    inline std::unique_ptr<Random_> CreateGsrRiskGenerator(const XvaSimulationSettings_& settings, size_t dim, size_t absOffset) {
        const String_ rsg = LowerAsciiRisk(settings.rsg_);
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

    template <class T_> T_ DotAct(const Vector_<T_>& lhs, const Vector_<T_>& rhs) {
        T_ sum(0.0);
        for (size_t i = 0; i < lhs.size(); ++i)
            sum += lhs[i] * rhs[i];
        return sum;
    }

    template <class T_, class M_> T_ QuadAct(const Vector_<T_>& v, const Matrix_<M_>& m) {
        T_ sum(0.0);
        for (int i = 0; i < m.Rows(); ++i)
            for (int j = 0; j < m.Cols(); ++j)
                sum += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
        return sum;
    }

    template <class T_, class M_> T_ BilinAct(const Vector_<T_>& lhs, const Matrix_<M_>& m, const Vector_<T_>& rhs) {
        T_ sum(0.0);
        for (int i = 0; i < m.Rows(); ++i)
            for (int j = 0; j < m.Cols(); ++j)
                sum += lhs[static_cast<size_t>(i)] * m(i, j) * rhs[static_cast<size_t>(j)];
        return sum;
    }

    template <class T_> Vector_<T_> DiffAct(const Vector_<T_>& lhs, const Vector_<T_>& rhs) {
        Vector_<T_> out(lhs.size(), T_(0.0));
        for (size_t i = 0; i < lhs.size(); ++i)
            out[i] = lhs[i] - rhs[i];
        return out;
    }

    template <class T_> struct ActStep_ {
        Vector_<T_> loading_;
        Vector_<T_> stateVol_;
        Vector_<T_> normals_;
        T_ bridgeVol_ = T_(0.0);
        T_ drift_ = T_(0.0);
    };

    template <class T_> struct ActBond_ {
        Vector_<T_> loading_;
        T_ intercept_ = T_(0.0);
        bool isUnit_ = false;
    };

    template <class T_> T_ EvalActBond(const ActBond_<T_>& bond, const Vector_<T_>& state) {
        if (bond.isUnit_)
            return T_(1.0);
        T_ exponent = bond.intercept_;
        for (size_t i = 0; i < bond.loading_.size(); ++i)
            exponent -= bond.loading_[i] * state[i];
        return Dal::exp(exponent);
    }

    template <class T_> ActBond_<T_> CombineActRatioPay(const ActBond_<T_>& s, const ActBond_<T_>& e, const ActBond_<T_>& p) {
        ActBond_<T_> out;
        const size_t n = p.loading_.size();
        out.loading_.Resize(n);
        for (size_t i = 0; i < n; ++i)
            out.loading_[i] = s.loading_[i] - e.loading_[i] + p.loading_[i];
        out.intercept_ = s.intercept_ - e.intercept_ + p.intercept_;
        out.isUnit_ = false;
        return out;
    }

    template <class T_> Vector_<T_> ActDiscountedMean(const AAD::GSR_<T_>& kernel, double time) {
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

    template <class T_> Matrix_<T_> ActStateVariance(const AAD::GSR_<T_>& kernel, double from, double to) {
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

    template <class T_> struct ActGsrMemo_ {
        const AAD::GSR_<T_>& kernel_;
        std::map<double, Vector_<T_>> meanCache_;
        std::map<double, Matrix_<T_>> varCache_;
        std::map<double, T_> logDfCache_;

        explicit ActGsrMemo_(const AAD::GSR_<T_>& kernel) : kernel_(kernel) {}

        const Vector_<T_>& Mean(double t) {
            auto it = meanCache_.find(t);
            if (it == meanCache_.end())
                it = meanCache_.emplace(t, ActDiscountedMean(kernel_, t)).first;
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

    template <class T_> struct ActObsBondCache_ {
        const AAD::GSR_<T_>& kernel_;
        ActGsrMemo_<T_>& memo_;
        Date_ evalDate_;
        double tObs_ = 0.0;
        const Vector_<T_>& mean_;
        const Matrix_<T_>& var_;
        const T_& logDfObs_;
        std::map<Date_, ActBond_<T_>> byMat_;

        ActObsBondCache_(const AAD::GSR_<T_>& kernel, ActGsrMemo_<T_>& memo, const Date_& evalDate, const Date_& obsDate)
            : kernel_(kernel), memo_(memo), evalDate_(evalDate), tObs_((obsDate - evalDate) / DAYS_PER_YEAR), mean_(memo.Mean(tObs_)),
              var_(memo.Var(tObs_)), logDfObs_(memo.LogDf(tObs_)) {}

        const ActBond_<T_>& Get(const Date_& mat) {
            const auto it = byMat_.find(mat);
            if (it != byMat_.end())
                return it->second;
            const double tMat = (mat - evalDate_) / DAYS_PER_YEAR;
            if (tMat == tObs_) {
                auto [pos, _] = byMat_.emplace(mat, ActBond_<T_>{Vector_<T_>(kernel_.NumFactors(), T_(0.0)), T_(0.0), true});
                return pos->second;
            }
            auto loading = kernel_.GaussianBondLoading(tObs_, tMat);
            const T_ intercept = memo_.LogDf(tMat) - logDfObs_ + DotAct(loading, mean_) - T_(0.5) * QuadAct(loading, var_);
            auto [pos, _] = byMat_.emplace(mat, ActBond_<T_>{std::move(loading), intercept, false});
            return pos->second;
        }
    };

    template <class T_>
    ActBond_<T_> PrepareActBond(const AAD::GSR_<T_>& kernel, ActGsrMemo_<T_>& memo, const Date_& evalDate, const Date_& obsDate, const Date_& mat) {
        const double tObs = (obsDate - evalDate) / DAYS_PER_YEAR;
        const double tMat = (mat - evalDate) / DAYS_PER_YEAR;
        if (tMat == tObs)
            return {Vector_<T_>(kernel.NumFactors(), T_(0.0)), T_(0.0), true};
        auto loading = kernel.GaussianBondLoading(tObs, tMat);
        const T_ intercept =
            memo.LogDf(tMat) - memo.LogDf(tObs) + DotAct(loading, memo.Mean(tObs)) - T_(0.5) * QuadAct(loading, memo.Var(tObs));
        return {std::move(loading), intercept, false};
    }

    inline bool IsSingleCurveProjection(const String_& tenor) { return tenor.empty() || String::Equivalent(tenor, "OIS"); }

    template <class T_> T_ ActProjScale(const AAD::GSR_<T_>& kernel, const Date_& evalDate, const Date_& s, const Date_& e, const String_& tenor) {
        if (IsSingleCurveProjection(tenor))
            return T_(1.0);
        const double ts = (s - evalDate) / DAYS_PER_YEAR;
        const double te = (e - evalDate) / DAYS_PER_YEAR;
        const T_ logProj = kernel.InitialLogProjection(ts, tenor) - kernel.InitialLogProjection(te, tenor);
        const T_ logDisc = kernel.InitialLogDiscount(ts) - kernel.InitialLogDiscount(te);
        return Dal::exp(logProj - logDisc);
    }

    inline bool IsCashflowAlive(const Date_& payDate, const Date_& obsDate, PaymentBoundary_ boundary) {
        return boundary == PaymentBoundary_::Value_::PrePayment ? (payDate >= obsDate) : (payDate > obsDate);
    }

    template <class T_> struct ActFoldedTerm_ {
        size_t nsIdx_ = 0;
        size_t bondIdx_ = 0;
        T_ coeff_ = T_(0.0);
    };

    template <class T_> struct ActSimFixRatio_ {
        size_t fixSimIdx_ = 0;
        ActBond_<T_> ratioBond_;
    };

    template <class T_> struct ActSimFloat_ {
        size_t nsIdx_ = 0;
        size_t fixRatioIdx_ = 0;
        size_t payBondIdx_ = 0;
        T_ ratioCoeff_ = T_(0.0);
    };

    template <class T_> struct ActSimFra_ {
        size_t nsIdx_ = 0;
        size_t fixSimIdx_ = 0;
        size_t payBondIdx_ = 0;
        bool inAdvanceDiscounted_ = true;
        double notional_ = 0.0;
        double fixedRate_ = 0.0;
        double accrual_ = 0.0;
        T_ scale_ = T_(1.0);
        ActBond_<T_> fixStart_;
        ActBond_<T_> fixEnd_;
    };

    template <class T_> struct ActOisFix_ {
        size_t simIdx_ = 0;
        double rateAccrual_ = 0.0;
        double compAccrual_ = 0.0;
        ActBond_<T_> overnightBond_;
    };

    template <class T_> struct ActOis_ {
        size_t nsIdx_ = 0;
        double notional_ = 0.0;
        double spreadTerm_ = 0.0;
        T_ histFactor_ = T_(1.0);
        bool useBankAccount_ = false;
        size_t bankStartSimIdx_ = 0;
        size_t bankEndSimIdx_ = 0;
        Vector_<ActOisFix_<T_>> simFixings_;
        size_t tailBondIdx_ = 0;
        size_t payBondIdx_ = 0;
    };

    template <class T_> struct ActObsPlan_ {
        size_t obsSimIdx_ = 0;
        Vector_<ActBond_<T_>> obsBonds_;
        Vector_<ActSimFixRatio_<T_>> simFixRatios_;
        Vector_<ActFoldedTerm_<T_>> foldedTerms_;
        Vector_<ActSimFloat_<T_>> simFloatFixed_;
        Vector_<ActSimFra_<T_>> simFraFixed_;
        Vector_<ActOis_<T_>> ois_;
    };

    template <class T_> struct ActFoldBuilder_ {
        ActObsBondCache_<T_> bondCache_;
        ActGsrMemo_<T_>& memo_;
        ActObsPlan_<T_>* plan_;
        std::map<Date_, size_t> pureBondIdx_;
        std::map<std::tuple<Date_, Date_, Date_>, size_t> ratioBondIdx_;
        std::map<std::tuple<size_t, Date_, Date_>, size_t> simFixRatioIdx_;
        std::map<std::pair<size_t, size_t>, double> nsBondConst_;
        std::map<std::pair<size_t, size_t>, T_> nsBondActive_;
        std::map<std::tuple<size_t, size_t, size_t>, double> simFloatConst_;
        std::map<std::tuple<size_t, size_t, size_t>, T_> simFloatActive_;

        ActFoldBuilder_(const AAD::GSR_<T_>& kernel, ActGsrMemo_<T_>& memo, const Date_& evalDate, const Date_& obsDate, ActObsPlan_<T_>* plan)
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
            plan_->obsBonds_.push_back(CombineActRatioPay(bondCache_.Get(s), bondCache_.Get(e), bondCache_.Get(p)));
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
            const auto bS = PrepareActBond(kernel, memo_, evalDate, fixDate, s);
            const auto bE = PrepareActBond(kernel, memo_, evalDate, fixDate, e);
            ActBond_<T_> ratio;
            ratio.loading_.Resize(bS.loading_.size());
            for (size_t i = 0; i < bS.loading_.size(); ++i)
                ratio.loading_[i] = bS.loading_[i] - bE.loading_[i];
            ratio.intercept_ = bS.intercept_ - bE.intercept_;
            const size_t idx = plan_->simFixRatios_.size();
            plan_->simFixRatios_.push_back({fixSimIdx, std::move(ratio)});
            simFixRatioIdx_.emplace(key, idx);
            return idx;
        }

        size_t AppendCustomBond(ActBond_<T_> bond) {
            const size_t idx = plan_->obsBonds_.size();
            plan_->obsBonds_.push_back(std::move(bond));
            return idx;
        }

        void AddConstTerm(size_t nsIdx, size_t bondIdx, double coeff) {
            if (coeff != 0.0)
                nsBondConst_[std::make_pair(nsIdx, bondIdx)] += coeff;
        }

        void AddTerm(size_t nsIdx, size_t bondIdx, const T_& coeff) {
            const auto key = std::make_pair(nsIdx, bondIdx);
            const auto it = nsBondActive_.find(key);
            if (it == nsBondActive_.end())
                nsBondActive_.emplace(key, coeff);
            else
                it->second += coeff;
        }

        void AddSimFloatConst(size_t nsIdx, size_t fixRatioIdx, size_t payBondIdx, double coeff) {
            if (coeff != 0.0)
                simFloatConst_[std::make_tuple(nsIdx, fixRatioIdx, payBondIdx)] += coeff;
        }

        void AddSimFloat(size_t nsIdx, size_t fixRatioIdx, size_t payBondIdx, const T_& coeff) {
            const auto key = std::make_tuple(nsIdx, fixRatioIdx, payBondIdx);
            const auto it = simFloatActive_.find(key);
            if (it == simFloatActive_.end())
                simFloatActive_.emplace(key, coeff);
            else
                it->second += coeff;
        }

        template <class KeyT_> static void MergeConst(const std::map<KeyT_, double>& src, std::map<KeyT_, T_>* dst) {
            for (const auto& [k, c] : src) {
                if (c == 0.0)
                    continue;
                auto it = dst->find(k);
                if (it == dst->end())
                    dst->emplace(k, T_(c));
                else
                    it->second += T_(c);
            }
        }

        void Finalize() {
            MergeConst(nsBondConst_, &nsBondActive_);
            plan_->foldedTerms_.reserve(nsBondActive_.size());
            for (auto& [k, coeff] : nsBondActive_)
                plan_->foldedTerms_.push_back({k.first, k.second, std::move(coeff)});
            MergeConst(simFloatConst_, &simFloatActive_);
            plan_->simFloatFixed_.reserve(simFloatActive_.size());
            for (auto& [k, coeff] : simFloatActive_)
                plan_->simFloatFixed_.push_back({std::get<0>(k), std::get<1>(k), std::get<2>(k), std::move(coeff)});
        }
    };

    inline bool ActOisObsContiguous(const Vector_<OisObservationInput_>& obs) {
        for (size_t k = 0; k < obs.size(); ++k) {
            if (obs[k].historicalFixing_.has_value() || std::abs(obs[k].compoundingAccrual_ - obs[k].rateAccrual_) > 1e-12)
                return false;
            if (k > 0 && obs[k].rateStart_ != obs[k - 1].rateEnd_)
                return false;
        }
        return true;
    }

    inline bool CanActOisTelescope(const OisCouponSpec_& coupon, const Date_& valDate) {
        if (!coupon.useBankAccountTelescoping_ || coupon.observations_.empty() || coupon.accrualStart_ < valDate)
            return false;
        if (coupon.observations_.front().rateStart_ != coupon.accrualStart_ || coupon.observations_.back().rateEnd_ != coupon.accrualEnd_)
            return false;
        return ActOisObsContiguous(coupon.observations_);
    }

    template <class T_>
    T_ ActDelayGamma(const AAD::GSR_<T_>& kernel,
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
        return BilinAct(kernel.GaussianBondLoading(tStart, tEnd), ActStateVariance(kernel, tObs, tFix),
                        DiffAct(kernel.GaussianBondLoading(tFix, tEnd), kernel.GaussianBondLoading(tFix, tPay)));
    }

    template <class T_, class DateIdxFn_>
    void AddActFloatFixed(const AAD::GSR_<T_>& kernel,
                          const DateIdxFn_& dateIndex,
                          const Date_& evalDate,
                          size_t nsIdx,
                          size_t payIdx,
                          bool singleCurve,
                          const FloatCouponSpec_& flt,
                          ActFoldBuilder_<T_>* fb) {
        const double payBase = flt.notional_ * flt.payAccrual_;
        if (flt.historicalFixing_.has_value()) {
            fb->AddConstTerm(nsIdx, payIdx, payBase * (*flt.historicalFixing_ + flt.spread_));
            return;
        }
        if (flt.fixingDate_ == evalDate) {
            const T_ scale = ActProjScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
            const T_ pS = Dal::exp(fb->memo_.LogDf((flt.accrualStart_ - evalDate) / DAYS_PER_YEAR));
            const T_ pE = Dal::exp(fb->memo_.LogDf((flt.accrualEnd_ - evalDate) / DAYS_PER_YEAR));
            const T_ rate = (scale * pS / pE - T_(1.0)) / flt.rateAccrual_;
            fb->AddTerm(nsIdx, payIdx, T_(payBase) * (rate + T_(flt.spread_)));
            return;
        }
        const double ratioScalar = payBase / flt.rateAccrual_;
        const size_t ratioIdx = fb->InternSimFixRatio(kernel, evalDate, dateIndex(flt.fixingDate_), flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_);
        if (singleCurve)
            fb->AddSimFloatConst(nsIdx, ratioIdx, payIdx, ratioScalar);
        else
            fb->AddSimFloat(nsIdx, ratioIdx, payIdx,
                            T_(ratioScalar) * ActProjScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_));
        fb->AddConstTerm(nsIdx, payIdx, payBase * (flt.spread_ - 1.0 / flt.rateAccrual_));
    }

    template <class T_, class DateIdxFn_>
    void AddActFloat(const AAD::GSR_<T_>& kernel,
                     const DateIdxFn_& dateIndex,
                     const Date_& evalDate,
                     const Date_& obsDate,
                     size_t nsIdx,
                     const FloatCouponSpec_& flt,
                     ActFoldBuilder_<T_>* fb) {
        const bool singleCurve = IsSingleCurveProjection(flt.projectionTenor_);
        const size_t payIdx = fb->InternPure(flt.paymentDate_);
        if (flt.fixingDate_ <= obsDate) {
            AddActFloatFixed(kernel, dateIndex, evalDate, nsIdx, payIdx, singleCurve, flt, fb);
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
                                   : (T_(ratioScalar) * ActProjScale(kernel, evalDate, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_));
            if (hasPayDelay)
                coeff *= Dal::exp(ActDelayGamma(kernel, evalDate, obsDate, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_));
            fb->AddTerm(nsIdx, fwdIdx, coeff);
        }
        fb->AddConstTerm(nsIdx, payIdx, payBase * (flt.spread_ - 1.0 / flt.rateAccrual_));
    }

    template <class T_, class DateIdxFn_>
    void AddActFraFixed(const AAD::GSR_<T_>& kernel,
                        const DateIdxFn_& dateIndex,
                        const Date_& evalDate,
                        size_t nsIdx,
                        const T_& scale,
                        const FraSpec_& fra,
                        ActFoldBuilder_<T_>* fb) {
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
        fb->plan_->simFraFixed_.push_back({nsIdx, dateIndex(fra.fixingDate_), payIdx, fra.inAdvanceDiscounted_, fra.notional_, fra.fixedRate_,
                                           fra.accrual_, scale, PrepareActBond(kernel, fb->memo_, evalDate, fra.fixingDate_, fra.accrualStart_),
                                           PrepareActBond(kernel, fb->memo_, evalDate, fra.fixingDate_, fra.accrualEnd_)});
    }

    template <class T_, class DateIdxFn_>
    void AddActFra(const AAD::GSR_<T_>& kernel,
                   const DateIdxFn_& dateIndex,
                   const Date_& evalDate,
                   const Date_& obsDate,
                   size_t nsIdx,
                   const FraSpec_& fra,
                   ActFoldBuilder_<T_>* fb) {
        const bool singleCurve = IsSingleCurveProjection(fra.projectionTenor_);
        const T_ scale = ActProjScale(kernel, evalDate, fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
        if (fra.fixingDate_ <= obsDate) {
            AddActFraFixed(kernel, dateIndex, evalDate, nsIdx, scale, fra, fb);
            return;
        }
        const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
        const bool hasPayDelay = (effPay != fra.accrualEnd_);
        if (singleCurve && !hasPayDelay) {
            fb->AddConstTerm(nsIdx, fb->InternRatioAndPay(fra.accrualStart_, fra.accrualEnd_, effPay), fra.notional_);
        } else {
            T_ coeff = T_(fra.notional_) * scale;
            if (hasPayDelay)
                coeff *= Dal::exp(ActDelayGamma(kernel, evalDate, obsDate, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, effPay));
            fb->AddTerm(nsIdx, fb->InternRatioAndPay(fra.accrualStart_, fra.accrualEnd_, effPay), coeff);
        }
        fb->AddConstTerm(nsIdx, fb->InternPure(effPay), -fra.notional_ * (1.0 + fra.accrual_ * fra.fixedRate_));
    }

    struct ActUnobsOisRow_ {
        Date_ s_, e_;
        double ts_, te_, w_;
    };

    template <class T_>
    T_ ActUnobsOisGamma(const AAD::GSR_<T_>& kernel, double tObs, double tPay, const Vector_<ActUnobsOisRow_>& unobs) {
        const size_t nF = kernel.NumFactors();
        const size_t m = unobs.size();
        Vector_<Vector_<T_>> wLoads(m);
        for (size_t k = 0; k < m; ++k) {
            wLoads[k] = kernel.GaussianBondLoading(unobs[k].ts_, unobs[k].te_);
            for (auto& x : wLoads[k])
                x *= unobs[k].w_;
        }
        Vector_<T_> suffix(nF, T_(0.0));
        T_ gamma(0.0);
        for (size_t k = m; k-- > 0;) {
            const auto vOS = ActStateVariance(kernel, tObs, unobs[k].ts_);
            const auto bRow = kernel.GaussianBondLoading(unobs[k].ts_, unobs[k].te_);
            const double w = unobs[k].w_;
            gamma += T_(0.5 * (w + w * w)) * BilinAct(bRow, vOS, bRow);
            gamma -= T_(w) * BilinAct(bRow, vOS, kernel.GaussianBondLoading(unobs[k].ts_, tPay));
            if (k + 1 < m)
                gamma += BilinAct(wLoads[k], vOS, suffix);
            for (size_t f = 0; f < nF; ++f)
                suffix[f] += wLoads[k][f];
        }
        return gamma;
    }

    template <class T_>
    T_ ActContigOisConvexity(const AAD::GSR_<T_>& kernel,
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
            gamma -= BilinAct(kernel.GaussianBondLoading(tStart, tEnd), ActStateVariance(kernel, tObs, tStart), bEndPay);
        Vector_<> subTimes{tStart, tEnd};
        for (const double s : simTimes)
            if (tStart < s && s < tEnd)
                subTimes.push_back(s);
        std::sort(subTimes.begin(), subTimes.end());
        subTimes.erase(std::unique(subTimes.begin(), subTimes.end()), subTimes.end());
        for (size_t i = 1; i < subTimes.size(); ++i) {
            const double mid = 0.5 * (subTimes[i - 1] + subTimes[i]);
            gamma -= BilinAct(kernel.GaussianBondLoading(mid, tEnd), ActStateVariance(kernel, subTimes[i - 1], subTimes[i]), bEndPay);
        }
        return gamma;
    }

    template <class T_, class DateIdxFn_>
    void PopulateActOisTelescoping(const AAD::GSR_<T_>& kernel,
                                   const DateIdxFn_& dateIndex,
                                   const Vector_<>& simTimes,
                                   const Date_& evalDate,
                                   const Date_& obsDate,
                                   const OisCouponSpec_& ois,
                                   const ActBond_<T_>& payBond,
                                   ActFoldBuilder_<T_>* fb,
                                   ActOis_<T_>* entry) {
        entry->useBankAccount_ = true;
        const Date_ rEnd = std::min(obsDate, ois.accrualEnd_);
        if (rEnd > ois.accrualStart_) {
            entry->bankStartSimIdx_ = dateIndex(ois.accrualStart_);
            entry->bankEndSimIdx_ = dateIndex(rEnd);
        }
        if (obsDate >= ois.accrualEnd_) {
            entry->tailBondIdx_ = entry->payBondIdx_;
            return;
        }
        const Date_ tStart = std::max(obsDate, ois.accrualStart_);
        auto tb = CombineActRatioPay(fb->bondCache_.Get(tStart), fb->bondCache_.Get(ois.accrualEnd_), payBond);
        tb.intercept_ += ActContigOisConvexity(kernel, simTimes, (obsDate - evalDate) / DAYS_PER_YEAR, (tStart - evalDate) / DAYS_PER_YEAR,
                                               (ois.accrualEnd_ - evalDate) / DAYS_PER_YEAR, (ois.paymentDate_ - evalDate) / DAYS_PER_YEAR);
        entry->tailBondIdx_ = fb->AppendCustomBond(std::move(tb));
    }

    template <class T_>
    size_t BuildActOisUnobsTail(const AAD::GSR_<T_>& kernel,
                                const Date_& evalDate,
                                const Date_& obsDate,
                                const Date_& payDate,
                                const ActBond_<T_>& payBond,
                                Vector_<ActUnobsOisRow_>* unobs,
                                ActFoldBuilder_<T_>* fb) {
        std::sort(unobs->begin(), unobs->end(), [](const auto& a, const auto& b) { return a.ts_ != b.ts_ ? a.ts_ < b.ts_ : a.te_ < b.te_; });
        ActBond_<T_> tb = payBond;
        tb.isUnit_ = false;
        tb.intercept_ += ActUnobsOisGamma(kernel, (obsDate - evalDate) / DAYS_PER_YEAR, (payDate - evalDate) / DAYS_PER_YEAR, *unobs);
        for (const auto& row : *unobs) {
            const auto& bS = fb->bondCache_.Get(row.s_);
            const auto& bE = fb->bondCache_.Get(row.e_);
            tb.intercept_ += T_(row.w_) * (bS.intercept_ - bE.intercept_);
            for (size_t f = 0; f < kernel.NumFactors(); ++f)
                tb.loading_[f] += T_(row.w_) * (bS.loading_[f] - bE.loading_[f]);
        }
        return fb->AppendCustomBond(std::move(tb));
    }

    template <class T_, class DateIdxFn_>
    void ClassifyActOisObservations(const AAD::GSR_<T_>& kernel,
                                    const DateIdxFn_& dateIndex,
                                    const Date_& evalDate,
                                    const Date_& obsDate,
                                    const OisCouponSpec_& ois,
                                    ActFoldBuilder_<T_>* fb,
                                    ActOis_<T_>* entry,
                                    Vector_<ActUnobsOisRow_>* unobs) {
        for (const auto& obs : ois.observations_) {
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
                entry->simFixings_.push_back({dateIndex(obs.rateStart_), obs.rateAccrual_, obs.compoundingAccrual_,
                                              PrepareActBond(kernel, fb->memo_, evalDate, obs.rateStart_, obs.rateEnd_)});
            }
        }
    }

    template <class T_, class DateIdxFn_>
    void AddActOis(const AAD::GSR_<T_>& kernel,
                   const DateIdxFn_& dateIndex,
                   const Vector_<>& simTimes,
                   const Date_& evalDate,
                   const Date_& obsDate,
                   size_t nsIdx,
                   const OisCouponSpec_& ois,
                   ActFoldBuilder_<T_>* fb) {
        double totalAccrual = 0.0;
        for (const auto& obs : ois.observations_)
            totalAccrual += obs.compoundingAccrual_;
        ActOis_<T_> entry;
        entry.nsIdx_ = nsIdx;
        entry.notional_ = ois.notional_;
        entry.spreadTerm_ = ois.spread_ * totalAccrual;
        entry.payBondIdx_ = fb->InternPure(ois.paymentDate_);
        const auto& payBond = fb->bondCache_.Get(ois.paymentDate_);
        if (CanActOisTelescope(ois, evalDate)) {
            PopulateActOisTelescoping(kernel, dateIndex, simTimes, evalDate, obsDate, ois, payBond, fb, &entry);
            fb->plan_->ois_.push_back(std::move(entry));
            return;
        }
        Vector_<ActUnobsOisRow_> unobs;
        ClassifyActOisObservations(kernel, dateIndex, evalDate, obsDate, ois, fb, &entry, &unobs);
        entry.tailBondIdx_ = unobs.empty() ? entry.payBondIdx_ : BuildActOisUnobsTail(kernel, evalDate, obsDate, ois.paymentDate_, payBond, &unobs, fb);
        fb->plan_->ois_.push_back(std::move(entry));
    }

    template <class T_, class DateIdxFn_>
    void AddActLinearCoupons(const AAD::GSR_<T_>& kernel,
                             const DateIdxFn_& dateIndex,
                             const Date_& evalDate,
                             const Date_& obsDate,
                             PaymentBoundary_ boundary,
                             size_t nsIdx,
                             const XvaTrade_& tr,
                             ActFoldBuilder_<T_>* fb) {
        for (const auto& fix : tr.fixedCoupons_)
            if (IsCashflowAlive(fix.paymentDate_, obsDate, boundary))
                fb->AddConstTerm(nsIdx, fb->InternPure(fix.paymentDate_), fix.amount_);
        for (const auto& flt : tr.floatCoupons_)
            if (IsCashflowAlive(flt.paymentDate_, obsDate, boundary))
                AddActFloat(kernel, dateIndex, evalDate, obsDate, nsIdx, flt, fb);
    }

    template <class T_, class DateIdxFn_>
    void AddActTradeToPlan(const AAD::GSR_<T_>& kernel,
                           const DateIdxFn_& dateIndex,
                           const Vector_<>& simTimes,
                           const Date_& evalDate,
                           const Date_& obsDate,
                           PaymentBoundary_ boundary,
                           size_t nsIdx,
                           const XvaTrade_& tr,
                           ActFoldBuilder_<T_>* fb) {
        AddActLinearCoupons(kernel, dateIndex, evalDate, obsDate, boundary, nsIdx, tr, fb);
        for (const auto& fra : tr.fras_)
            if (IsCashflowAlive(fra.paymentDate_, obsDate, boundary))
                AddActFra(kernel, dateIndex, evalDate, obsDate, nsIdx, fra, fb);
        for (const auto& ois : tr.oisCoupons_)
            if (IsCashflowAlive(ois.paymentDate_, obsDate, boundary))
                AddActOis(kernel, dateIndex, simTimes, evalDate, obsDate, nsIdx, ois, fb);
    }

    template <class T_>
    T_ EvalActOisRealized(const ActOis_<T_>& ois, const Vector_<Vector_<T_>>& pathStates, const Vector_<T_>& pathLogN) {
        T_ realized = ois.histFactor_;
        if (ois.useBankAccount_) {
            if (ois.bankEndSimIdx_ > ois.bankStartSimIdx_)
                realized *= Dal::exp(pathLogN[ois.bankEndSimIdx_] - pathLogN[ois.bankStartSimIdx_]);
            return realized;
        }
        for (const auto& fix : ois.simFixings_) {
            const T_ pOv = EvalActBond(fix.overnightBond_, pathStates[fix.simIdx_]);
            realized *= T_(1.0) + fix.compAccrual_ * (T_(1.0) / pOv - T_(1.0)) / fix.rateAccrual_;
        }
        return realized;
    }

    template <class T_>
    void AccumulateActNonFoldedMtm(const ActObsPlan_<T_>& plan,
                                   const Vector_<T_>& bondVals,
                                   const Vector_<Vector_<T_>>& pathStates,
                                   const Vector_<T_>& pathLogN,
                                   Vector_<T_>* nsMtm) {
        for (const auto& fra : plan.simFraFixed_) {
            const T_ rate =
                (fra.scale_ * EvalActBond(fra.fixStart_, pathStates[fra.fixSimIdx_]) / EvalActBond(fra.fixEnd_, pathStates[fra.fixSimIdx_]) - T_(1.0)) /
                fra.accrual_;
            T_ amount = fra.accrual_ * (rate - T_(fra.fixedRate_));
            if (fra.inAdvanceDiscounted_)
                amount = amount / (T_(1.0) + fra.accrual_ * rate);
            (*nsMtm)[fra.nsIdx_] += fra.notional_ * amount * bondVals[fra.payBondIdx_];
        }
        for (const auto& ois : plan.ois_) {
            const T_ realized = EvalActOisRealized(ois, pathStates, pathLogN);
            (*nsMtm)[ois.nsIdx_] +=
                ois.notional_ * (realized * bondVals[ois.tailBondIdx_] + T_(ois.spreadTerm_ - 1.0) * bondVals[ois.payBondIdx_]);
        }
    }

    template <class T_>
    void EvalActPlanMtm(const ActObsPlan_<T_>& plan,
                        const Vector_<Vector_<T_>>& pathStates,
                        const Vector_<T_>& pathLogN,
                        Vector_<T_>* nsMtm) {
        const auto& obsState = pathStates[plan.obsSimIdx_];
        for (auto& v : *nsMtm)
            v = T_(0.0);
        Vector_<T_> bondVals(plan.obsBonds_.size(), T_(1.0));
        for (size_t b = 0; b < plan.obsBonds_.size(); ++b)
            bondVals[b] = EvalActBond(plan.obsBonds_[b], obsState);
        Vector_<T_> fixRatioVals(plan.simFixRatios_.size(), T_(1.0));
        for (size_t r = 0; r < plan.simFixRatios_.size(); ++r)
            fixRatioVals[r] = EvalActBond(plan.simFixRatios_[r].ratioBond_, pathStates[plan.simFixRatios_[r].fixSimIdx_]);
        for (const auto& term : plan.foldedTerms_)
            (*nsMtm)[term.nsIdx_] += term.coeff_ * bondVals[term.bondIdx_];
        for (const auto& flt : plan.simFloatFixed_)
            (*nsMtm)[flt.nsIdx_] += flt.ratioCoeff_ * fixRatioVals[flt.fixRatioIdx_] * bondVals[flt.payBondIdx_];
        AccumulateActNonFoldedMtm(plan, bondVals, pathStates, pathLogN, nsMtm);
    }

    template <class T_>
    Vector_<ActStep_<T_>> BuildActStepsRange(const AAD::GSR_<T_>& kernel, ActGsrMemo_<T_>& memo, const Vector_<>& simTimes, size_t simBegin, size_t simEnd) {
        const size_t nSim = simTimes.size();
        const size_t nF = kernel.NumFactors();
        const auto& corr = kernel.FactorCorrelations();
        Vector_<ActStep_<T_>> steps(nSim);
        const size_t firstK = std::max<size_t>(1, simBegin + 1);
        const size_t lastK = std::min(simEnd, nSim > 0 ? nSim - 1 : 0);
        for (size_t k = firstK; k <= lastK; ++k) {
            const double from = simTimes[k - 1];
            const double to = simTimes[k];
            const double dt = to - from;
            const double sqrtDt = std::sqrt(dt);
            const auto g = kernel.FactorVolatilities(from);
            const auto h = kernel.ShortRateLoadings(from);

            ActStep_<T_> step;
            step.loading_ = kernel.GaussianBondLoading(from, to);
            step.stateVol_.Resize(nF);
            step.normals_.Resize(nF);
            for (size_t i = 0; i < nF; ++i) {
                step.stateVol_[i] = g[i] * sqrtDt;
                step.normals_[i] = T_(0.5 * dt * sqrtDt) * h[i] * g[i];
            }
            T_ bridgeVar(0.0);
            for (size_t i = 0; i < nF; ++i)
                for (size_t j = 0; j < nF; ++j)
                    bridgeVar += h[i] * g[i] * corr(static_cast<int>(i), static_cast<int>(j)) * h[j] * g[j];
            bridgeVar *= T_(dt * dt * dt / 12.0);
            if constexpr (std::is_same_v<T_, Rec_>) {
                step.bridgeVol_ = AAD::Jit::Select(bridgeVar > 0.0, Dal::sqrt(Dal::max(bridgeVar, Rec_(1e-300))), Rec_(0.0));
            } else {
                step.bridgeVol_ = AAD::Value(bridgeVar) > 0.0 ? Dal::sqrt(bridgeVar) : T_(0.0);
            }
            step.drift_ = memo.LogDf(from) - memo.LogDf(to) - DotAct(step.loading_, memo.Mean(from)) +
                          T_(0.5) * QuadAct(step.loading_, memo.Var(from)) + T_(2.0) * bridgeVar;
            steps[k] = std::move(step);
        }
        return steps;
    }

    template <class T_, class NormAccess_>
    void EvolveActGsrStep(const ActStep_<T_>& step,
                          const Matrix_<>& corrLower,
                          size_t nF,
                          const NormAccess_& normAt,
                          size_t slotBase,
                          const Vector_<T_>& prevState,
                          const T_& prevLogN,
                          Vector_<T_>* curState,
                          T_* curLogN,
                          Vector_<T_>* correlatedOut = nullptr) {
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
        if (correlatedOut != nullptr)
            *correlatedOut = std::move(correlated);
    }

    inline Vector_<> ComputeObsCreditW(const XvaEvaluationConfig_& config, bool computeCva) {
        const size_t nObs = config.clockGrid_.observationDates_.size();
        Vector_<> obsWeights(nObs, 0.0);
        const size_t nInt = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
        const auto& party = computeCva ? config.counterpartyCredit_ : config.ownCredit_;
        if (!party.has_value() || nInt == 0)
            return obsWeights;
        const auto& otherParty = computeCva ? config.ownCredit_ : config.counterpartyCredit_;
        const double lgd = 1.0 - party->recoveryRate_;
        const SurvivalCurve_* otherPtr = otherParty.has_value() ? &otherParty->survivalCurve_ : nullptr;
        const auto probs = ComputeIntervalDefaultProbabilities<double>(party->survivalCurve_, otherPtr, config.clockGrid_.defaultGrid_,
                                                                       config.defaultWeightMode_);
        const double rho = config.integrationRightWeight_;
        const auto& co = config.clockGrid_.closeoutDateIndex_;
        for (size_t k = 0; k < nInt; ++k) {
            const double w = lgd * probs[k];
            obsWeights[co[k]] += (1.0 - rho) * w;
            obsWeights[co[k + 1]] += rho * w;
        }
        return obsWeights;
    }

    template <class PackT_>
    bool RunBatchSliceGeneric(const AAD::Jit::Kernel_& kernel,
                              size_t outIdx,
                              size_t nParams,
                              size_t nPacks,
                              size_t liveLanes,
                              size_t nOut,
                              const PackT_* tilePtr,
                              std::vector<PackT_>* space,
                              double* primalSum,
                              Vector_<>* adjSum) {
        constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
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
        for (size_t l = 0; l < LANES; ++l)
            for (size_t i = 0; i < nParams; ++i)
                (*adjSum)[i] += (*space)[kernel.primalPacks_ + i][l];
        return true;
    }

    template <class PackT_>
    void FillMaskedTailGeneric(Random_* gen, size_t dim, size_t remPaths, Vector_<>* draw, PackT_* tailOut) {
        for (size_t d = 0; d < dim; ++d)
            tailOut[d].fill(0.0);
        for (size_t l = 0; l < remPaths; ++l) {
            gen->FillNormal(draw);
            for (size_t d = 0; d < dim; ++d)
                tailOut[d][l] = (*draw)[d];
        }
    }

    inline std::pair<size_t, size_t> PlanParallelAadChunks(size_t nPaths, size_t lanes) {
        const size_t minBlock = lanes * 8;
        const size_t target = ShouldUseXvaParallel(nPaths / minBlock) ? std::max<size_t>(1, 4 * ThreadPool_::GetInstance()->NumThreads()) : 1;
        const size_t chunkPaths =
            target > 1 ? std::max<size_t>(minBlock, (((nPaths + target - 1) / target) + lanes - 1) & ~(lanes - 1)) : nPaths;
        return {chunkPaths, (nPaths + chunkPaths - 1) / chunkPaths};
    }
} // namespace Dal::Xva::Detail
