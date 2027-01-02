#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <numeric>
#include <tuple>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/risk/xva/simmmva.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        using Rec_ = AAD::Jit::RecordNumber_;

        // Map a cashflow time-to-maturity (years) onto linear weights over the 12 ISDA SIMM IR tenor vertices.
        void MapTenorToSimmBuckets(double ttm, const Vector_<>& tenors, size_t* idx0, size_t* idx1, double* w0, double* w1) {
            if (ttm <= tenors.front()) {
                *idx0 = *idx1 = 0;
                *w0 = 1.0;
                *w1 = 0.0;
                return;
            }
            if (ttm >= tenors.back()) {
                *idx0 = *idx1 = tenors.size() - 1;
                *w0 = 1.0;
                *w1 = 0.0;
                return;
            }
            const size_t hi = static_cast<size_t>(std::upper_bound(tenors.begin(), tenors.end(), ttm) - tenors.begin());
            *idx0 = hi - 1;
            *idx1 = hi;
            const double span = tenors[hi] - tenors[hi - 1];
            *w1 = (ttm - tenors[hi - 1]) / span;
            *w0 = 1.0 - *w1;
        }

        double ConcentrationFactor(double absNetSum, double threshold) {
            if (threshold <= 0.0 || absNetSum <= threshold)
                return 1.0;
            return std::sqrt(absNetSum / threshold);
        }

        double ComputeIrBucketCapital(const Vector_<>& ws, const Matrix_<>& corr, double cr) {
            const size_t n = ws.size();
            double sumSq = 0.0;
            for (size_t i = 0; i < n; ++i) {
                sumSq += ws[i] * ws[i];
                for (size_t j = i + 1; j < n; ++j)
                    sumSq += 2.0 * corr(static_cast<int>(i), static_cast<int>(j)) * ws[i] * ws[j];
            }
            return cr * std::sqrt(std::max(0.0, sumSq));
        }

        double AggregateIrSimm(const Vector_<SimmSensitivityEntry_>& entries, const SimmParams_& p) {
            const size_t nT = p.irTenorYears_.size();
            std::map<String_, Vector_<>> byCcy;
            for (const auto& e : entries) {
                if (e.riskClass_ != SimmRiskClass_::InterestRate)
                    continue;
                auto& vec = byCcy[e.bucket_];
                if (vec.empty())
                    vec = Vector_<>(nT, 0.0);
                size_t i0 = 0, i1 = 0;
                double w0 = 0.0, w1 = 0.0;
                MapTenorToSimmBuckets(e.tenorYears_, p.irTenorYears_, &i0, &i1, &w0, &w1);
                vec[i0] += e.amount_ * w0;
                vec[i1] += e.amount_ * w1;
            }
            Vector_<> kB, sB;
            for (const auto& [ccy, raw] : byCcy) {
                double netAbs = 0.0;
                Vector_<> ws(nT, 0.0);
                for (size_t k = 0; k < nT; ++k) {
                    netAbs += raw[k];
                    ws[k] = p.riskWeightScale_ * p.irRiskWeights_[k] * raw[k];
                }
                const double cr = ConcentrationFactor(std::abs(netAbs), p.irConcentrationThreshold_);
                const double kb = ComputeIrBucketCapital(ws, p.irTenorCorr_, cr);
                kB.push_back(kb);
                const double rawSum = std::accumulate(ws.begin(), ws.end(), 0.0) * cr;
                sB.push_back(std::clamp(rawSum, -kb, kb));
            }
            double total = 0.0;
            for (size_t i = 0; i < kB.size(); ++i) {
                total += kB[i] * kB[i];
                for (size_t j = i + 1; j < kB.size(); ++j)
                    total += 2.0 * p.irCrossCcyCorr_ * sB[i] * sB[j];
            }
            return std::sqrt(std::max(0.0, total));
        }

        double AggregateScalarBucketClass(const Vector_<SimmSensitivityEntry_>& entries,
                                          SimmRiskClass_ cls,
                                          double rw,
                                          double crossCorr,
                                          double rwScale) {
            std::map<String_, double> byBucket;
            for (const auto& e : entries)
                if (e.riskClass_ == cls)
                    byBucket[e.bucket_] += e.amount_;
            Vector_<> ws;
            for (const auto& [b, amt] : byBucket)
                ws.push_back(rwScale * rw * amt);
            double total = 0.0;
            for (size_t i = 0; i < ws.size(); ++i) {
                total += ws[i] * ws[i];
                for (size_t j = i + 1; j < ws.size(); ++j)
                    total += 2.0 * crossCorr * ws[i] * ws[j];
            }
            return std::sqrt(std::max(0.0, total));
        }

        // -------------------- Precomputed Forward IR DV01 Plan (Deduplicated Bonds) --------------------

        struct SimmFixedFlow_ {
            size_t bondIdx_ = 0;
            double amount_ = 0.0;
            double ttmYears_ = 0.0;
            size_t b0_ = 0, b1_ = 0;
            double w0_ = 0.0, w1_ = 0.0;
        };

        struct SimmFloatFlow_ {
            size_t payBondIdx_ = 0;
            size_t startBondIdx_ = 0;
            size_t endBondIdx_ = 0;
            double notional_ = 0.0;
            double payAcc_ = 1.0;
            double rateAcc_ = 1.0;
            double spread_ = 0.0;
            double scaleConv_ = 1.0;
            double histVal_ = 0.0;
            bool isHist_ = false;
            bool isFixed_ = false;
            double ttmPay_ = 0.0;
            double ttmStart_ = 0.0;
            double ttmEnd_ = 0.0;
            size_t p0_ = 0, p1_ = 0, s0_ = 0, s1_ = 0, e0_ = 0, e1_ = 0;
            double wp0_ = 0.0, wp1_ = 0.0, ws0_ = 0.0, ws1_ = 0.0, we0_ = 0.0, we1_ = 0.0;
        };

        struct SimmFixBondRef_ {
            size_t fixSimIdx_ = 0;
            PreparedBond_ bond_;
        };

        struct SimmObsDeltaPlan_ {
            Vector_<PreparedBond_> obsBonds_;
            Vector_<SimmFixBondRef_> fixBonds_;
            Vector_<SimmFixedFlow_> fixed_;
            Vector_<SimmFloatFlow_> floats_;
        };

        bool IsLiveSimmFlow(const Date_& payDate, const Date_& obsDate, PaymentBoundary_ bnd) {
            return bnd == PaymentBoundary_::Value_::PrePayment ? (payDate >= obsDate) : (payDate > obsDate);
        }

        size_t InternObsBond(const GsrPathEngine_& eng,
                             const Date_& obsDate,
                             const Date_& matDate,
                             std::map<Date_, size_t>* idxMap,
                             Vector_<PreparedBond_>* outBonds) {
            const auto it = idxMap->find(matDate);
            if (it != idxMap->end())
                return it->second;
            const size_t idx = outBonds->size();
            outBonds->push_back(eng.PrepareBond(obsDate, matDate));
            (*idxMap)[matDate] = idx;
            return idx;
        }

        size_t InternFixBond(const GsrPathEngine_& eng,
                             const Date_& fixDate,
                             const Date_& matDate,
                             std::map<std::pair<Date_, Date_>, size_t>* idxMap,
                             Vector_<SimmFixBondRef_>* outBonds) {
            const auto key = std::make_pair(fixDate, matDate);
            const auto it = idxMap->find(key);
            if (it != idxMap->end())
                return it->second;
            const size_t idx = outBonds->size();
            outBonds->push_back(SimmFixBondRef_{eng.DateIndex(fixDate), eng.PrepareBond(fixDate, matDate)});
            (*idxMap)[key] = idx;
            return idx;
        }

        SimmFloatFlow_ MakeSimmFloatFlow(const GsrPathEngine_& eng,
                                         const Date_& obsDate,
                                         const FloatCouponSpec_& c,
                                         const Vector_<>& tenors,
                                         std::map<Date_, size_t>* obsMap,
                                         std::map<std::pair<Date_, Date_>, size_t>* fixMap,
                                         SimmObsDeltaPlan_* plan) {
            SimmFloatFlow_ f;
            f.payBondIdx_ = InternObsBond(eng, obsDate, c.paymentDate_, obsMap, &plan->obsBonds_);
            f.notional_ = c.notional_;
            f.payAcc_ = c.payAccrual_;
            f.rateAcc_ = c.rateAccrual_;
            f.spread_ = c.spread_;
            f.ttmPay_ = std::max(0.0, eng.Time(c.paymentDate_) - eng.Time(obsDate));
            MapTenorToSimmBuckets(f.ttmPay_, tenors, &f.p0_, &f.p1_, &f.wp0_, &f.wp1_);
            if (c.historicalFixing_.has_value()) {
                f.isHist_ = true;
                f.histVal_ = *c.historicalFixing_;
                return f;
            }
            f.scaleConv_ = eng.ProjectionScale(c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
            if (c.fixingDate_ <= obsDate) {
                f.isFixed_ = true;
                f.startBondIdx_ = InternFixBond(eng, c.fixingDate_, c.accrualStart_, fixMap, &plan->fixBonds_);
                f.endBondIdx_ = InternFixBond(eng, c.fixingDate_, c.accrualEnd_, fixMap, &plan->fixBonds_);
                return f;
            }
            f.startBondIdx_ = InternObsBond(eng, obsDate, c.accrualStart_, obsMap, &plan->obsBonds_);
            f.endBondIdx_ = InternObsBond(eng, obsDate, c.accrualEnd_, obsMap, &plan->obsBonds_);
            f.ttmStart_ = std::max(0.0, eng.Time(c.accrualStart_) - eng.Time(obsDate));
            f.ttmEnd_ = std::max(0.0, eng.Time(c.accrualEnd_) - eng.Time(obsDate));
            MapTenorToSimmBuckets(f.ttmStart_, tenors, &f.s0_, &f.s1_, &f.ws0_, &f.ws1_);
            MapTenorToSimmBuckets(f.ttmEnd_, tenors, &f.e0_, &f.e1_, &f.we0_, &f.we1_);
            return f;
        }

        struct SimmFloatMergeKey_ {
            bool isHist_ = false;
            bool isFixed_ = false;
            size_t payIdx_ = 0;
            size_t startIdx_ = 0;
            size_t endIdx_ = 0;
            double rateAcc_ = 0.0;
            double scaleConv_ = 0.0;
            double histVal_ = 0.0;

            bool operator<(const SimmFloatMergeKey_& o) const noexcept {
                return std::tie(isHist_, isFixed_, payIdx_, startIdx_, endIdx_, rateAcc_, scaleConv_, histVal_) <
                       std::tie(o.isHist_, o.isFixed_, o.payIdx_, o.startIdx_, o.endIdx_, o.rateAcc_, o.scaleConv_, o.histVal_);
            }
        };

        void MergeSimmFloatFlows(Vector_<SimmFloatFlow_>* floats) {
            if (floats->empty())
                return;
            std::map<SimmFloatMergeKey_, size_t> mergedIdx;
            Vector_<SimmFloatFlow_> merged;
            merged.reserve(floats->size());
            for (const auto& f : *floats) {
                const SimmFloatMergeKey_ key{f.isHist_, f.isFixed_, f.payBondIdx_, f.startBondIdx_,
                                             f.endBondIdx_, f.rateAcc_, f.scaleConv_, f.histVal_};
                const auto it = mergedIdx.find(key);
                if (it == mergedIdx.end()) {
                    mergedIdx[key] = merged.size();
                    SimmFloatFlow_ m = f;
                    m.notional_ = f.notional_ * f.payAcc_;
                    m.spread_ = f.notional_ * f.payAcc_ * f.spread_;
                    m.payAcc_ = 1.0;
                    merged.push_back(m);
                } else {
                    auto& dst = merged[it->second];
                    dst.notional_ += f.notional_ * f.payAcc_;
                    dst.spread_ += f.notional_ * f.payAcc_ * f.spread_;
                }
            }
            *floats = std::move(merged);
        }

        Vector_<SimmObsDeltaPlan_> BuildSimmObsPlans(const GsrPathEngine_& eng,
                                                     const Vector_<XvaTrade_>& trades,
                                                     const Vector_<Date_>& obsDates,
                                                     PaymentBoundary_ bnd,
                                                     const Vector_<>& tenors) {
            const size_t nObs = obsDates.size();
            Vector_<SimmObsDeltaPlan_> plans(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                const Date_& d = obsDates[o];
                std::map<Date_, size_t> obsMap;
                std::map<std::pair<Date_, Date_>, size_t> fixMap;
                std::map<Date_, double> netFixedByPay;
                for (const auto& tr : trades) {
                    for (const auto& fc : tr.fixedCoupons_)
                        if (IsLiveSimmFlow(fc.paymentDate_, d, bnd))
                            netFixedByPay[fc.paymentDate_] += fc.amount_;
                    for (const auto& fl : tr.floatCoupons_)
                        if (IsLiveSimmFlow(fl.paymentDate_, d, bnd))
                            plans[o].floats_.push_back(MakeSimmFloatFlow(eng, d, fl, tenors, &obsMap, &fixMap, &plans[o]));
                }
                MergeSimmFloatFlows(&plans[o].floats_);
                for (const auto& [payDate, amt] : netFixedByPay) {
                    SimmFixedFlow_ sf;
                    sf.bondIdx_ = InternObsBond(eng, d, payDate, &obsMap, &plans[o].obsBonds_);
                    sf.amount_ = amt;
                    sf.ttmYears_ = std::max(0.0, eng.Time(payDate) - eng.Time(d));
                    MapTenorToSimmBuckets(sf.ttmYears_, tenors, &sf.b0_, &sf.b1_, &sf.w0_, &sf.w1_);
                    plans[o].fixed_.push_back(sf);
                }
            }
            return plans;
        }

        // Exact analytic forward zero-rate DV01 per 1 bp (1e-4) mapped onto the 12 ISDA SIMM IR tenor buckets.
        // Note: when floats are merged, fl.notional_ holds sum(notional*payAcc) and fl.spread_ holds sum(notional*payAcc*spread).
        void AccumulateAnalyticForwardDv01(const SimmObsDeltaPlan_& plan,
                                           const Vector_<>& obsBondVals,
                                           size_t obsOffset,
                                           const Vector_<>& fixBondVals,
                                           size_t fixOffset,
                                           Vector_<>* bucketDv01) {
            constexpr double BP = 1e-4;
            std::fill(bucketDv01->begin(), bucketDv01->end(), 0.0);
            for (const auto& fc : plan.fixed_) {
                const double dv01 = -fc.ttmYears_ * (fc.amount_ * obsBondVals[obsOffset + fc.bondIdx_]) * BP;
                (*bucketDv01)[fc.b0_] += dv01 * fc.w0_;
                (*bucketDv01)[fc.b1_] += dv01 * fc.w1_;
            }
            for (const auto& fl : plan.floats_) {
                const double dfPay = obsBondVals[obsOffset + fl.payBondIdx_];
                const double effNot = fl.notional_;
                const double effSpd = fl.spread_;
                if (fl.isHist_ || fl.isFixed_) {
                    const double rate =
                        fl.isHist_
                            ? fl.histVal_
                            : (fl.scaleConv_ *
                                   (fixBondVals[fixOffset + fl.startBondIdx_] / fixBondVals[fixOffset + fl.endBondIdx_]) -
                               1.0) /
                                  fl.rateAcc_;
                    const double dv01 = -fl.ttmPay_ * ((effNot * rate + effSpd) * dfPay) * BP;
                    (*bucketDv01)[fl.p0_] += dv01 * fl.wp0_;
                    (*bucketDv01)[fl.p1_] += dv01 * fl.wp1_;
                    continue;
                }
                const double ratio =
                    fl.scaleConv_ * (obsBondVals[obsOffset + fl.startBondIdx_] / obsBondVals[obsOffset + fl.endBondIdx_]);
                const double cpnBase = (effNot * ((ratio - 1.0) / fl.rateAcc_) + effSpd) * dfPay;
                const double payDv01 = -fl.ttmPay_ * cpnBase * BP;
                const double ratioScale = (effNot / fl.rateAcc_) * ratio * dfPay * BP;
                (*bucketDv01)[fl.p0_] += payDv01 * fl.wp0_;
                (*bucketDv01)[fl.p1_] += payDv01 * fl.wp1_;
                (*bucketDv01)[fl.s0_] += (-fl.ttmStart_ * ratioScale) * fl.ws0_;
                (*bucketDv01)[fl.s1_] += (-fl.ttmStart_ * ratioScale) * fl.ws1_;
                (*bucketDv01)[fl.e0_] += (fl.ttmEnd_ * ratioScale) * fl.we0_;
                (*bucketDv01)[fl.e1_] += (fl.ttmEnd_ * ratioScale) * fl.we1_;
            }
        }

        double ComputeFastIrSimmFromDv01(const Vector_<>& dv01, const SimmParams_& params, const Matrix_<>& weightedCorr) {
            const size_t nT = dv01.size();
            double netAbs = 0.0;
            for (size_t i = 0; i < nT; ++i)
                netAbs += dv01[i];
            const double cr = ConcentrationFactor(std::abs(netAbs), params.irConcentrationThreshold_);
            double quad = 0.0;
            for (size_t i = 0; i < nT; ++i) {
                const double di = dv01[i];
                if (di == 0.0)
                    continue;
                quad += weightedCorr(static_cast<int>(i), static_cast<int>(i)) * di * di;
                for (size_t j = i + 1; j < nT; ++j)
                    quad += 2.0 * weightedCorr(static_cast<int>(i), static_cast<int>(j)) * di * dv01[j];
            }
            return cr * std::sqrt(std::max(0.0, quad));
        }

        Matrix_<> BuildWeightedIrCorr(const SimmParams_& p) {
            const int n = static_cast<int>(p.irTenorYears_.size());
            Matrix_<> m(n, n, 0.0);
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j) {
                    const double wi = p.riskWeightScale_ * p.irRiskWeights_[static_cast<size_t>(i)];
                    const double wj = p.riskWeightScale_ * p.irRiskWeights_[static_cast<size_t>(j)];
                    m(i, j) = wi * wj * p.irTenorCorr_(i, j);
                }
            return m;
        }

        // -------------------- AMC Regression Forward Delta Mode --------------------

        double EvalPolyDeriv1D(const Script::ExerciseRegression_& reg, double x) {
            const size_t nC = reg.coefficients_.size();
            if (nC <= 1 || reg.sigma_ <= 1e-15)
                return 0.0;
            const double z = (x - reg.mean_) / reg.sigma_;
            double deriv = 0.0;
            double zPow = 1.0;
            for (size_t k = 1; k < nC; ++k) {
                deriv += static_cast<double>(k) * reg.coefficients_[k] * zPow;
                zPow *= z;
            }
            return deriv / reg.sigma_;
        }

        void FillAmcObsIm(const GsrPathEngine_& eng,
                          const GsrPathChunk_& fullChunk,
                          const Vector_<>& mtmBuf,
                          size_t nPaths,
                          size_t nObs,
                          size_t nT,
                          size_t o,
                          size_t obsSimIdx,
                          double remT,
                          const DynamicSimmMvaConfig_& simmCfg,
                          const Matrix_<>& wCorr,
                          Vector_<>* pathImOut) {
            Vector_<> xCol(nPaths), yCol(nPaths), dv01(simmCfg.simmParams_.irTenorYears_.size(), 0.0);
            Vector_<char> allIn(nPaths, 1);
            for (size_t p = 0; p < nPaths; ++p) {
                xCol[p] = fullChunk.State(p, obsSimIdx)[0];
                double sumMtm = 0.0;
                for (size_t t = 0; t < nT; ++t)
                    sumMtm += mtmBuf[(p * nObs + o) * nT + t];
                yCol[p] = sumMtm;
            }
            const auto reg = Script::SolveExerciseRegression(xCol, yCol, allIn, simmCfg.amcDegree_);
            const double t0 = eng.Time(eng.SimDates()[obsSimIdx]);
            const double bEff = std::max(1e-6, eng.BondLoading(t0, t0 + remT)[0]);
            size_t i0 = 0, i1 = 0;
            double w0 = 0.0, w1 = 0.0;
            MapTenorToSimmBuckets(0.5 * remT, simmCfg.simmParams_.irTenorYears_, &i0, &i1, &w0, &w1);
            for (size_t p = 0; p < nPaths; ++p) {
                const double dVdx = EvalPolyDeriv1D(reg, xCol[p]);
                const double eqDv01 = (dVdx / bEff) * (0.5 * remT) * 1e-4;
                std::fill(dv01.begin(), dv01.end(), 0.0);
                dv01[i0] += eqDv01 * w0;
                dv01[i1] += eqDv01 * w1;
                const double rawIm = ComputeFastIrSimmFromDv01(dv01, simmCfg.simmParams_, wCorr);
                (*pathImOut)[p * nObs + o] = std::max(0.0, rawIm - simmCfg.imThreshold_);
            }
        }

        void ComputeAmcPathwiseIm(const GsrPathEngine_& eng,
                                  const Vector_<XvaTrade_>& trades,
                                  const Vector_<Date_>& obsDates,
                                  const Vector_<size_t>& obsIdx,
                                  const XvaEvaluationConfig_& cfg,
                                  const DynamicSimmMvaConfig_& simmCfg,
                                  const Matrix_<>& wCorr,
                                  Vector_<>* pathImOut,
                                  Vector_<>* pathDfOut) {
            const size_t nPaths = cfg.simulation_.nPaths_, nObs = obsDates.size(), nT = trades.size();
            GsrPathChunk_ fullChunk;
            eng.GenerateChunk(0, nPaths, &fullChunk);
            const LinearRevaluator_ reval(eng, trades, obsDates, cfg.paymentBoundary_);
            Vector_<> mtmBuf;
            reval.EvaluateChunk(fullChunk, &mtmBuf);

            pathDfOut->Resize(nPaths * nObs);
            *pathImOut = Vector_<>(nPaths * nObs, 0.0);
            for (size_t p = 0; p < nPaths; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*pathDfOut)[p * nObs + o] = fullChunk.LogNumeraire(p, obsIdx[o]);
            BatchNegExp(pathDfOut->data(), pathDfOut->data(), nPaths * nObs);

            const double matYears = std::max(0.25, eng.Time(obsDates.back()));
            for (size_t o = 0; o + 1 < nObs; ++o) {
                const double remT = std::max(0.0, matYears - eng.Time(obsDates[o]));
                if (remT > 1e-9)
                    FillAmcObsIm(eng, fullChunk, mtmBuf, nPaths, nObs, nT, o, obsIdx[o], remT, simmCfg, wCorr, pathImOut);
            }
        }

        void EvalChunkBondsForObs(const SimmObsDeltaPlan_& plan,
                                  const GsrPathChunk_& chunk,
                                  size_t cnt,
                                  size_t obsSimIdx,
                                  Vector_<>* obsVals,
                                  Vector_<>* fixVals) {
            const size_t nOB = plan.obsBonds_.size();
            const size_t nFB = plan.fixBonds_.size();
            obsVals->Resize(cnt * nOB);
            fixVals->Resize(cnt * nFB);
            for (size_t p = 0; p < cnt; ++p) {
                const double* xObs = chunk.State(p, obsSimIdx);
                for (size_t b = 0; b < nOB; ++b)
                    (*obsVals)[p * nOB + b] = GsrPathEngine_::EvaluateBond(plan.obsBonds_[b], xObs);
                for (size_t b = 0; b < nFB; ++b)
                    (*fixVals)[p * nFB + b] =
                        GsrPathEngine_::EvaluateBond(plan.fixBonds_[b].bond_, chunk.State(p, plan.fixBonds_[b].fixSimIdx_));
            }
        }

        struct SimmChunkScratch_ {
            GsrPathChunk_ chunk_;
            Vector_<> dv01_;
            Vector_<> dfTmp_;
            Vector_<> obsVals_;
            Vector_<> fixVals_;
        };

        void EvalAnalyticObsPaths(const SimmObsDeltaPlan_& plan,
                                  const GsrPathChunk_& chunk,
                                  size_t cnt,
                                  size_t obsSimIdx,
                                  size_t pStart,
                                  size_t o,
                                  size_t nObs,
                                  const DynamicSimmMvaConfig_& simmCfg,
                                  const Matrix_<>& wCorr,
                                  SimmChunkScratch_* sc,
                                  Vector_<>* pathImOut) {
            const size_t nOB = plan.obsBonds_.size();
            const size_t nFB = plan.fixBonds_.size();
            EvalChunkBondsForObs(plan, chunk, cnt, obsSimIdx, &sc->obsVals_, &sc->fixVals_);
            for (size_t p = 0; p < cnt; ++p) {
                AccumulateAnalyticForwardDv01(plan, sc->obsVals_, p * nOB, sc->fixVals_, p * nFB, &sc->dv01_);
                const double rawIm = ComputeFastIrSimmFromDv01(sc->dv01_, simmCfg.simmParams_, wCorr);
                (*pathImOut)[(pStart + p) * nObs + o] = std::max(0.0, rawIm - simmCfg.imThreshold_);
            }
        }

        void EvalAnalyticChunkRange(const GsrPathEngine_& eng,
                                    const Vector_<SimmObsDeltaPlan_>& plans,
                                    const Vector_<size_t>& obsIdx,
                                    const DynamicSimmMvaConfig_& simmCfg,
                                    const Matrix_<>& wCorr,
                                    size_t pStart,
                                    size_t cnt,
                                    SimmChunkScratch_* sc,
                                    Vector_<>* pathImOut,
                                    Vector_<>* pathDfOut) {
            const size_t nObs = obsIdx.size();
            eng.GenerateChunk(pStart, cnt, &sc->chunk_);
            sc->dfTmp_.Resize(cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    sc->dfTmp_[p * nObs + o] = sc->chunk_.LogNumeraire(p, obsIdx[o]);
            BatchNegExp(sc->dfTmp_.data(), sc->dfTmp_.data(), cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*pathDfOut)[(pStart + p) * nObs + o] = sc->dfTmp_[p * nObs + o];
            for (size_t o = 0; o < nObs; ++o)
                EvalAnalyticObsPaths(plans[o], sc->chunk_, cnt, obsIdx[o], pStart, o, nObs, simmCfg, wCorr, sc, pathImOut);
        }

        void ComputeAnalyticPathwiseIm(const GsrPathEngine_& eng,
                                       const Vector_<XvaTrade_>& trades,
                                       const Vector_<Date_>& obsDates,
                                       const Vector_<size_t>& obsIdx,
                                       const XvaEvaluationConfig_& cfg,
                                       const DynamicSimmMvaConfig_& simmCfg,
                                       const Matrix_<>& wCorr,
                                       Vector_<>* pathImOut,
                                       Vector_<>* pathDfOut) {
            const size_t nPaths = cfg.simulation_.nPaths_, nObs = obsDates.size();
            const size_t nTenors = simmCfg.simmParams_.irTenorYears_.size();
            const auto plans = BuildSimmObsPlans(eng, trades, obsDates, cfg.paymentBoundary_, simmCfg.simmParams_.irTenorYears_);
            pathImOut->Resize(nPaths * nObs);
            pathDfOut->Resize(nPaths * nObs);

            const size_t nTasks = std::max<size_t>(1, std::min<size_t>(ThreadPool_::GetInstance()->NumThreads() * 2, std::max<size_t>(1, nPaths / 128)));
            const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
            const auto runRange = [&](size_t begin, size_t end) {
                SimmChunkScratch_ sc;
                sc.dv01_ = Vector_<>(nTenors, 0.0);
                for (size_t t = begin; t < end; ++t) {
                    const size_t pStart = t * taskPaths;
                    if (pStart < nPaths)
                        EvalAnalyticChunkRange(eng, plans, obsIdx, simmCfg, wCorr, pStart,
                                               std::min(taskPaths, nPaths - pStart), &sc, pathImOut, pathDfOut);
                }
            };
            if (ShouldUseXvaParallel(nTasks))
                ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
            else
                runRange(0, nTasks);
        }

        double ComputeStoppingSurvivalScalar(const XvaEvaluationConfig_& cfg, FundingStoppingRule_ rule, const Date_& d) {
            if (rule == FundingStoppingRule_::Value_::NoDefault)
                return 1.0;
            const double sC = cfg.counterpartyCredit_.has_value() ? cfg.counterpartyCredit_->survivalCurve_.Survival(d) : 1.0;
            const double sB = cfg.ownCredit_.has_value() ? cfg.ownCredit_->survivalCurve_.Survival(d) : 1.0;
            if (rule == FundingStoppingRule_::Value_::CounterpartyDefault)
                return sC;
            if (rule == FundingStoppingRule_::Value_::OwnDefault)
                return sB;
            return sC * sB;
        }

        double SampleQuantileSimm(Vector_<>* vals, double q) {
            if (vals->empty())
                return 0.0;
            const double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(vals->size() - 1);
            const size_t idx = static_cast<size_t>(std::floor(pos));
            std::nth_element(vals->begin(), vals->begin() + static_cast<std::ptrdiff_t>(idx), vals->end());
            return (*vals)[idx];
        }

        DynamicSimmMvaResult_ AggregateDynamicSimmProfiles(const Vector_<Date_>& obsDates,
                                                           const Vector_<>& pathIm,
                                                           const Vector_<>& pathDf,
                                                           size_t nPaths,
                                                           const XvaEvaluationConfig_& config,
                                                           const DynamicSimmMvaConfig_& simmCfg) {
            const size_t nObs = obsDates.size();
            DynamicSimmMvaResult_ res;
            res.signConvention_ = config.signConvention_;
            res.mode_ = simmCfg.mode_;
            res.observationDates_ = obsDates;
            res.expectedPostedImProfile_ = Vector_<>(nObs, 0.0);
            res.expectedReceivedImProfile_ = Vector_<>(nObs, 0.0);
            res.discountedExpectedPostedImProfile_ = Vector_<>(nObs, 0.0);
            res.quantilePostedImProfile_ = Vector_<>(nObs, 0.0);
            const double invN = 1.0 / static_cast<double>(nPaths);
            Vector_<> col(nPaths);
            for (size_t o = 0; o < nObs; ++o) {
                double sumIm = 0.0, sumDiscIm = 0.0;
                for (size_t p = 0; p < nPaths; ++p) {
                    const double im = pathIm[p * nObs + o];
                    col[p] = im;
                    sumIm += im;
                    sumDiscIm += pathDf[p * nObs + o] * im;
                }
                res.expectedPostedImProfile_[o] = sumIm * invN;
                res.expectedReceivedImProfile_[o] = simmCfg.bilateralIm_ ? (sumIm * invN) : 0.0;
                res.discountedExpectedPostedImProfile_[o] = sumDiscIm * invN;
                res.quantilePostedImProfile_[o] = SampleQuantileSimm(&col, simmCfg.imQuantileLevel_);
                res.peakExpectedIm_ = std::max(res.peakExpectedIm_, res.expectedPostedImProfile_[o]);
                res.peakQuantileIm_ = std::max(res.peakQuantileIm_, res.quantilePostedImProfile_[o]);
            }
            res.t0Im_ = nObs > 0 ? res.expectedPostedImProfile_[0] : 0.0;
            const double sign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            const double rho = config.integrationRightWeight_;
            for (size_t k = 1; k < nObs; ++k) {
                const double dt = (obsDates[k] - obsDates[k - 1]) / DAYS_PER_YEAR;
                const double sp = simmCfg.imFundingSpread_.Rate(obsDates[k]);
                const double s0 = ComputeStoppingSurvivalScalar(config, simmCfg.stoppingRule_, obsDates[k - 1]);
                const double s1 = ComputeStoppingSurvivalScalar(config, simmCfg.stoppingRule_, obsDates[k]);
                const double avgIm = (1.0 - rho) * s0 * res.discountedExpectedPostedImProfile_[k - 1] +
                                     rho * s1 * res.discountedExpectedPostedImProfile_[k];
                res.mva_ += sign * sp * dt * avgIm;
            }
            return res;
        }

        template <class ModelDataT_>
        DynamicSimmMvaResult_ EvaluateDynamicSimmMvaImpl(const ModelDataT_& model,
                                                          const Vector_<XvaTrade_>& trades,
                                                          const XvaEvaluationConfig_& config,
                                                          const DynamicSimmMvaConfig_& simmCfg) {
            config.Validate();
            simmCfg.Validate();
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nPaths = config.simulation_.nPaths_, nObs = obsDates.size();
            const GsrPathEngine_ eng(model, CollectRequiredSimulationDates(trades, obsDates, config.clockGrid_.valuationDate_),
                                     config.simulation_, config.paymentBoundary_);
            Vector_<size_t> obsIdx(nObs);
            for (size_t o = 0; o < nObs; ++o)
                obsIdx[o] = eng.DateIndex(obsDates[o]);

            const Matrix_<> wCorr = BuildWeightedIrCorr(simmCfg.simmParams_);
            Vector_<> pathIm, pathDf;
            if (simmCfg.mode_ == DynamicSimmMode_::AnalyticForwardDelta)
                ComputeAnalyticPathwiseIm(eng, trades, obsDates, obsIdx, config, simmCfg, wCorr, &pathIm, &pathDf);
            else
                ComputeAmcPathwiseIm(eng, trades, obsDates, obsIdx, config, simmCfg, wCorr, &pathIm, &pathDf);

            auto res = AggregateDynamicSimmProfiles(obsDates, pathIm, pathDf, nPaths, config, simmCfg);
            if (simmCfg.retainPathwiseIm_)
                res.pathwisePostedIm_ = std::move(pathIm);
            return res;
        }

        // -------------------- Compiled SIMD JIT AAD for Dynamic SIMM MVA Risk --------------------

        template <class T_>
        T_ EvalSpreadAtDateActive(const SpreadCurve_& sc, const Vector_<T_>& rates, const Date_& d) {
            if (rates.empty())
                return T_(0.0);
            for (size_t i = 0; i < sc.pillarDates_.size(); ++i)
                if (d <= sc.pillarDates_[i])
                    return rates[i];
            return rates.back();
        }

        template <class T_>
        T_ EvalSimmMvaRiskExpr(const DynamicSimmMvaResult_& mvaRes,
                               const XvaEvaluationConfig_& cfg,
                               const DynamicSimmMvaConfig_& simmCfg,
                               const Vector_<T_>& spreadRates,
                               const std::optional<Tape::SurvivalCurve_<T_>>& cCurve,
                               const std::optional<Tape::SurvivalCurve_<T_>>& oCurve,
                               const T_& rwScale) {
            const auto& obs = mvaRes.observationDates_;
            const double sign = cfg.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            const double rho = cfg.integrationRightWeight_;
            const double baseScale = std::max(1e-12, simmCfg.simmParams_.riskWeightScale_);
            const T_ scaleRatio = rwScale / T_(baseScale);
            T_ mva(0.0);
            for (size_t k = 1; k < obs.size(); ++k) {
                const double dt = (obs[k] - obs[k - 1]) / DAYS_PER_YEAR;
                const T_ sp = EvalSpreadAtDateActive(simmCfg.imFundingSpread_, spreadRates, obs[k]);
                auto survAt = [&](const Date_& d) -> T_ {
                    if (simmCfg.stoppingRule_ == FundingStoppingRule_::Value_::NoDefault)
                        return T_(1.0);
                    const T_ sC = cCurve ? cCurve->Survival(d) : T_(1.0);
                    const T_ sB = oCurve ? oCurve->Survival(d) : T_(1.0);
                    if (simmCfg.stoppingRule_ == FundingStoppingRule_::Value_::CounterpartyDefault)
                        return sC;
                    if (simmCfg.stoppingRule_ == FundingStoppingRule_::Value_::OwnDefault)
                        return sB;
                    return sC * sB;
                };
                const T_ im0 = scaleRatio * T_(mvaRes.discountedExpectedPostedImProfile_[k - 1]);
                const T_ im1 = scaleRatio * T_(mvaRes.discountedExpectedPostedImProfile_[k]);
                mva += T_(sign * dt) * sp * (T_(1.0 - rho) * survAt(obs[k - 1]) * im0 + T_(rho) * survAt(obs[k]) * im1);
            }
            return mva;
        }

        void CollectMvaRiskInputs(const XvaEvaluationConfig_& cfg,
                                  const DynamicSimmMvaConfig_& simmCfg,
                                  Vector_<>* vals,
                                  Vector_<String_>* labels) {
            for (size_t i = 0; i < simmCfg.imFundingSpread_.rates_.size(); ++i) {
                vals->push_back(simmCfg.imFundingSpread_.rates_[i]);
                labels->push_back("im_funding_spread:" + String_(std::to_string(i)));
            }
            if (cfg.counterpartyCredit_.has_value())
                for (size_t i = 0; i < cfg.counterpartyCredit_->survivalCurve_.Hazards().size(); ++i) {
                    vals->push_back(cfg.counterpartyCredit_->survivalCurve_.Hazards()[i]);
                    labels->push_back("cpty_hazard:" + String_(std::to_string(i)));
                }
            if (cfg.ownCredit_.has_value())
                for (size_t i = 0; i < cfg.ownCredit_->survivalCurve_.Hazards().size(); ++i) {
                    vals->push_back(cfg.ownCredit_->survivalCurve_.Hazards()[i]);
                    labels->push_back("own_hazard:" + String_(std::to_string(i)));
                }
            vals->push_back(simmCfg.simmParams_.riskWeightScale_);
            labels->push_back("simm:risk_weight_scale");
        }

        template <class T_>
        T_ DispatchSimmMvaRisk(const DynamicSimmMvaResult_& mvaRes,
                               const XvaEvaluationConfig_& cfg,
                               const DynamicSimmMvaConfig_& simmCfg,
                               const Vector_<T_>& act) {
            size_t pos = 0;
            const size_t nSp = simmCfg.imFundingSpread_.rates_.size();
            Vector_<T_> sp(act.begin() + static_cast<std::ptrdiff_t>(pos), act.begin() + static_cast<std::ptrdiff_t>(pos + nSp));
            pos += nSp;
            std::optional<Tape::SurvivalCurve_<T_>> cCurve, oCurve;
            if (cfg.counterpartyCredit_.has_value()) {
                const size_t nC = cfg.counterpartyCredit_->survivalCurve_.Hazards().size();
                Vector_<T_> ch(act.begin() + static_cast<std::ptrdiff_t>(pos), act.begin() + static_cast<std::ptrdiff_t>(pos + nC));
                pos += nC;
                cCurve.emplace(cfg.counterpartyCredit_->survivalCurve_.ValuationDate(), cfg.counterpartyCredit_->survivalCurve_.PillarDates(), ch);
            }
            if (cfg.ownCredit_.has_value()) {
                const size_t nO = cfg.ownCredit_->survivalCurve_.Hazards().size();
                Vector_<T_> oh(act.begin() + static_cast<std::ptrdiff_t>(pos), act.begin() + static_cast<std::ptrdiff_t>(pos + nO));
                pos += nO;
                oCurve.emplace(cfg.ownCredit_->survivalCurve_.ValuationDate(), cfg.ownCredit_->survivalCurve_.PillarDates(), oh);
            }
            return EvalSimmMvaRiskExpr(mvaRes, cfg, simmCfg, sp, cCurve, oCurve, act[pos]);
        }

        template <class PackT_>
        void RunSimmJitKernel(const AAD::Jit::Kernel_& kernel, const Vector_<>& vals, DynamicSimmMvaRiskResult_* res) {
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < vals.size(); ++i)
                space[i].fill(vals[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            kernel.ClearSeeds(space.data());
            space[kernel.outputSeeds_[0]][0] = 1.0;
            kernel.ClearAdjoints(space.data());
            kernel.Reverse(space.data());
            res->mva_ = space[kernel.outputs_[0]][0];
            res->mvaSensitivities_.Resize(vals.size());
            for (size_t i = 0; i < vals.size(); ++i)
                res->mvaSensitivities_[i] = space[kernel.primalPacks_ + i][0];
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }
    } // namespace

    // -------------------- Public Definitions --------------------

    SimmParams_ SimmParams_::IsdaV26() {
        SimmParams_ p;
        p.irTenorYears_ = {14.0 / 365.0, 30.0 / 365.0, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 10.0, 15.0, 20.0, 30.0};
        // ISDA SIMM v2.6 regular-volatility currency IR risk weights (bp).
        p.irRiskWeights_ = {104.0, 96.0, 81.0, 72.0, 69.0, 67.0, 64.0, 60.0, 58.0, 62.0, 66.0, 71.0};
        const int n = 12;
        p.irTenorCorr_ = Matrix_<>(n, n, 1.0);
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j) {
                const double ti = p.irTenorYears_[static_cast<size_t>(i)];
                const double tj = p.irTenorYears_[static_cast<size_t>(j)];
                const double c = std::max(0.40, std::exp(-0.03 * std::abs(tj - ti) / std::min(ti, tj)));
                p.irTenorCorr_(i, j) = p.irTenorCorr_(j, i) = c;
            }
        p.crossClassCorr_ = Matrix_<>(5, 5, 0.0);
        for (int i = 0; i < 5; ++i)
            p.crossClassCorr_(i, i) = 1.0;
        // Standard SIMM v2.6 cross-risk-class correlations [IR, FX, EQ, Credit, Inf].
        p.crossClassCorr_(0, 1) = p.crossClassCorr_(1, 0) = 0.18;
        p.crossClassCorr_(0, 2) = p.crossClassCorr_(2, 0) = 0.11;
        p.crossClassCorr_(0, 3) = p.crossClassCorr_(3, 0) = 0.28;
        p.crossClassCorr_(0, 4) = p.crossClassCorr_(4, 0) = 0.33;
        p.crossClassCorr_(1, 2) = p.crossClassCorr_(2, 1) = 0.24;
        p.crossClassCorr_(1, 3) = p.crossClassCorr_(3, 1) = 0.22;
        p.crossClassCorr_(2, 3) = p.crossClassCorr_(3, 2) = 0.63;
        return p;
    }

    void SimmParams_::Validate() const {
        REQUIRE(!irTenorYears_.empty() && irTenorYears_.size() == irRiskWeights_.size(), "InvalidSimmParams: IR tenors and weights mismatch");
        const int n = static_cast<int>(irTenorYears_.size());
        REQUIRE(irTenorCorr_.Rows() == n && irTenorCorr_.Cols() == n, "InvalidSimmParams: IR correlation dimension mismatch");
        REQUIRE(crossClassCorr_.Rows() == 5 && crossClassCorr_.Cols() == 5, "InvalidSimmParams: crossClassCorr must be 5x5");
        REQUIRE(riskWeightScale_ > 0.0, "InvalidSimmParams: riskWeightScale must be positive");
    }

    SimmStaticResult_ ComputeStaticSimmIm(const Vector_<SimmSensitivityEntry_>& sensitivities, const SimmParams_& params) {
        params.Validate();
        SimmStaticResult_ out;
        out.irIm_ = AggregateIrSimm(sensitivities, params);
        out.fxIm_ =
            AggregateScalarBucketClass(sensitivities, SimmRiskClass_::Fx, params.fxRiskWeight_, params.fxCrossCcyCorr_, params.riskWeightScale_);
        out.equityIm_ = AggregateScalarBucketClass(sensitivities, SimmRiskClass_::Equity, params.equityRiskWeight_, params.equityCrossBucketCorr_,
                                                   params.riskWeightScale_);
        out.creditIm_ = AggregateScalarBucketClass(sensitivities, SimmRiskClass_::CreditQualifying, params.creditRiskWeight_,
                                                   params.creditCrossBucketCorr_, params.riskWeightScale_);
        out.inflationIm_ =
            AggregateScalarBucketClass(sensitivities, SimmRiskClass_::Inflation, params.inflationRiskWeight_, 0.33, params.riskWeightScale_);
        const std::array<double, 5> v{out.irIm_, out.fxIm_, out.equityIm_, out.creditIm_, out.inflationIm_};
        double sum = 0.0;
        for (int i = 0; i < 5; ++i) {
            sum += v[static_cast<size_t>(i)] * v[static_cast<size_t>(i)];
            for (int j = i + 1; j < 5; ++j)
                sum += 2.0 * params.crossClassCorr_(i, j) * v[static_cast<size_t>(i)] * v[static_cast<size_t>(j)];
        }
        out.totalIm_ = std::sqrt(std::max(0.0, sum));
        return out;
    }

    void DynamicSimmMvaConfig_::Validate() const {
        simmParams_.Validate();
        imFundingSpread_.Validate();
        REQUIRE(imThreshold_ >= 0.0 && imMta_ >= 0.0, "InvalidDynamicSimmConfig: threshold and MTA must be non-negative");
        REQUIRE(amcDegree_ >= 1 && amcDegree_ <= 3, "InvalidDynamicSimmConfig: amcDegree must be in [1, 3]");
        REQUIRE(imQuantileLevel_ > 0.0 && imQuantileLevel_ <= 1.0, "InvalidDynamicSimmConfig: quantile level must be in (0, 1]");
    }

    DynamicSimmMvaResult_ EvaluateDynamicSimmMva(const GSRModelData_& model,
                                                 const Vector_<XvaTrade_>& trades,
                                                 const XvaEvaluationConfig_& config,
                                                 const DynamicSimmMvaConfig_& simmConfig) {
        return EvaluateDynamicSimmMvaImpl(model, trades, config, simmConfig);
    }

    DynamicSimmMvaResult_ EvaluateDynamicSimmMva(const MultiFactorGSRModelData_& model,
                                                 const Vector_<XvaTrade_>& trades,
                                                 const XvaEvaluationConfig_& config,
                                                 const DynamicSimmMvaConfig_& simmConfig) {
        return EvaluateDynamicSimmMvaImpl(model, trades, config, simmConfig);
    }

    DynamicSimmMvaRiskResult_ ComputeDynamicSimmMvaRisk(const DynamicSimmMvaResult_& mvaResult,
                                                        const XvaEvaluationConfig_& config,
                                                        const DynamicSimmMvaConfig_& simmConfig) {
        config.Validate();
        simmConfig.Validate();
        DynamicSimmMvaRiskResult_ res;
        Vector_<> vals;
        CollectMvaRiskInputs(config, simmConfig, &vals, &res.parameterLabels_);
        if (AAD::Jit::Available() && AAD::CurrentEngine() == "JIT") {
            try {
                const auto t0 = std::chrono::steady_clock::now();
                AAD::Jit::RecordScope_ scope;
                scope.ShareOperations();
                Vector_<Rec_> act(vals.size());
                for (size_t i = 0; i < vals.size(); ++i)
                    act[i] = scope.MarkInput(vals[i]);
                scope.MarkOutput(DispatchSimmMvaRisk(mvaResult, config, simmConfig, act));
                const auto kernel = scope.CompileWide();
                const double cSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (kernel.lanes_ == 8)
                    RunSimmJitKernel<AAD::Jit::Pack512_>(kernel, vals, &res);
                else
                    RunSimmJitKernel<AAD::Jit::Pack_>(kernel, vals, &res);
                res.aadDiagnostics_ = {true, kernel.lanes_, kernel.codeBytes_, cSec, AAD::CurrentEngine(), String_(), 1};
                return res;
            } catch (const AAD::Jit::Unsupported_& e) {
                res.aadDiagnostics_.fallbackReason_ = e.reason_;
            }
        }
        AAD::Clear(*AAD::Tape());
        AAD::NewRecording(*AAD::Tape());
        Vector_<AAD::Number_> act(vals.size());
        for (size_t i = 0; i < vals.size(); ++i) {
            act[i] = AAD::Number_(vals[i]);
            AAD::PutOnTape(act[i]);
        }
        AAD::Number_ out = DispatchSimmMvaRisk(mvaResult, config, simmConfig, act);
        AAD::Adjoint(out) = 1.0;
        AAD::PropagateToStart(*AAD::Tape());
        res.mva_ = AAD::Value(out);
        res.mvaSensitivities_.Resize(vals.size());
        for (size_t i = 0; i < vals.size(); ++i)
            res.mvaSensitivities_[i] = AAD::Adjoint(act[i]);
        res.aadDiagnostics_.aadEngine_ = AAD::CurrentEngine();
        return res;
    }
} // namespace Dal::Xva
