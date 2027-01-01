#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/nonlinearxva.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        constexpr double INV_SQRT_2 = 0.70710678118654752440;
        constexpr double INV_SQRT_2PI = 0.39894228040143267794;

        double NormCdfNl(double x) { return 0.5 * std::erfc(-x * INV_SQRT_2); }

        double NormPdfNl(double x) { return INV_SQRT_2PI * std::exp(-0.5 * x * x); }

        double BlackFormula(double fwd, double strike, double stdDev, bool isCall) {
            if (stdDev <= 1e-14 || fwd <= 0.0 || strike <= 0.0)
                return std::max(isCall ? (fwd - strike) : (strike - fwd), 0.0);
            const double d1 = (std::log(fwd / strike) + 0.5 * stdDev * stdDev) / stdDev;
            const double d2 = d1 - stdDev;
            return isCall ? (fwd * NormCdfNl(d1) - strike * NormCdfNl(d2)) : (strike * NormCdfNl(-d2) - fwd * NormCdfNl(-d1));
        }

        double BachelierFormula(double fwd, double strike, double stdDev, bool isCall) {
            const double sign = isCall ? 1.0 : -1.0;
            if (stdDev <= 1e-14)
                return std::max(sign * (fwd - strike), 0.0);
            const double d = sign * (fwd - strike) / stdDev;
            return sign * (fwd - strike) * NormCdfNl(d) + stdDev * NormPdfNl(d);
        }

        bool IsLiveNl(const Date_& payDate, const Date_& obsDate, PaymentBoundary_ boundary) {
            return boundary == PaymentBoundary_::Value_::PrePayment ? (payDate >= obsDate) : (payDate > obsDate);
        }

        double BilinearNl(const Vector_<>& u, const Vector_<>& v, const Matrix_<>& m) {
            double s = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    s += u[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return s;
        }

        Vector_<> SubVecNl(const Vector_<>& a, const Vector_<>& b) {
            Vector_<> out(a.size());
            for (size_t i = 0; i < a.size(); ++i)
                out[i] = a[i] - b[i];
            return out;
        }

        double QuadNl(const Vector_<>& v, const Matrix_<>& m) { return BilinearNl(v, v, m); }

        double FxFactorAt(const CrossAssetPathChunk_& chunk, size_t ccyIdx, size_t p, size_t simIdx) {
            return ccyIdx == 0 ? 1.0 : chunk.FxSpot(ccyIdx - 1, p, simIdx);
        }

        struct CrossMemo_ {
            std::unordered_map<std::uint64_t, PreparedBond_> nomBonds_;
            std::unordered_map<std::uint64_t, PreparedBond_> realBonds_;
            std::unordered_map<std::uint64_t, Vector_<>> nomLoadings_;
            std::unordered_map<std::uint64_t, Matrix_<>> nomVars_;
            std::unordered_map<std::uint64_t, double> fxStdDevs_;
            std::unordered_map<std::uint64_t, double> yoyConvExps_;

            static std::uint64_t Key3(size_t idx, int d0, int d1) noexcept {
                return (static_cast<std::uint64_t>(idx) << 42) | (static_cast<std::uint64_t>(d0 & 0x1FFFFF) << 21) |
                       static_cast<std::uint64_t>(d1 & 0x1FFFFF);
            }

            static std::uint64_t Key4(size_t idx, int d0, int d1, int d2) noexcept {
                return (static_cast<std::uint64_t>(idx) << 48) | (static_cast<std::uint64_t>(d0 & 0xFFFF) << 32) |
                       (static_cast<std::uint64_t>(d1 & 0xFFFF) << 16) | static_cast<std::uint64_t>(d2 & 0xFFFF);
            }

            const PreparedBond_& NomBond(const CrossAssetPathEngine_& eng, size_t ccyIdx, const Date_& obsDate, const Date_& matDate) {
                const auto key = Key3(ccyIdx, obsDate - eng.EvaluationDate(), matDate - eng.EvaluationDate());
                const auto it = nomBonds_.find(key);
                if (it != nomBonds_.end())
                    return it->second;
                return nomBonds_.emplace(key, eng.PrepareNominalBond(ccyIdx, obsDate, matDate)).first->second;
            }

            const PreparedBond_& RealBond(const CrossAssetPathEngine_& eng, size_t kIdx, const Date_& obsDate, const Date_& matDate) {
                const auto key = Key3(kIdx, obsDate - eng.EvaluationDate(), matDate - eng.EvaluationDate());
                const auto it = realBonds_.find(key);
                if (it != realBonds_.end())
                    return it->second;
                return realBonds_.emplace(key, eng.PrepareRealBond(kIdx, obsDate, matDate)).first->second;
            }

            const Vector_<>& NomLoading(const CrossAssetPathEngine_& eng, size_t ccyIdx, const Date_& d0, const Date_& d1) {
                const auto key = Key3(ccyIdx, d0 - eng.EvaluationDate(), d1 - eng.EvaluationDate());
                const auto it = nomLoadings_.find(key);
                if (it != nomLoadings_.end())
                    return it->second;
                return nomLoadings_.emplace(key, eng.NominalBondLoading(ccyIdx, eng.Time(d0), eng.Time(d1))).first->second;
            }

            const Matrix_<>& NomVar(const CrossAssetPathEngine_& eng, size_t ccyIdx, const Date_& d0, const Date_& d1) {
                const auto key = Key3(ccyIdx, d0 - eng.EvaluationDate(), d1 - eng.EvaluationDate());
                const auto it = nomVars_.find(key);
                if (it != nomVars_.end())
                    return it->second;
                return nomVars_.emplace(key, eng.NominalStateVariance(ccyIdx, eng.Time(d0), eng.Time(d1))).first->second;
            }

            double FxStdDev(const CrossAssetPathEngine_& eng, size_t fIdx, const Date_& d0, const Date_& d1) {
                const auto key = Key3(fIdx, d0 - eng.EvaluationDate(), d1 - eng.EvaluationDate());
                const auto it = fxStdDevs_.find(key);
                if (it != fxStdDevs_.end())
                    return it->second;
                return fxStdDevs_.emplace(key, std::sqrt(eng.FxForwardLogVariance(fIdx, eng.Time(d0), eng.Time(d1)))).first->second;
            }

            double YoyConvExp(const CrossAssetPathEngine_& eng, size_t kIdx, const Date_& dObs, const Date_& d0, const Date_& d1) {
                const auto key = Key4(kIdx, dObs - eng.EvaluationDate(), d0 - eng.EvaluationDate(), d1 - eng.EvaluationDate());
                const auto it = yoyConvExps_.find(key);
                if (it != yoyConvExps_.end())
                    return it->second;
                return yoyConvExps_.emplace(key, std::exp(eng.YoyInflationConvexity(kIdx, eng.Time(dObs), eng.Time(d0), eng.Time(d1)))).first->second;
            }
        };

        thread_local CrossMemo_* gCrossMemo = nullptr;

        double EvalNomBondAt(const CrossAssetPathEngine_& eng,
                             const CrossAssetPathChunk_& chunk,
                             size_t ccyIdx,
                             size_t p,
                             const Date_& obsDate,
                             size_t obsSimIdx,
                             const Date_& matDate) {
            if (matDate <= obsDate)
                return 1.0;
            const auto* x = chunk.currencyChunks_[ccyIdx].State(p, obsSimIdx);
            if (gCrossMemo != nullptr)
                return GsrPathEngine_::EvaluateBond(gCrossMemo->NomBond(eng, ccyIdx, obsDate, matDate), x);
            return GsrPathEngine_::EvaluateBond(eng.PrepareNominalBond(ccyIdx, obsDate, matDate), x);
        }

        double EvalRealBondAt(const CrossAssetPathEngine_& eng,
                              const CrossAssetPathChunk_& chunk,
                              size_t kIdx,
                              size_t p,
                              const Date_& obsDate,
                              size_t obsSimIdx,
                              const Date_& matDate) {
            if (matDate <= obsDate)
                return 1.0;
            const auto* x = chunk.realRateChunks_[kIdx].State(p, obsSimIdx);
            if (gCrossMemo != nullptr)
                return GsrPathEngine_::EvaluateBond(gCrossMemo->RealBond(eng, kIdx, obsDate, matDate), x);
            return GsrPathEngine_::EvaluateBond(eng.PrepareRealBond(kIdx, obsDate, matDate), x);
        }

        const Vector_<>& MemoNomLoading(const CrossAssetPathEngine_& eng, size_t ccyIdx, const Date_& d0, const Date_& d1) {
            return gCrossMemo->NomLoading(eng, ccyIdx, d0, d1);
        }

        const Matrix_<>& MemoNomVar(const CrossAssetPathEngine_& eng, size_t ccyIdx, const Date_& d0, const Date_& d1) {
            return gCrossMemo->NomVar(eng, ccyIdx, d0, d1);
        }

        // -------------------- Linear Currency Leg Revaluation --------------------

        double EvalLinearCcyLegAt(const CrossAssetPathEngine_& eng,
                                  const CrossAssetPathChunk_& chunk,
                                  size_t ccyIdx,
                                  size_t p,
                                  const Date_& obsDate,
                                  size_t obsSimIdx,
                                  const XvaTrade_& tr,
                                  PaymentBoundary_ bnd) {
            double v = 0.0;
            for (const auto& fc : tr.fixedCoupons_)
                if (IsLiveNl(fc.paymentDate_, obsDate, bnd))
                    v += fc.amount_ * EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, fc.paymentDate_);
            for (const auto& fl : tr.floatCoupons_) {
                if (!IsLiveNl(fl.paymentDate_, obsDate, bnd))
                    continue;
                const double dfPay = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, fl.paymentDate_);
                if (fl.historicalFixing_.has_value()) {
                    v += fl.notional_ * fl.payAccrual_ * (*fl.historicalFixing_ + fl.spread_) * dfPay;
                    continue;
                }
                const double scale = eng.ProjectionScale(ccyIdx, fl.accrualStart_, fl.accrualEnd_, fl.projectionTenor_);
                if (fl.fixingDate_ <= obsDate) {
                    const size_t fIdx = eng.DateIndex(fl.fixingDate_);
                    const double pS = EvalNomBondAt(eng, chunk, ccyIdx, p, fl.fixingDate_, fIdx, fl.accrualStart_);
                    const double pE = EvalNomBondAt(eng, chunk, ccyIdx, p, fl.fixingDate_, fIdx, fl.accrualEnd_);
                    v += fl.notional_ * fl.payAccrual_ * (((scale * pS / pE - 1.0) / fl.rateAccrual_) + fl.spread_) * dfPay;
                } else {
                    const double pS = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, fl.accrualStart_);
                    const double pE = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, fl.accrualEnd_);
                    double conv = 1.0;
                    if (fl.paymentDate_ != fl.accrualEnd_) {
                        const Vector_<> q = SubVecNl(MemoNomLoading(eng, ccyIdx, fl.fixingDate_, fl.accrualEnd_),
                                                     MemoNomLoading(eng, ccyIdx, fl.fixingDate_, fl.accrualStart_));
                        conv = std::exp(
                            -BilinearNl(q, MemoNomLoading(eng, ccyIdx, fl.accrualEnd_, fl.paymentDate_), MemoNomVar(eng, ccyIdx, obsDate, fl.fixingDate_)));
                    }
                    v += fl.notional_ * fl.payAccrual_ * (((scale * conv * pS / pE - 1.0) / fl.rateAccrual_) + fl.spread_) * dfPay;
                }
            }
            return v;
        }

        // -------------------- Nonlinear Product Evaluators --------------------

        double EvalCapFloorCouponAt(const CrossAssetPathEngine_& eng,
                                    const CrossAssetPathChunk_& chunk,
                                    size_t p,
                                    const Date_& obsDate,
                                    size_t obsSimIdx,
                                    const CapFloorCouponSpec_& c,
                                    PaymentBoundary_ bnd) {
            if (!IsLiveNl(c.paymentDate_, obsDate, bnd))
                return 0.0;
            const size_t ccyIdx = eng.CurrencyIndex(c.currency_);
            const double fx = FxFactorAt(chunk, ccyIdx, p, obsSimIdx);
            const double posSign = c.isLong_ ? 1.0 : -1.0;
            const double dfPay = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, c.paymentDate_);
            if (c.historicalFixing_.has_value() || c.fixingDate_ <= obsDate) {
                double rate = 0.0;
                if (c.historicalFixing_.has_value()) {
                    rate = *c.historicalFixing_;
                } else {
                    const size_t fIdx = eng.DateIndex(c.fixingDate_);
                    const double scale = eng.ProjectionScale(ccyIdx, c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
                    const double pS = EvalNomBondAt(eng, chunk, ccyIdx, p, c.fixingDate_, fIdx, c.accrualStart_);
                    const double pE = EvalNomBondAt(eng, chunk, ccyIdx, p, c.fixingDate_, fIdx, c.accrualEnd_);
                    rate = (scale * (pS / pE) - 1.0) / c.rateAccrual_;
                }
                const double intr = std::max(c.isCap_ ? (rate - c.strike_) : (c.strike_ - rate), 0.0);
                return fx * posSign * c.notional_ * c.payAccrual_ * intr * dfPay;
            }
            const double scale = eng.ProjectionScale(ccyIdx, c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
            const double pS = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, c.accrualStart_);
            const double pE = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, c.accrualEnd_);
            const Vector_<> q =
                SubVecNl(MemoNomLoading(eng, ccyIdx, c.fixingDate_, c.accrualEnd_), MemoNomLoading(eng, ccyIdx, c.fixingDate_, c.accrualStart_));
            const auto& var = MemoNomVar(eng, ccyIdx, obsDate, c.fixingDate_);
            const double conv =
                c.paymentDate_ != c.accrualEnd_ ? std::exp(-BilinearNl(q, MemoNomLoading(eng, ccyIdx, c.accrualEnd_, c.paymentDate_), var)) : 1.0;
            const double fwdG = scale * conv * (pS / pE);
            const double kEff = 1.0 + c.rateAccrual_ * c.strike_;
            const double stdDev = std::sqrt(std::max(0.0, QuadNl(q, var)));
            const double optVal = BlackFormula(fwdG, kEff, stdDev, c.isCap_);
            return fx * posSign * c.notional_ * (c.payAccrual_ / c.rateAccrual_) * dfPay * optVal;
        }

        double EvalUnderlyingSwapMtmAt(const CrossAssetPathEngine_& eng,
                                       const CrossAssetPathChunk_& chunk,
                                       size_t ccyIdx,
                                       size_t p,
                                       const Date_& obsDate,
                                       size_t obsSimIdx,
                                       const EuropeanSwaptionSpec_& sw,
                                       PaymentBoundary_ bnd) {
            double fltPv = 0.0, fixPv = 0.0;
            for (size_t i = 0; i < sw.fixedPayDates_.size(); ++i)
                if (IsLiveNl(sw.fixedPayDates_[i], obsDate, bnd))
                    fixPv += sw.fixedAccruals_[i] * sw.strike_ * EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.fixedPayDates_[i]);
            for (size_t i = 0; i < sw.floatPayDates_.size(); ++i) {
                if (!IsLiveNl(sw.floatPayDates_[i], obsDate, bnd))
                    continue;
                const double dfP = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.floatPayDates_[i]);
                const double scale = eng.ProjectionScale(ccyIdx, sw.floatStartDates_[i], sw.floatEndDates_[i], sw.projectionTenor_);
                const Date_ refD = sw.floatFixDates_[i] <= obsDate ? sw.floatFixDates_[i] : obsDate;
                const size_t refIdx = sw.floatFixDates_[i] <= obsDate ? eng.DateIndex(sw.floatFixDates_[i]) : obsSimIdx;
                const double pS = EvalNomBondAt(eng, chunk, ccyIdx, p, refD, refIdx, sw.floatStartDates_[i]);
                const double pE = EvalNomBondAt(eng, chunk, ccyIdx, p, refD, refIdx, sw.floatEndDates_[i]);
                fltPv += (scale * (pS / pE) - 1.0) * dfP;
            }
            return sw.notional_ * (sw.isPayer_ ? (fltPv - fixPv) : (fixPv - fltPv));
        }

        double EvalSwaptionPreExpiry(const CrossAssetPathEngine_& eng,
                                     const CrossAssetPathChunk_& chunk,
                                     size_t ccyIdx,
                                     size_t p,
                                     const Date_& obsDate,
                                     size_t obsSimIdx,
                                     const EuropeanSwaptionSpec_& sw) {
            const size_t nF = MemoNomLoading(eng, ccyIdx, obsDate, sw.expiryDate_).size();
            double annuity = 0.0, fltPv = 0.0;
            Vector_<> gradA(nF, 0.0), gradF(nF, 0.0);
            for (size_t i = 0; i < sw.fixedPayDates_.size(); ++i) {
                const double w = sw.fixedAccruals_[i] * EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.fixedPayDates_[i]);
                annuity += w;
                const auto& b = MemoNomLoading(eng, ccyIdx, sw.expiryDate_, sw.fixedPayDates_[i]);
                for (size_t f = 0; f < nF; ++f)
                    gradA[f] -= w * b[f];
            }
            for (size_t i = 0; i < sw.floatPayDates_.size(); ++i) {
                const double pS = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.floatStartDates_[i]);
                const double pE = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.floatEndDates_[i]);
                const double scale = eng.ProjectionScale(ccyIdx, sw.floatStartDates_[i], sw.floatEndDates_[i], sw.projectionTenor_);
                fltPv += scale * pS - pE;
                const auto& bS = MemoNomLoading(eng, ccyIdx, sw.expiryDate_, sw.floatStartDates_[i]);
                const auto& bE = MemoNomLoading(eng, ccyIdx, sw.expiryDate_, sw.floatEndDates_[i]);
                for (size_t f = 0; f < nF; ++f)
                    gradF[f] -= scale * pS * bS[f] - pE * bE[f];
            }
            if (annuity <= 1e-14)
                return 0.0;
            const double fwdSwap = fltPv / annuity;
            Vector_<> gradS(nF, 0.0);
            for (size_t f = 0; f < nF; ++f)
                gradS[f] = (gradF[f] - fwdSwap * gradA[f]) / annuity;
            const double stdDev = std::sqrt(std::max(0.0, QuadNl(gradS, MemoNomVar(eng, ccyIdx, obsDate, sw.expiryDate_))));
            return sw.notional_ * annuity * BachelierFormula(fwdSwap, sw.strike_, stdDev, sw.isPayer_);
        }

        double EvalEuropeanSwaptionAt(const CrossAssetPathEngine_& eng,
                                      const CrossAssetPathChunk_& chunk,
                                      size_t p,
                                      const Date_& obsDate,
                                      size_t obsSimIdx,
                                      const EuropeanSwaptionSpec_& sw,
                                      PaymentBoundary_ bnd) {
            const size_t ccyIdx = eng.CurrencyIndex(sw.currency_);
            const double scale = FxFactorAt(chunk, ccyIdx, p, obsSimIdx) * (sw.isLong_ ? 1.0 : -1.0);
            if (obsDate < sw.expiryDate_)
                return scale * EvalSwaptionPreExpiry(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw);
            const size_t exIdx = eng.DateIndex(sw.expiryDate_);
            const double exSwap = EvalUnderlyingSwapMtmAt(eng, chunk, ccyIdx, p, sw.expiryDate_, exIdx, sw, PaymentBoundary_::Value_::PrePayment);
            if (exSwap <= 0.0)
                return 0.0;
            if (!sw.physicalSettlement_)
                return (obsDate == sw.expiryDate_ && bnd == PaymentBoundary_::Value_::PrePayment) ? (scale * exSwap) : 0.0;
            return scale * EvalUnderlyingSwapMtmAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw, bnd);
        }

        double ComputeCmsConvexityShift(const CrossAssetPathEngine_& eng,
                                        size_t ccyIdx,
                                        const Date_& obsDate,
                                        const CmsCouponSpec_& c,
                                        double pEnd,
                                        double annuity,
                                        double swapRate,
                                        const Vector_<>& gradA) {
            const auto& bEnd = MemoNomLoading(eng, ccyIdx, c.fixingDate_, c.swapPayDates_.back());
            const auto& bPay = MemoNomLoading(eng, ccyIdx, c.fixingDate_, c.paymentDate_);
            const size_t nF = gradA.size();
            Vector_<> gradS(nF, 0.0), gradLogRatio(nF, 0.0);
            for (size_t f = 0; f < nF; ++f) {
                gradS[f] = (pEnd * bEnd[f] - swapRate * gradA[f]) / annuity;
                gradLogRatio[f] = -bPay[f] - gradA[f] / annuity;
            }
            return BilinearNl(gradS, gradLogRatio, MemoNomVar(eng, ccyIdx, obsDate, c.fixingDate_));
        }

        double ComputeCmsAnnuityAndGrad(const CrossAssetPathEngine_& eng,
                                        const CrossAssetPathChunk_& chunk,
                                        size_t ccyIdx,
                                        size_t p,
                                        const Date_& refD,
                                        size_t refIdx,
                                        const CmsCouponSpec_& c,
                                        Vector_<>* gradA) {
            double annuity = 0.0;
            for (size_t i = 0; i < c.swapPayDates_.size(); ++i) {
                const double w = c.swapAccruals_[i] * EvalNomBondAt(eng, chunk, ccyIdx, p, refD, refIdx, c.swapPayDates_[i]);
                annuity += w;
                const auto& b = MemoNomLoading(eng, ccyIdx, c.fixingDate_, c.swapPayDates_[i]);
                for (size_t f = 0; f < gradA->size(); ++f)
                    (*gradA)[f] -= w * b[f];
            }
            return annuity;
        }

        double EvalCmsCouponAt(const CrossAssetPathEngine_& eng,
                               const CrossAssetPathChunk_& chunk,
                               size_t p,
                               const Date_& obsDate,
                               size_t obsSimIdx,
                               const CmsCouponSpec_& c,
                               PaymentBoundary_ bnd) {
            if (!IsLiveNl(c.paymentDate_, obsDate, bnd))
                return 0.0;
            const size_t ccyIdx = eng.CurrencyIndex(c.currency_);
            const double fxDf = FxFactorAt(chunk, ccyIdx, p, obsSimIdx) * EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, c.paymentDate_);
            if (c.historicalFixing_.has_value())
                return fxDf * c.notional_ * c.payAccrual_ * (c.gearing_ * (*c.historicalFixing_) + c.spread_);
            const Date_ refD = c.fixingDate_ <= obsDate ? c.fixingDate_ : obsDate;
            const size_t refIdx = c.fixingDate_ <= obsDate ? eng.DateIndex(c.fixingDate_) : obsSimIdx;
            const double pStart = EvalNomBondAt(eng, chunk, ccyIdx, p, refD, refIdx, c.fixingDate_);
            const double pEnd = EvalNomBondAt(eng, chunk, ccyIdx, p, refD, refIdx, c.swapPayDates_.back());
            Vector_<> gradA(eng.NominalBondLoading(ccyIdx, eng.Time(c.fixingDate_), eng.Time(c.swapPayDates_.back())).size(), 0.0);
            const double annuity = ComputeCmsAnnuityAndGrad(eng, chunk, ccyIdx, p, refD, refIdx, c, &gradA);
            double swapRate = annuity > 1e-14 ? ((pStart - pEnd) / annuity) : 0.0;
            if (obsDate < c.fixingDate_ && annuity > 1e-14)
                swapRate += ComputeCmsConvexityShift(eng, ccyIdx, obsDate, c, pEnd, annuity, swapRate, gradA);
            return fxDf * c.notional_ * c.payAccrual_ * (c.gearing_ * swapRate + c.spread_);
        }

        double EvalFxOptionAt(const CrossAssetPathEngine_& eng,
                              const CrossAssetPathChunk_& chunk,
                              size_t p,
                              const Date_& obsDate,
                              size_t obsSimIdx,
                              const FxOptionSpec_& opt,
                              PaymentBoundary_ bnd) {
            const Date_ payDate = opt.paymentDate_.IsValid() ? opt.paymentDate_ : opt.expiryDate_;
            if (!IsLiveNl(payDate, obsDate, bnd))
                return 0.0;
            const size_t ccyIdx = eng.CurrencyIndex(opt.foreignCurrency_);
            REQUIRE(ccyIdx > 0, "InvalidFxOption: foreignCurrency must be a foreign currency");
            const size_t fIdx = ccyIdx - 1;
            const double posSign = opt.isLong_ ? 1.0 : -1.0;
            const double dfDom = EvalNomBondAt(eng, chunk, 0, p, obsDate, obsSimIdx, payDate);
            if (obsDate >= opt.expiryDate_) {
                const double sEx = chunk.FxSpot(fIdx, p, eng.DateIndex(opt.expiryDate_));
                return posSign * opt.foreignNotional_ * dfDom * std::max(opt.isCall_ ? (sEx - opt.strike_) : (opt.strike_ - sEx), 0.0);
            }
            const double sObs = chunk.FxSpot(fIdx, p, obsSimIdx);
            const double pDomEx = EvalNomBondAt(eng, chunk, 0, p, obsDate, obsSimIdx, opt.expiryDate_);
            const double pForEx = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, opt.expiryDate_);
            const double fwdFx = sObs * (pForEx / std::max(1e-14, pDomEx));
            const double stdDev = gCrossMemo->FxStdDev(eng, fIdx, obsDate, opt.expiryDate_);
            return posSign * opt.foreignNotional_ * dfDom * BlackFormula(fwdFx, opt.strike_, stdDev, opt.isCall_);
        }

        double EvalEquityForwardAt(const CrossAssetPathEngine_& eng,
                                   const CrossAssetPathChunk_& chunk,
                                   size_t p,
                                   const Date_& obsDate,
                                   size_t obsSimIdx,
                                   const EquityForwardSpec_& fwd,
                                   PaymentBoundary_ bnd) {
            if (!IsLiveNl(fwd.maturityDate_, obsDate, bnd))
                return 0.0;
            const size_t eIdx = eng.EquityIndex(fwd.equityId_);
            const size_t ccyIdx = eng.EquityCurrencyIndex(eIdx);
            const double fx = FxFactorAt(chunk, ccyIdx, p, obsSimIdx);
            const double q = eng.EquitySpec(eIdx).dividendYield_;
            const double tau = std::max(0.0, eng.Time(fwd.maturityDate_) - eng.Time(obsDate));
            const double df = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, fwd.maturityDate_);
            const double spot = chunk.EquitySpot(eIdx, p, obsSimIdx);
            return fx * fwd.notionalUnits_ * (spot * std::exp(-q * tau) - fwd.strike_ * df);
        }

        double EvalEquityOptionAt(const CrossAssetPathEngine_& eng,
                                  const CrossAssetPathChunk_& chunk,
                                  size_t p,
                                  const Date_& obsDate,
                                  size_t obsSimIdx,
                                  const EquityOptionSpec_& opt,
                                  PaymentBoundary_ bnd) {
            const Date_ payDate = opt.paymentDate_.IsValid() ? opt.paymentDate_ : opt.expiryDate_;
            if (!IsLiveNl(payDate, obsDate, bnd))
                return 0.0;
            const size_t eIdx = eng.EquityIndex(opt.equityId_);
            const size_t ccyIdx = eng.EquityCurrencyIndex(eIdx);
            const double fx = FxFactorAt(chunk, ccyIdx, p, obsSimIdx);
            const double posSign = opt.isLong_ ? 1.0 : -1.0;
            const double dfPay = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, payDate);
            if (obsDate >= opt.expiryDate_) {
                const double sEx = chunk.EquitySpot(eIdx, p, eng.DateIndex(opt.expiryDate_));
                return fx * posSign * opt.notionalUnits_ * dfPay * std::max(opt.isCall_ ? (sEx - opt.strike_) : (opt.strike_ - sEx), 0.0);
            }
            const double spot = chunk.EquitySpot(eIdx, p, obsSimIdx);
            const double q = eng.EquitySpec(eIdx).dividendYield_;
            const double tau = eng.Time(opt.expiryDate_) - eng.Time(obsDate);
            const double dfEx = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, opt.expiryDate_);
            const double fwd = spot * std::exp(-q * tau) / std::max(1e-14, dfEx);
            const double stdDev = std::sqrt(eng.EquityIntegratedVariance(eIdx, eng.Time(obsDate), eng.Time(opt.expiryDate_), spot));
            return fx * posSign * opt.notionalUnits_ * dfPay * BlackFormula(fwd, opt.strike_, stdDev, opt.isCall_);
        }

        double EvalYoyPeriodRatio(const CrossAssetPathEngine_& eng,
                                  const CrossAssetPathChunk_& chunk,
                                  size_t kIdx,
                                  size_t ccyIdx,
                                  size_t p,
                                  const Date_& obsDate,
                                  size_t obsSimIdx,
                                  const Date_& t0D,
                                  const Date_& t1D) {
            if (obsDate >= t1D)
                return chunk.CpiLevel(kIdx, p, eng.DateIndex(t1D)) / chunk.CpiLevel(kIdx, p, eng.DateIndex(t0D));
            const double pR1 = EvalRealBondAt(eng, chunk, kIdx, p, obsDate, obsSimIdx, t1D);
            const double pN1 = std::max(1e-14, EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, t1D));
            if (obsDate >= t0D)
                return (chunk.CpiLevel(kIdx, p, obsSimIdx) / chunk.CpiLevel(kIdx, p, eng.DateIndex(t0D))) * (pR1 / pN1);
            const double pR0 = EvalRealBondAt(eng, chunk, kIdx, p, obsDate, obsSimIdx, t0D);
            const double pN0 = std::max(1e-14, EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, t0D));
            return ((pR1 / pN1) / std::max(1e-14, pR0 / pN0)) * gCrossMemo->YoyConvExp(eng, kIdx, obsDate, t0D, t1D);
        }

        double EvalInflationSwapAt(const CrossAssetPathEngine_& eng,
                                   const CrossAssetPathChunk_& chunk,
                                   size_t p,
                                   const Date_& obsDate,
                                   size_t obsSimIdx,
                                   const InflationSwapSpec_& sw,
                                   PaymentBoundary_ bnd) {
            const size_t kIdx = eng.InflationIndex(sw.indexId_);
            const size_t ccyIdx = eng.InflationCurrencyIndex(kIdx);
            const double scale = FxFactorAt(chunk, ccyIdx, p, obsSimIdx) * (sw.receiveInflation_ ? 1.0 : -1.0);
            if (!sw.isYearOnYear_) {
                if (!IsLiveNl(sw.maturityDate_, obsDate, bnd))
                    return 0.0;
                const double pReal = EvalRealBondAt(eng, chunk, kIdx, p, obsDate, obsSimIdx, sw.maturityDate_);
                const double pNom = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.maturityDate_);
                return scale * sw.notional_ *
                       ((chunk.CpiLevel(kIdx, p, obsSimIdx) / sw.baseIndex_) * pReal - std::pow(1.0 + sw.fixedRate_, sw.zcisTenorYears_) * pNom);
            }
            double total = 0.0;
            for (size_t i = 0; i < sw.periodPayDates_.size(); ++i) {
                if (!IsLiveNl(sw.periodPayDates_[i], obsDate, bnd))
                    continue;
                const double dfPay = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, sw.periodPayDates_[i]);
                const double ratio = EvalYoyPeriodRatio(eng, chunk, kIdx, ccyIdx, p, obsDate, obsSimIdx, sw.periodStartDates_[i],
                                                        sw.periodEndDates_[i]);
                const double acc = i < sw.periodAccruals_.size() ? sw.periodAccruals_[i] : 1.0;
                total += sw.notional_ * ((ratio - 1.0) - sw.fixedRate_ * acc) * dfPay;
            }
            return scale * total;
        }

        double EvalCdsTradeAt(const CrossAssetPathEngine_& eng,
                              const CrossAssetPathChunk_& chunk,
                              size_t p,
                              const Date_& obsDate,
                              size_t obsSimIdx,
                              const CdsTradeSpec_& cds,
                              PaymentBoundary_ bnd) {
            const size_t ccyIdx = eng.CurrencyIndex(cds.currency_);
            const double fx = FxFactorAt(chunk, ccyIdx, p, obsSimIdx);
            const double dir = cds.isProtectionBuyer_ ? 1.0 : -1.0;
            const double sObs = std::max(1e-15, cds.referenceSurvival_.Survival(obsDate));
            const double lgd = 1.0 - cds.referenceRecovery_;
            double prot = 0.0, fee = 0.0;
            for (size_t i = 0; i < cds.feeEndDates_.size(); ++i) {
                const Date_ eD = cds.feeEndDates_[i];
                if (!IsLiveNl(eD, obsDate, bnd))
                    continue;
                const Date_ sD = std::max(obsDate, cds.feeStartDates_[i]);
                const double df = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, eD);
                const double sPrev = cds.referenceSurvival_.Survival(sD);
                const double sEnd = cds.referenceSurvival_.Survival(eD);
                prot += lgd * df * std::max(0.0, sPrev - sEnd) / sObs;
                fee += cds.runningSpread_ * cds.feeAccruals_[i] * df * (sEnd / sObs);
            }
            const double weight = cds.weightByReferenceSurvival_ ? sObs : 1.0;
            return fx * dir * cds.notional_ * weight * (prot - fee);
        }

        double EvalTradeLinearAndRatesPart(const CrossAssetPathEngine_& eng,
                                           const CrossAssetPathChunk_& chunk,
                                           size_t p,
                                           const Date_& obsDate,
                                           size_t obsSimIdx,
                                           const CrossAssetXvaTrade_& tr,
                                           PaymentBoundary_ bnd) {
            double v = 0.0;
            for (const auto& [ccy, leg] : tr.currencyLegs_) {
                const size_t ccyIdx = eng.CurrencyIndex(ccy);
                v += FxFactorAt(chunk, ccyIdx, p, obsSimIdx) * EvalLinearCcyLegAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, leg, bnd);
            }
            for (const auto& fx : tr.fxForwards_) {
                if (!IsLiveNl(fx.maturityDate_, obsDate, bnd))
                    continue;
                const size_t ccyIdx = eng.CurrencyIndex(fx.foreignCurrency_);
                const double pDom = EvalNomBondAt(eng, chunk, 0, p, obsDate, obsSimIdx, fx.maturityDate_);
                const double pFor = EvalNomBondAt(eng, chunk, ccyIdx, p, obsDate, obsSimIdx, fx.maturityDate_);
                v += fx.foreignNotional_ * FxFactorAt(chunk, ccyIdx, p, obsSimIdx) * pFor + fx.domesticNotional_ * pDom;
            }
            for (const auto& c : tr.capFloorCoupons_)
                v += EvalCapFloorCouponAt(eng, chunk, p, obsDate, obsSimIdx, c, bnd);
            for (const auto& sw : tr.europeanSwaptions_)
                v += EvalEuropeanSwaptionAt(eng, chunk, p, obsDate, obsSimIdx, sw, bnd);
            for (const auto& cm : tr.cmsCoupons_)
                v += EvalCmsCouponAt(eng, chunk, p, obsDate, obsSimIdx, cm, bnd);
            return v;
        }

        double EvalCrossAssetTradeAt(const CrossAssetPathEngine_& eng,
                                     const CrossAssetPathChunk_& chunk,
                                     size_t p,
                                     const Date_& obsDate,
                                     size_t obsSimIdx,
                                     const CrossAssetXvaTrade_& tr,
                                     PaymentBoundary_ bnd) {
            double v = EvalTradeLinearAndRatesPart(eng, chunk, p, obsDate, obsSimIdx, tr, bnd);
            for (const auto& fo : tr.fxOptions_)
                v += EvalFxOptionAt(eng, chunk, p, obsDate, obsSimIdx, fo, bnd);
            for (const auto& ef : tr.equityForwards_)
                v += EvalEquityForwardAt(eng, chunk, p, obsDate, obsSimIdx, ef, bnd);
            for (const auto& eo : tr.equityOptions_)
                v += EvalEquityOptionAt(eng, chunk, p, obsDate, obsSimIdx, eo, bnd);
            for (const auto& inf : tr.inflationSwaps_)
                v += EvalInflationSwapAt(eng, chunk, p, obsDate, obsSimIdx, inf, bnd);
            for (const auto& cds : tr.cdsTrades_)
                v += EvalCdsTradeAt(eng, chunk, p, obsDate, obsSimIdx, cds, bnd);
            return v;
        }

        void AddDateIfGe(const Date_& d, const Date_& valDate, Vector_<Date_>* out) {
            if (d.IsValid() && d >= valDate)
                out->push_back(d);
        }

        struct CrossDiagAccum_ {
            Vector_<Vector_<>> sumFx_;
            Vector_<Vector_<>> sumEq_;
            Vector_<Vector_<>> sumCpi_;
        };

        void AccumulateCrossChunkDiag(const CrossAssetPathEngine_& eng,
                                      const CrossAssetPathChunk_& chunk,
                                      const Vector_<Date_>& obsDates,
                                      const Vector_<size_t>& obsIdx,
                                      const Vector_<>& domDisc,
                                      CrossDiagAccum_* acc) {
            const size_t nObs = obsDates.size();
            const size_t nFx = eng.NumCurrencies() > 1 ? eng.NumCurrencies() - 1 : 0;
            const size_t nEq = eng.NumEquities(), nInf = eng.NumInflations();
            for (size_t p = 0; p < chunk.pathCount_; ++p) {
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t sIdx = obsIdx[o];
                    const double df = domDisc[p * nObs + o];
                    const double tO = eng.Time(obsDates[o]);
                    for (size_t f = 0; f < nFx; ++f)
                        acc->sumFx_[f][o] += df * chunk.FxSpot(f, p, sIdx) * std::exp(chunk.currencyChunks_[f + 1].LogNumeraire(p, sIdx));
                    for (size_t e = 0; e < nEq; ++e) {
                        const size_t c = eng.EquityCurrencyIndex(e);
                        const double fx = FxFactorAt(chunk, c, p, sIdx);
                        acc->sumEq_[e][o] += df * fx * chunk.EquitySpot(e, p, sIdx) * std::exp(eng.EquitySpec(e).dividendYield_ * tO);
                    }
                    for (size_t k = 0; k < nInf; ++k) {
                        const size_t c = eng.InflationCurrencyIndex(k);
                        const double fx = FxFactorAt(chunk, c, p, sIdx);
                        acc->sumCpi_[k][o] += df * fx * chunk.CpiLevel(k, p, sIdx) * std::exp(chunk.realRateChunks_[k].LogNumeraire(p, sIdx));
                    }
                }
            }
        }

        double ComputeSeriesMaxRelErr(const std::vector<CrossDiagAccum_>& parts,
                                      size_t nObs,
                                      double invN,
                                      double target,
                                      bool relative,
                                      const std::function<double(const CrossDiagAccum_&, size_t)>& readVal) {
            double maxErr = 0.0;
            for (size_t o = 0; o < nObs; ++o) {
                double s = 0.0;
                for (const auto& pt : parts)
                    s += readVal(pt, o);
                const double err = std::abs(s * invN - target);
                maxErr = std::max(maxErr, relative ? (err / target) : err);
            }
            return maxErr;
        }

        void FinalizeCrossDiag(const CrossAssetPathEngine_& eng,
                               const Vector_<Date_>& obsDates,
                               const std::vector<CrossDiagAccum_>& parts,
                               size_t nPaths,
                               CrossAssetDiagnostics_* out) {
            if (out == nullptr)
                return;
            const size_t nObs = obsDates.size(), nFx = eng.NumCurrencies() > 1 ? eng.NumCurrencies() - 1 : 0;
            const double invN = 1.0 / static_cast<double>(nPaths);
            out->observationDates_ = obsDates;
            out->foreignCurrencies_.Resize(nFx);
            out->maxFxMartingaleError_.Resize(nFx);
            for (size_t f = 0; f < nFx; ++f) {
                out->foreignCurrencies_[f] = eng.Currency(f + 1);
                out->maxFxMartingaleError_[f] =
                    ComputeSeriesMaxRelErr(parts, nObs, invN, eng.FxSpot(f), false, [f](const CrossDiagAccum_& pt, size_t o) { return pt.sumFx_[f][o]; });
            }
            out->equityIds_.Resize(eng.NumEquities());
            out->maxEquityMartingaleError_.Resize(eng.NumEquities());
            for (size_t e = 0; e < eng.NumEquities(); ++e) {
                out->equityIds_[e] = eng.EquitySpec(e).equityId_;
                const size_t c = eng.EquityCurrencyIndex(e);
                const double target = eng.EquitySpec(e).spot_ * (c == 0 ? 1.0 : eng.FxSpot(c - 1));
                out->maxEquityMartingaleError_[e] =
                    ComputeSeriesMaxRelErr(parts, nObs, invN, target, true, [e](const CrossDiagAccum_& pt, size_t o) { return pt.sumEq_[e][o]; });
            }
            out->inflationIds_.Resize(eng.NumInflations());
            out->maxCpiMartingaleError_.Resize(eng.NumInflations());
            for (size_t k = 0; k < eng.NumInflations(); ++k) {
                out->inflationIds_[k] = String_("INF_" + std::to_string(k));
                const size_t c = eng.InflationCurrencyIndex(k);
                const double target = eng.InitialCpi(k) * (c == 0 ? 1.0 : eng.FxSpot(c - 1));
                out->maxCpiMartingaleError_[k] =
                    ComputeSeriesMaxRelErr(parts, nObs, invN, target, true, [k](const CrossDiagAccum_& pt, size_t o) { return pt.sumCpi_[k][o]; });
            }
        }

        void CollectOneTradeDates(const CrossAssetXvaTrade_& tr, const Date_& valDate, Vector_<Date_>* dates) {
            for (const auto& [ccy, leg] : tr.currencyLegs_) {
                for (const auto& fl : leg.floatCoupons_)
                    AddDateIfGe(fl.fixingDate_, valDate, dates);
                for (const auto& fr : leg.fras_)
                    AddDateIfGe(fr.fixingDate_, valDate, dates);
            }
            for (const auto& c : tr.capFloorCoupons_)
                AddDateIfGe(c.fixingDate_, valDate, dates);
            for (const auto& sw : tr.europeanSwaptions_) {
                AddDateIfGe(sw.expiryDate_, valDate, dates);
                for (const auto& fd : sw.floatFixDates_)
                    AddDateIfGe(fd, valDate, dates);
            }
        }

        void CollectOneTradeExtraDates(const CrossAssetXvaTrade_& tr, const Date_& valDate, Vector_<Date_>* dates) {
            for (const auto& cm : tr.cmsCoupons_)
                AddDateIfGe(cm.fixingDate_, valDate, dates);
            for (const auto& fo : tr.fxOptions_)
                AddDateIfGe(fo.expiryDate_, valDate, dates);
            for (const auto& eo : tr.equityOptions_)
                AddDateIfGe(eo.expiryDate_, valDate, dates);
            for (const auto& inf : tr.inflationSwaps_) {
                for (const auto& d : inf.periodStartDates_)
                    AddDateIfGe(d, valDate, dates);
                for (const auto& d : inf.periodEndDates_)
                    AddDateIfGe(d, valDate, dates);
            }
        }

        PathwiseCreditWeights_ SliceCrossPwWeights(const PathwiseCreditWeights_& full, size_t start, size_t cnt, size_t nInt) {
            PathwiseCreditWeights_ pw;
            if (!full.counterpartyIntervalProb_.empty()) {
                pw.counterpartyIntervalProb_.Resize(cnt * nInt);
                std::copy_n(full.counterpartyIntervalProb_.begin() + static_cast<ptrdiff_t>(start * nInt), cnt * nInt,
                            pw.counterpartyIntervalProb_.begin());
            }
            if (!full.ownIntervalProb_.empty()) {
                pw.ownIntervalProb_.Resize(cnt * nInt);
                std::copy_n(full.ownIntervalProb_.begin() + static_cast<ptrdiff_t>(start * nInt), cnt * nInt, pw.ownIntervalProb_.begin());
            }
            return pw;
        }

        struct CrossRunCtx_ {
            const CrossAssetPathEngine_& engine_;
            const Vector_<CrossAssetXvaTrade_>& trades_;
            const XvaEvaluationConfig_& config_;
            const Vector_<size_t>& obsIdx_;
            const Vector_<const Vector_<>*>& noFx_;
            const PathwiseCreditWeights_* pathwiseWeights_ = nullptr;
            size_t nInt_ = 0;
            bool collectDiag_ = false;
        };

        void FillCrossChunkMtm(const CrossRunCtx_& ctx, const CrossAssetPathChunk_& chunk, Vector_<>* mtmBuf) {
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const size_t cnt = chunk.pathCount_, nObs = obsDates.size(), nT = ctx.trades_.size();
            mtmBuf->Resize(cnt * nObs * nT);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    for (size_t i = 0; i < nT; ++i)
                        (*mtmBuf)[(p * nObs + o) * nT + i] =
                            EvalCrossAssetTradeAt(ctx.engine_, chunk, p, obsDates[o], ctx.obsIdx_[o], ctx.trades_[i], ctx.config_.paymentBoundary_);
        }

        void RunCrossSubChunk(const CrossRunCtx_& ctx,
                              size_t pStart,
                              size_t cnt,
                              CrossAssetPathChunk_* chunk,
                              Vector_<>* mtmBuf,
                              Vector_<>* discBuf,
                              CrossDiagAccum_* diag,
                              StreamingXvaAggregator_* part) {
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            ctx.engine_.GenerateChunk(pStart, cnt, chunk);
            discBuf->Resize(cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*discBuf)[p * nObs + o] = chunk->currencyChunks_[0].LogNumeraire(p, ctx.obsIdx_[o]);
            BatchNegExp(discBuf->data(), discBuf->data(), cnt * nObs);
            if (ctx.collectDiag_)
                AccumulateCrossChunkDiag(ctx.engine_, *chunk, obsDates, ctx.obsIdx_, *discBuf, diag);
            FillCrossChunkMtm(ctx, *chunk, mtmBuf);
            std::optional<PathwiseCreditWeights_> subPw;
            if (ctx.pathwiseWeights_ != nullptr)
                subPw = SliceCrossPwWeights(*ctx.pathwiseWeights_, pStart, cnt, ctx.nInt_);
            part->ConsumeChunk(cnt, ctx.trades_.size(), *mtmBuf, *mtmBuf, *discBuf, ctx.noFx_, nullptr, nullptr, nullptr, nullptr,
                               subPw.has_value() ? &(*subPw) : nullptr);
        }

        Vector_<NettingSetGrouping_> BuildCrossTradeGroupings(const Vector_<CrossAssetXvaTrade_>& trades, Vector_<String_>* tradeIds) {
            Vector_<XvaTrade_> dummy(trades.size());
            tradeIds->Resize(trades.size());
            for (size_t i = 0; i < trades.size(); ++i) {
                dummy[i].tradeId_ = trades[i].tradeId_;
                dummy[i].nettingSetId_ = trades[i].nettingSetId_;
                (*tradeIds)[i] = trades[i].tradeId_;
            }
            return BuildNettingSetGroupings(dummy);
        }

        void MergeCrossPartials(const std::vector<std::unique_ptr<StreamingXvaAggregator_>>& partials,
                                const std::vector<size_t>& offsets,
                                StreamingXvaAggregator_* master) {
            for (size_t t = 0; t < partials.size(); ++t)
                if (partials[t])
                    master->MergeFrom(*partials[t], offsets[t]);
        }
        void ExecuteCrossTasks(const CrossRunCtx_& ctx,
                               const Vector_<NettingSetGrouping_>& groupings,
                               size_t nPaths,
                               size_t nT,
                               size_t subChunk,
                               size_t taskPaths,
                               std::vector<std::unique_ptr<StreamingXvaAggregator_>>* partials,
                               std::vector<size_t>* taskOffsets,
                               std::vector<CrossDiagAccum_>* diagParts) {
            const size_t nTasks = partials->size();
            const auto runRange = [&](size_t begin, size_t end) {
                CrossMemo_ localMemo;
                gCrossMemo = &localMemo;
                CrossAssetPathChunk_ chunk;
                Vector_<> mtmBuf, discBuf;
                for (size_t t = begin; t < end; ++t) {
                    const size_t tStart = t * taskPaths;
                    if (tStart >= nPaths)
                        continue;
                    const size_t tCount = std::min(taskPaths, nPaths - tStart);
                    (*taskOffsets)[t] = tStart;
                    auto part = std::make_unique<StreamingXvaAggregator_>(ctx.config_, groupings, tCount, nT, Vector_<std::optional<Date_>>{}, nPaths);
                    for (size_t off = 0; off < tCount; off += subChunk)
                        RunCrossSubChunk(ctx, tStart + off, std::min(subChunk, tCount - off), &chunk, &mtmBuf, &discBuf, &(*diagParts)[t],
                                         part.get());
                    (*partials)[t] = std::move(part);
                }
                gCrossMemo = nullptr;
            };
            if (ShouldUseXvaParallel(nTasks))
                ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
            else
                runRange(0, nTasks);
        }
    } // namespace

    Vector_<Date_> CollectRequiredCrossAssetDates(const Vector_<CrossAssetXvaTrade_>& trades,
                                                  const Vector_<Date_>& observationDates,
                                                  const Date_& valuationDate) {
        Vector_<Date_> dates{valuationDate};
        for (const auto& d : observationDates)
            AddDateIfGe(d, valuationDate, &dates);
        for (const auto& tr : trades) {
            CollectOneTradeDates(tr, valuationDate, &dates);
            CollectOneTradeExtraDates(tr, valuationDate, &dates);
        }
        std::sort(dates.begin(), dates.end());
        dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
        return dates;
    }

    PortfolioXvaResult_ EvaluateCrossAssetPortfolioXva(const CrossAssetHybridModel_& model,
                                                       const Vector_<CrossAssetXvaTrade_>& trades,
                                                       const XvaEvaluationConfig_& config,
                                                       CrossAssetDiagnostics_* diagnostics,
                                                       const PathwiseCreditWeights_* pathwiseWeights) {
        config.Validate();
        const auto& obsDates = config.clockGrid_.observationDates_;
        const size_t nPaths = config.simulation_.nPaths_, nObs = obsDates.size(), nT = trades.size();
        const size_t nInt = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
        if (pathwiseWeights != nullptr)
            pathwiseWeights->Validate(nPaths, nInt);
        const CrossAssetPathEngine_ engine(model, CollectRequiredCrossAssetDates(trades, obsDates, config.clockGrid_.valuationDate_),
                                           config.simulation_, config.paymentBoundary_);

        Vector_<String_> tradeIds;
        const auto groupings = BuildCrossTradeGroupings(trades, &tradeIds);
        Vector_<size_t> obsIdx(nObs);
        for (size_t o = 0; o < nObs; ++o)
            obsIdx[o] = engine.DateIndex(obsDates[o]);
        const Vector_<const Vector_<>*> noFx(groupings.size(), nullptr);
        const CrossRunCtx_ ctx{engine, trades, config, obsIdx, noFx, pathwiseWeights, nInt, diagnostics != nullptr};

        const size_t bpp = std::max<size_t>(1, nObs * std::max<size_t>(1, nT)) * sizeof(double);
        const size_t subChunk = std::min(config.simulation_.chunkSize_, std::max<size_t>(64, ((4U * 1024U * 1024U) / bpp) & ~size_t(63)));
        const size_t nTasks = std::max<size_t>(1, std::min<size_t>(ThreadPool_::GetInstance()->NumThreads() * 2, std::max<size_t>(1, nPaths / 128)));
        const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
        std::vector<std::unique_ptr<StreamingXvaAggregator_>> partials(nTasks);
        std::vector<size_t> taskOffsets(nTasks, 0);
        const size_t nFx = engine.NumCurrencies() > 1 ? engine.NumCurrencies() - 1 : 0;
        std::vector<CrossDiagAccum_> diagParts(nTasks,
                                               {Vector_<Vector_<>>(nFx, Vector_<>(nObs, 0.0)),
                                                Vector_<Vector_<>>(engine.NumEquities(), Vector_<>(nObs, 0.0)),
                                                Vector_<Vector_<>>(engine.NumInflations(), Vector_<>(nObs, 0.0))});
        ExecuteCrossTasks(ctx, groupings, nPaths, nT, subChunk, taskPaths, &partials, &taskOffsets, &diagParts);

        StreamingXvaAggregator_ master(config, groupings, nPaths, nT);
        MergeCrossPartials(partials, taskOffsets, &master);
        FinalizeCrossDiag(engine, obsDates, diagParts, nPaths, diagnostics);
        return master.Finalize(engine.Identity(), tradeIds);
    }
} // namespace Dal::Xva
