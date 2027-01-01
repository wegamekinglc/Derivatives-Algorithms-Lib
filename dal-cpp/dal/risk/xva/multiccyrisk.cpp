#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/csaaad_internal.hpp>
#include <dal/risk/xva/gsractivemodel_internal.hpp>
#include <dal/risk/xva/multiccy.hpp>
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

        template <class T_> AAD::GSR_<T_> BuildActiveGsrKernel(const Handle_<ModelData_>& model) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(model.get()))
                return AAD::GSR_<T_>(*g1);
            if (const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
                return AAD::GSR_<T_>(*gm);
            THROW("UnsupportedMultiCcyModel: expected GSRModelData_ or MultiFactorGSRModelData_");
        }

        size_t GetCurveDiscParamCount(const Handle_<ModelData_>& model) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(model.get()))
                return g1->curve_->discountLogDF_.size() - 1;
            const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(model.get());
            return gm->curve_->discountLogDF_.size() - 1;
        }

        template <class T_> T_ LookupActPiecewiseRight(const Vector_<Date_>& knots, const Vector_<T_>& vals, const Date_& d) {
            auto it = std::upper_bound(knots.begin(), knots.end(), d);
            if (it == knots.begin())
                return vals.front();
            --it;
            return vals[static_cast<size_t>(it - knots.begin())];
        }

        template <class T_> T_ SafeActiveSqrt(const T_& s) {
            if constexpr (std::is_same_v<T_, Rec_>)
                return AAD::Jit::Select(s > 1e-24, Dal::sqrt(Dal::max(s, Rec_(1e-300))), Rec_(0.0));
            else
                return Value(s) > 1e-24 ? Dal::sqrt(s) : T_(0.0);
        }

        template <class T_> T_ SafeActiveDiv(const T_& num, const T_& diag) {
            if constexpr (std::is_same_v<T_, Rec_>)
                return AAD::Jit::Select(diag > 1e-15, num / AAD::Jit::Select(diag > 1e-15, diag, Rec_(1.0)), Rec_(0.0));
            else
                return Value(diag) > 1e-15 ? T_(num / diag) : T_(0.0);
        }

        template <class T_>
        Matrix_<T_> BuildBridgeCovMatrix(const Vector_<Vector_<T_>>& halfLoadVols,
                                         const Vector_<size_t>& rateOffsets,
                                         const Matrix_<>& jointCorr) {
            const size_t nCcy = halfLoadVols.size();
            Matrix_<T_> cov(static_cast<int>(nCcy), static_cast<int>(nCcy), T_(0.0));
            for (size_t a = 0; a < nCcy; ++a)
                for (size_t b = 0; b <= a; ++b) {
                    T_ sum(0.0);
                    for (size_t i = 0; i < halfLoadVols[a].size(); ++i)
                        for (size_t j = 0; j < halfLoadVols[b].size(); ++j)
                            sum += halfLoadVols[a][i] * halfLoadVols[b][j] *
                                   jointCorr(static_cast<int>(rateOffsets[a] + i), static_cast<int>(rateOffsets[b] + j));
                    cov(static_cast<int>(a), static_cast<int>(b)) = sum * T_(1.0 / 3.0);
                    cov(static_cast<int>(b), static_cast<int>(a)) = cov(static_cast<int>(a), static_cast<int>(b));
                }
            return cov;
        }

        template <class T_>
        Matrix_<T_> ActiveBridgeCholesky(const Vector_<Vector_<T_>>& halfLoadVols,
                                         const Vector_<size_t>& rateOffsets,
                                         const Matrix_<>& jointCorr) {
            const size_t nCcy = halfLoadVols.size();
            const Matrix_<T_> cov = BuildBridgeCovMatrix(halfLoadVols, rateOffsets, jointCorr);
            Matrix_<T_> lower(static_cast<int>(nCcy), static_cast<int>(nCcy), T_(0.0));
            for (size_t i = 0; i < nCcy; ++i)
                for (size_t j = 0; j <= i; ++j) {
                    T_ s = cov(static_cast<int>(i), static_cast<int>(j));
                    for (size_t k = 0; k < j; ++k)
                        s -= lower(static_cast<int>(i), static_cast<int>(k)) * lower(static_cast<int>(j), static_cast<int>(k));
                    lower(static_cast<int>(i), static_cast<int>(j)) =
                        i == j ? SafeActiveSqrt(s) : SafeActiveDiv(s, lower(static_cast<int>(j), static_cast<int>(j)));
                }
            return lower;
        }

        template <class T_> struct ActiveMcStep_ {
            double dt_ = 0.0;
            double sqrtDt_ = 0.0;
            Vector_<Vector_<T_>> loadings_;
            Vector_<Vector_<T_>> stateVols_;
            Vector_<Vector_<T_>> quantoDrifts_;
            Vector_<T_> rateDrifts_;
            Vector_<T_> fxVols_;
            Matrix_<T_> bridgeLower_;
        };

        template <class T_> struct ActiveMcFxFwd_ {
            size_t nsIdx_ = 0;
            size_t foreignIdx_ = 0;
            double foreignNotional_ = 0.0;
            double domesticNotional_ = 0.0;
            ActBond_<T_> forBond_;
            ActBond_<T_> domBond_;
        };

        template <class T_> struct ActiveMcObsPlan_ {
            size_t obsSimIdx_ = 0;
            Vector_<ActObsPlan_<T_>> ccyPlans_;
            Vector_<ActiveMcFxFwd_<T_>> fxFwds_;
        };

        struct McCsaInfo_ {
            bool hasCsa_ = false;
            bool distinctMargin_ = false;
            std::optional<size_t> foreignIdx_;
            CsaTerms_ terms_;
            CsaScheduleMap_ schedule_;
        };

        struct MultiCcyRiskCtx_ {
            const MultiCcyGsrFxModel_& model_;
            const MultiCcyPathEngine_& refEngine_;
            const Vector_<MultiCcyXvaTrade_>& trades_;
            const Vector_<NettingSetGrouping_>& groupings_;
            const Vector_<size_t>& tradeToNs_;
            const Vector_<McCsaInfo_>& csaInfos_;
            const Vector_<>& cvaW_;
            const Vector_<>& dvaW_;
            const FundingObsWeights_& fundingW_;
            const XvaEvaluationConfig_& config_;
            const XvaMarketRiskSettings_& riskSettings_;
            size_t nCcy_ = 0;
            size_t totalEndFactors_ = 0;
            Vector_<size_t> ccyNumFactors_;
            Vector_<size_t> rateOffsets_;
            Vector_<size_t> fxIndices_;
            bool hasCva_ = false;
            bool hasDva_ = false;
            bool hasFva_ = false;
            bool hasColva_ = false;
            size_t nOutputs_ = 0;
            double seedWeight_ = 0.0;
        };

        struct McChunkAcc_ {
            Vector_<> sums_;
            Vector_<Vector_<>> adjs_;
        };

        template <class T_>
        Vector_<ActiveMcStep_<T_>> BuildActiveMcSteps(const MultiCcyRiskCtx_& ctx,
                                                      const Vector_<AAD::GSR_<T_>>& kernels,
                                                      Vector_<ActGsrMemo_<T_>>& memos,
                                                      const Vector_<Vector_<T_>>& fxVolParams) {
            const size_t nSim = ctx.refEngine_.SimDates().size();
            const auto& simTimes = ctx.refEngine_.SimTimes();
            const auto& simDates = ctx.refEngine_.SimDates();
            Vector_<ActiveMcStep_<T_>> steps(nSim);
            for (size_t k = 1; k < nSim; ++k) {
                const double from = simTimes[k - 1];
                const double to = simTimes[k];
                const double dt = to - from;
                const double sqrtDt = std::sqrt(dt);
                ActiveMcStep_<T_> st;
                st.dt_ = dt;
                st.sqrtDt_ = sqrtDt;
                st.loadings_.Resize(ctx.nCcy_);
                st.stateVols_.Resize(ctx.nCcy_);
                st.quantoDrifts_.Resize(ctx.nCcy_);
                st.rateDrifts_.Resize(ctx.nCcy_);
                st.fxVols_.Resize(ctx.nCcy_ - 1);
                Vector_<Vector_<T_>> halfLoadVols(ctx.nCcy_);
                for (size_t m = 0; m + 1 < ctx.nCcy_; ++m)
                    st.fxVols_[m] = LookupActPiecewiseRight(ctx.model_.foreignCurrencies_[m].fxVolKnotDates_, fxVolParams[m], simDates[k - 1]);
                for (size_t c = 0; c < ctx.nCcy_; ++c) {
                    const size_t nf = ctx.ccyNumFactors_[c];
                    st.loadings_[c] = kernels[c].GaussianBondLoading(from, to);
                    const auto g = kernels[c].FactorVolatilities(from);
                    st.stateVols_[c].Resize(nf);
                    halfLoadVols[c].Resize(nf);
                    st.quantoDrifts_[c] = Vector_<T_>(nf, T_(0.0));
                    for (size_t i = 0; i < nf; ++i) {
                        st.stateVols_[c][i] = g[i] * T_(sqrtDt);
                        halfLoadVols[c][i] = T_(0.5) * st.loadings_[c][i] * st.stateVols_[c][i];
                        if (c > 0) {
                            const double rho =
                                ctx.model_.jointCorrelation_(static_cast<int>(ctx.rateOffsets_[c] + i), static_cast<int>(ctx.fxIndices_[c]));
                            st.quantoDrifts_[c][i] = -g[i] * T_(rho * dt) * st.fxVols_[c - 1];
                        }
                    }
                    const T_ halfVar = QuadAct(halfLoadVols[c], kernels[c].FactorCorrelations());
                    st.rateDrifts_[c] = memos[c].LogDf(from) - memos[c].LogDf(to) - DotAct(st.loadings_[c], memos[c].Mean(from)) +
                                        T_(0.5) * QuadAct(st.loadings_[c], memos[c].Var(from)) + T_(2.0 / 3.0) * halfVar;
                }
                st.bridgeLower_ = ActiveBridgeCholesky(halfLoadVols, ctx.rateOffsets_, ctx.model_.jointCorrelation_);
                steps[k] = std::move(st);
            }
            return steps;
        }

        template <class T_>
        void AddActiveMcFxFwdsAtObs(const MultiCcyRiskCtx_& ctx,
                                    const Vector_<AAD::GSR_<T_>>& kernels,
                                    Vector_<ActGsrMemo_<T_>>& memos,
                                    const Date_& obsDate,
                                    PaymentBoundary_ boundary,
                                    ActiveMcObsPlan_<T_>* plan) {
            const Date_ evalDate = ctx.config_.clockGrid_.valuationDate_;
            for (size_t t = 0; t < ctx.trades_.size(); ++t)
                for (const auto& fwd : ctx.trades_[t].fxForwards_) {
                    if (!IsCashflowAlive(fwd.maturityDate_, obsDate, boundary))
                        continue;
                    const size_t fIdx = ctx.refEngine_.CurrencyIndex(fwd.foreignCurrency_) - 1;
                    plan->fxFwds_.push_back({ctx.tradeToNs_[t], fIdx, fwd.foreignNotional_, fwd.domesticNotional_,
                                             PrepareActBond(kernels[fIdx + 1], memos[fIdx + 1], evalDate, obsDate, fwd.maturityDate_),
                                             PrepareActBond(kernels[0], memos[0], evalDate, obsDate, fwd.maturityDate_)});
                }
        }

        template <class T_>
        void BuildActiveMcObsPlans(const MultiCcyRiskCtx_& ctx,
                                   const Vector_<AAD::GSR_<T_>>& kernels,
                                   Vector_<ActGsrMemo_<T_>>& memos,
                                   PaymentBoundary_ boundary,
                                   Vector_<ActiveMcObsPlan_<T_>>* plansOut) {
            const Date_ evalDate = ctx.config_.clockGrid_.valuationDate_;
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const auto dateIdx = [&](const Date_& d) { return ctx.refEngine_.DateIndex(d); };
            plansOut->Resize(obsDates.size());
            for (size_t o = 0; o < obsDates.size(); ++o) {
                auto& plan = (*plansOut)[o];
                plan.obsSimIdx_ = dateIdx(obsDates[o]);
                plan.ccyPlans_.Resize(ctx.nCcy_);
                for (size_t c = 0; c < ctx.nCcy_; ++c) {
                    plan.ccyPlans_[c].obsSimIdx_ = plan.obsSimIdx_;
                    ActFoldBuilder_<T_> fb(kernels[c], memos[c], evalDate, obsDates[o], &plan.ccyPlans_[c]);
                    for (size_t t = 0; t < ctx.trades_.size(); ++t)
                        for (const auto& [ccy, leg] : ctx.trades_[t].currencyLegs_)
                            if (ctx.refEngine_.CurrencyIndex(ccy) == c)
                                AddActTradeToPlan(kernels[c], dateIdx, ctx.refEngine_.SimTimes(), evalDate, obsDates[o], boundary,
                                                  ctx.tradeToNs_[t], leg, &fb);
                    fb.Finalize();
                }
                AddActiveMcFxFwdsAtObs(ctx, kernels, memos, obsDates[o], boundary, &plan);
            }
        }

        template <class T_, class MatT_, class NormAccess_>
        void ApplyLowerTriangularNorm(const MatT_& lower, size_t n, size_t baseSlot, const NormAccess_& normAt, Vector_<T_>* out) {
            for (size_t i = 0; i < n; ++i) {
                T_ s(0.0);
                for (size_t j = 0; j <= i; ++j)
                    s += T_(lower(static_cast<int>(i), static_cast<int>(j))) * normAt(baseSlot + j);
                (*out)[i] = s;
            }
        }

        template <class T_, class NormAccess_>
        void EvolveActiveMcPath(const MultiCcyRiskCtx_& ctx,
                                const Vector_<ActiveMcStep_<T_>>& steps,
                                const Matrix_<>& endCorrLower,
                                const Vector_<T_>& fxSpots,
                                const NormAccess_& normAt,
                                Vector_<Vector_<Vector_<T_>>>* states,
                                Vector_<Vector_<T_>>* logN,
                                Vector_<Vector_<T_>>* logFx) {
            const size_t nSim = ctx.refEngine_.SimDates().size();
            for (size_t m = 0; m + 1 < ctx.nCcy_; ++m)
                (*logFx)[m][0] = Dal::log(fxSpots[m]);
            Vector_<T_> endCorr(ctx.totalEndFactors_, T_(0.0)), brCorr(ctx.nCcy_, T_(0.0)), dLogN(ctx.nCcy_, T_(0.0));
            size_t slot = 0;
            for (size_t k = 1; k < nSim; ++k) {
                const auto& st = steps[k];
                ApplyLowerTriangularNorm(endCorrLower, ctx.totalEndFactors_, slot, normAt, &endCorr);
                ApplyLowerTriangularNorm(st.bridgeLower_, ctx.nCcy_, slot + ctx.totalEndFactors_, normAt, &brCorr);
                slot += ctx.totalEndFactors_ + ctx.nCcy_;
                for (size_t c = 0; c < ctx.nCcy_; ++c) {
                    T_ incLogN = st.rateDrifts_[c] + brCorr[c];
                    for (size_t i = 0; i < ctx.ccyNumFactors_[c]; ++i) {
                        const T_ dx = st.quantoDrifts_[c][i] + st.stateVols_[c][i] * endCorr[ctx.rateOffsets_[c] + i];
                        incLogN += st.loadings_[c][i] * ((*states)[c][k - 1][i] + T_(0.5) * dx);
                        (*states)[c][k][i] = (*states)[c][k - 1][i] + dx;
                    }
                    dLogN[c] = incLogN;
                    (*logN)[c][k] = (*logN)[c][k - 1] + incLogN;
                    if (c > 0) {
                        const T_ sigX = st.fxVols_[c - 1];
                        (*logFx)[c - 1][k] = (*logFx)[c - 1][k - 1] + dLogN[0] - incLogN - T_(0.5 * st.dt_) * sigX * sigX +
                                             sigX * T_(st.sqrtDt_) * endCorr[ctx.fxIndices_[c]];
                    }
                }
            }
        }

        template <class T_>
        void EvalActiveMcObsMtm(const MultiCcyRiskCtx_& ctx,
                                const ActiveMcObsPlan_<T_>& plan,
                                const Vector_<Vector_<Vector_<T_>>>& states,
                                const Vector_<Vector_<T_>>& logN,
                                const Vector_<T_>& fxAtObs,
                                Vector_<T_>* nsMtm) {
            const size_t nNs = ctx.groupings_.size();
            for (auto& v : *nsMtm)
                v = T_(0.0);
            Vector_<T_> ccyMtm(nNs, T_(0.0));
            for (size_t c = 0; c < ctx.nCcy_; ++c) {
                EvalActPlanMtm(plan.ccyPlans_[c], states[c], logN[c], &ccyMtm);
                const T_ fx = c == 0 ? T_(1.0) : fxAtObs[c - 1];
                for (size_t g = 0; g < nNs; ++g)
                    (*nsMtm)[g] += ccyMtm[g] * fx;
            }
            for (const auto& fwd : plan.fxFwds_) {
                const T_ pFor = EvalActBond(fwd.forBond_, states[fwd.foreignIdx_ + 1][plan.obsSimIdx_]);
                const T_ pDom = EvalActBond(fwd.domBond_, states[0][plan.obsSimIdx_]);
                (*nsMtm)[fwd.nsIdx_] += T_(fwd.foreignNotional_) * pFor * fxAtObs[fwd.foreignIdx_] + T_(fwd.domesticNotional_) * pDom;
            }
        }

        template <class T_>
        T_ UpdateMcNsCollateral(const McCsaInfo_& info,
                                size_t o,
                                const T_& closeMtm,
                                const T_& marginMtm,
                                bool hasDistMargin,
                                const Vector_<T_>& fxObs,
                                double csaEps,
                                T_* curBal,
                                Vector_<T_>* settledRow) {
            if (!info.hasCsa_)
                return T_(0.0);
            const T_ csaFx = info.foreignIdx_.has_value() ? fxObs[*info.foreignIdx_] : T_(1.0);
            const T_& mMtm = (hasDistMargin && info.distinctMargin_) ? marginMtm : closeMtm;
            if (info.schedule_.isMarginCallObs_[o]) {
                const T_ mtmInCsa = mMtm / csaFx;
                *curBal = AdvanceCollateralActive<T_>(mtmInCsa, *curBal, info.terms_, info.schedule_.isPostMaturityCall_[o], csaEps);
            }
            (*settledRow)[o] = *curBal;
            const auto effIdx = info.schedule_.effectiveCallObsIndex_[o];
            return (effIdx.has_value() ? (*settledRow)[*effIdx] : T_(info.terms_.initialBalance_)) * csaFx;
        }

        template <class T_> void AddMcWeightedIf(bool enabled, double w, const T_& val, T_* dst) {
            if (enabled && w != 0.0)
                *dst += T_(w) * val;
        }

        template <class T_>
        void AccumulateMcObsExposure(const MultiCcyRiskCtx_& ctx,
                                     size_t o,
                                     const Vector_<T_>& closeMtm,
                                     const Vector_<T_>& marginMtm,
                                     bool hasDistMargin,
                                     const Vector_<T_>& fxObs,
                                     const T_& dfObs,
                                     Vector_<T_>* curBal,
                                     Vector_<Vector_<T_>>* settled,
                                     T_* portPos,
                                     T_* portNeg,
                                     T_* colvaOut) {
            for (size_t g = 0; g < ctx.groupings_.size(); ++g) {
                const T_ effColl = UpdateMcNsCollateral(ctx.csaInfos_[g], o, closeMtm[g], marginMtm[g], hasDistMargin, fxObs,
                                                        ctx.riskSettings_.csaSmoothEpsilon_, &(*curBal)[g], &(*settled)[g]);
                if (ctx.hasColva_ && ctx.csaInfos_[g].hasCsa_)
                    AddMcWeightedIf(true, ctx.fundingW_.colvaObsWeightsByNs_[g][o], T_(dfObs * effColl), colvaOut);
                *portPos += dfObs * SmoothPosPart<T_>(closeMtm[g] - effColl, ctx.riskSettings_.smoothEpsilon_);
                *portNeg += dfObs * SmoothNegPart<T_>(closeMtm[g] - effColl, ctx.riskSettings_.smoothEpsilon_);
            }
        }

        template <class T_>
        void AccumulateMcWeightedObs(const MultiCcyRiskCtx_& ctx,
                                     size_t o,
                                     const T_& portPos,
                                     const T_& portNeg,
                                     T_* cvaOut,
                                     T_* dvaOut,
                                     T_* fvaOut) {
            AddMcWeightedIf(ctx.hasCva_, ctx.cvaW_[o], portPos, cvaOut);
            AddMcWeightedIf(ctx.hasDva_, ctx.dvaW_[o], portNeg, dvaOut);
            if (ctx.hasFva_) {
                AddMcWeightedIf(true, ctx.fundingW_.fcaObsWeights_[o], portPos, fvaOut);
                AddMcWeightedIf(true, ctx.fundingW_.fbaObsWeights_[o], T_(-portNeg), fvaOut);
            }
        }

        template <class T_>
        void AccumulateActiveMcOutputs(const MultiCcyRiskCtx_& ctx,
                                       const Vector_<ActiveMcObsPlan_<T_>>& closePlans,
                                       const Vector_<ActiveMcObsPlan_<T_>>& marginPlans,
                                       bool hasDistMargin,
                                       const Vector_<Vector_<Vector_<T_>>>& states,
                                       const Vector_<Vector_<T_>>& logN,
                                       const Vector_<Vector_<T_>>& logFx,
                                       T_* cvaOut,
                                       T_* dvaOut,
                                       T_* fvaOut,
                                       T_* colvaOut) {
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            const size_t nNs = ctx.groupings_.size();
            Vector_<T_> closeMtm(nNs, T_(0.0)), marginMtm(nNs, T_(0.0)), fxObs(ctx.nCcy_ - 1, T_(1.0)), curBal(nNs, T_(0.0));
            Vector_<Vector_<T_>> settled(nNs, Vector_<T_>(nObs, T_(0.0)));
            for (size_t g = 0; g < nNs; ++g)
                if (ctx.csaInfos_[g].hasCsa_)
                    curBal[g] = T_(ctx.csaInfos_[g].terms_.initialBalance_);
            for (size_t o = 0; o < nObs; ++o) {
                const size_t simIdx = closePlans[o].obsSimIdx_;
                for (size_t m = 0; m + 1 < ctx.nCcy_; ++m)
                    fxObs[m] = Dal::exp(logFx[m][simIdx]);
                EvalActiveMcObsMtm(ctx, closePlans[o], states, logN, fxObs, &closeMtm);
                if (hasDistMargin)
                    EvalActiveMcObsMtm(ctx, marginPlans[o], states, logN, fxObs, &marginMtm);
                const T_ dfObs = Dal::exp(-logN[0][simIdx]);
                T_ portPos(0.0), portNeg(0.0);
                AccumulateMcObsExposure(ctx, o, closeMtm, marginMtm, hasDistMargin, fxObs, dfObs, &curBal, &settled, &portPos, &portNeg, colvaOut);
                AccumulateMcWeightedObs(ctx, o, portPos, portNeg, cvaOut, dvaOut, fvaOut);
            }
        }

        void MarkMcRateInputsRec(const MultiCcyRiskCtx_& ctx,
                                 AAD::Jit::RecordScope_* scope,
                                 Vector_<AAD::GSR_<Rec_>>* kernels,
                                 Vector_<>* paramValues,
                                 Vector_<String_>* labels) {
            for (size_t c = 0; c < ctx.nCcy_; ++c) {
                const String_ pfx = c == 0 ? String_("dom:") : ("for:" + ctx.model_.foreignCurrencies_[c - 1].currency_ + ":");
                const auto kLabels = (*kernels)[c].ParameterLabels();
                const auto& kParams = (*kernels)[c].Parameters();
                const size_t nDisc = c > 0 ? GetCurveDiscParamCount(ctx.model_.foreignCurrencies_[c - 1].ratesModel_) : 0;
                const bool hasBasis = c > 0 && !ctx.model_.foreignCurrencies_[c - 1].xccyBasisLogDf_.empty();
                for (size_t i = 0; i < kParams.size(); ++i) {
                    const double v = kParams[i]->PrimalValue();
                    paramValues->push_back(v);
                    labels->push_back(pfx + kLabels[i]);
                    const Rec_ rawParam = scope->MarkInput(v);
                    if (hasBasis && i < nDisc) {
                        const double bv = ctx.model_.foreignCurrencies_[c - 1].xccyBasisLogDf_[1 + i];
                        paramValues->push_back(bv);
                        labels->push_back("xccy_basis:" + ctx.model_.foreignCurrencies_[c - 1].currency_ + ":log_df:" +
                                          String_(std::to_string(1 + i)));
                        *kParams[i] = rawParam - scope->MarkInput(bv);
                    } else {
                        *kParams[i] = rawParam;
                    }
                }
                (*kernels)[c].ResetAnchorsForRecording();
            }
        }

        void MarkMcFxInputsRec(const MultiCcyRiskCtx_& ctx,
                               AAD::Jit::RecordScope_* scope,
                               Vector_<>* paramValues,
                               Vector_<String_>* labels,
                               Vector_<Rec_>* fxSpots,
                               Vector_<Vector_<Rec_>>* fxVols) {
            fxSpots->Resize(ctx.nCcy_ - 1);
            fxVols->Resize(ctx.nCcy_ - 1);
            for (size_t m = 0; m + 1 < ctx.nCcy_; ++m) {
                const auto& fc = ctx.model_.foreignCurrencies_[m];
                paramValues->push_back(fc.fxSpot_);
                labels->push_back("fx:" + fc.currency_ + ":spot");
                (*fxSpots)[m] = scope->MarkInput(fc.fxSpot_);
                (*fxVols)[m].Resize(fc.fxVolValues_.size());
                for (size_t k = 0; k < fc.fxVolValues_.size(); ++k) {
                    paramValues->push_back(fc.fxVolValues_[k]);
                    labels->push_back("fx:" + fc.currency_ + ":vol:" + String_(std::to_string(k)));
                    (*fxVols)[m][k] = scope->MarkInput(fc.fxVolValues_[k]);
                }
            }
        }

        void MarkMcOutputsRec(const MultiCcyRiskCtx_& ctx,
                              const Rec_& cvaOut,
                              const Rec_& dvaOut,
                              const Rec_& fvaOut,
                              const Rec_& colvaOut,
                              AAD::Jit::RecordScope_* scope) {
            if (ctx.hasCva_)
                scope->MarkOutput(cvaOut);
            if (ctx.hasDva_)
                scope->MarkOutput(dvaOut);
            if (ctx.hasFva_)
                scope->MarkOutput(fvaOut);
            if (ctx.hasColva_)
                scope->MarkOutput(colvaOut);
        }

        AAD::Jit::Kernel_ CompileMultiCcyKernel(const MultiCcyRiskCtx_& ctx, Vector_<>* paramValues, Vector_<String_>* labels) {
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            paramValues->clear();
            labels->clear();

            Vector_<AAD::GSR_<Rec_>> kernels;
            kernels.reserve(ctx.nCcy_);
            kernels.push_back(BuildActiveGsrKernel<Rec_>(ctx.model_.domesticModel_));
            for (const auto& fc : ctx.model_.foreignCurrencies_)
                kernels.push_back(BuildActiveGsrKernel<Rec_>(fc.ratesModel_));
            MarkMcRateInputsRec(ctx, &scope, &kernels, paramValues, labels);
            Vector_<Rec_> fxSpots;
            Vector_<Vector_<Rec_>> fxVols;
            MarkMcFxInputsRec(ctx, &scope, paramValues, labels, &fxSpots, &fxVols);

            Vector_<ActGsrMemo_<Rec_>> memos;
            memos.reserve(ctx.nCcy_);
            for (size_t c = 0; c < ctx.nCcy_; ++c)
                memos.emplace_back(kernels[c]);
            const auto steps = BuildActiveMcSteps(ctx, kernels, memos, fxVols);
            Vector_<ActiveMcObsPlan_<Rec_>> closePlans, marginPlans;
            BuildActiveMcObsPlans(ctx, kernels, memos, ctx.config_.paymentBoundary_, &closePlans);
            const bool hasDistMargin =
                std::any_of(ctx.csaInfos_.begin(), ctx.csaInfos_.end(), [](const McCsaInfo_& i) { return i.distinctMargin_; });
            if (hasDistMargin)
                BuildActiveMcObsPlans(ctx, kernels, memos, PaymentBoundary_::Value_::PostPayment, &marginPlans);

            const size_t dim = ctx.refEngine_.SimDim();
            Vector_<Rec_> zVars;
            zVars.reserve(dim);
            for (size_t d = 0; d < dim; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const size_t nSim = ctx.refEngine_.SimDates().size();
            Vector_<Vector_<Vector_<Rec_>>> states(ctx.nCcy_);
            for (size_t c = 0; c < ctx.nCcy_; ++c)
                states[c] = Vector_<Vector_<Rec_>>(nSim, Vector_<Rec_>(ctx.ccyNumFactors_[c], Rec_(0.0)));
            Vector_<Vector_<Rec_>> logN(ctx.nCcy_, Vector_<Rec_>(nSim, Rec_(0.0)));
            Vector_<Vector_<Rec_>> logFx(ctx.nCcy_ - 1, Vector_<Rec_>(nSim, Rec_(0.0)));
            EvolveActiveMcPath(ctx, steps, AAD::CovarianceFactor(ctx.model_.jointCorrelation_), fxSpots,
                               [&](size_t idx) -> const Rec_& { return zVars[idx]; }, &states, &logN, &logFx);

            Rec_ cvaOut(0.0), dvaOut(0.0), fvaOut(0.0), colvaOut(0.0);
            AccumulateActiveMcOutputs(ctx, closePlans, marginPlans, hasDistMargin, states, logN, logFx, &cvaOut, &dvaOut, &fvaOut, &colvaOut);
            MarkMcOutputsRec(ctx, cvaOut, dvaOut, fvaOut, colvaOut, &scope);
            return AAD::Jit::CompileWide(scope.BuildGraph(), dim > 0 ? AAD::Jit::EntryProfile_::AAD_BATCH : AAD::Jit::EntryProfile_::ALL);
        }

        template <class PackT_>
        bool RunMcOutputBatches(const AAD::Jit::Kernel_& kernel,
                                const MultiCcyRiskCtx_& ctx,
                                size_t nParams,
                                size_t fullPacks,
                                size_t remPaths,
                                const std::vector<PackT_>& tile,
                                const std::vector<PackT_>& tailTile,
                                std::vector<PackT_>* space,
                                McChunkAcc_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            for (size_t oi = 0; oi < ctx.nOutputs_; ++oi) {
                if (fullPacks > 0 &&
                    !RunBatchSliceGeneric(kernel, oi, nParams, fullPacks, LANES, ctx.nOutputs_, tile.data(), space, &out->sums_[oi], &out->adjs_[oi]))
                    return false;
                if (remPaths > 0 &&
                    !RunBatchSliceGeneric(kernel, oi, nParams, 1, remPaths, ctx.nOutputs_, tailTile.data(), space, &out->sums_[oi], &out->adjs_[oi]))
                    return false;
            }
            return true;
        }

        template <class PackT_>
        bool ExecuteMultiCcyChunk(const AAD::Jit::Kernel_& kernel,
                                  const MultiCcyRiskCtx_& ctx,
                                  const Vector_<>& paramValues,
                                  size_t pathStart,
                                  size_t pathCount,
                                  McChunkAcc_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramValues.size();
            const size_t dim = ctx.refEngine_.SimDim();
            out->sums_ = Vector_<>(ctx.nOutputs_, 0.0);
            out->adjs_ = Vector_<Vector_<>>(ctx.nOutputs_, Vector_<>(nParams, 0.0));
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < nParams; ++i)
                space[i].fill(paramValues[i]);
            kernel.Prepare(space.data());

            auto gen = CreateGsrRiskGenerator(ctx.config_.simulation_, dim, ctx.config_.simulation_.pathOffset_ + pathStart);
            Vector_<> draw(dim);
            const size_t fullPacks = pathCount / LANES;
            const size_t remPaths = pathCount % LANES;
            std::vector<PackT_> tile(fullPacks * dim);
            FillSimdNormalsTile(gen.get(), dim, fullPacks, &draw, &tile);
            std::vector<PackT_> tailTile(remPaths > 0 ? dim : 0);
            if (remPaths > 0)
                FillMaskedTailGeneric(gen.get(), dim, remPaths, &draw, tailTile.data());
            return RunMcOutputBatches(kernel, ctx, nParams, fullPacks, remPaths, tile, tailTile, &space, out);
        }

        void AssignMcOutputsAndTotal(const MultiCcyRiskCtx_& ctx,
                                     Vector_<>* sums,
                                     Vector_<Vector_<>>* adjs,
                                     size_t nParams,
                                     XvaMarketRiskResult_* res) {
            size_t idx = 0;
            auto take = [&](bool en, double* valOut, Vector_<>* sensOut) {
                if (!en)
                    return;
                *valOut = (*sums)[idx];
                *sensOut = std::move((*adjs)[idx++]);
            };
            take(ctx.hasCva_, &res->cva_, &res->cvaSensitivities_);
            take(ctx.hasDva_, &res->dva_, &res->dvaSensitivities_);
            take(ctx.hasFva_, &res->fva_, &res->fvaSensitivities_);
            take(ctx.hasColva_, &res->colva_, &res->colvaSensitivities_);
            const double valSign = ctx.config_.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? 1.0 : -1.0;
            res->totalXvaValueImpact_ = valSign * (res->cva_ + res->dva_ + res->fva_ + res->colva_);
            res->totalXvaSensitivities_ = Vector_<>(nParams, 0.0);
            const Vector_<>* parts[4] = {&res->cvaSensitivities_, &res->dvaSensitivities_, &res->fvaSensitivities_, &res->colvaSensitivities_};
            for (const Vector_<>* v : parts)
                for (size_t i = 0; i < v->size(); ++i)
                    res->totalXvaSensitivities_[i] += valSign * (*v)[i];
        }

        void UnpackMcResult(const MultiCcyRiskCtx_& ctx,
                            const std::vector<McChunkAcc_>& chunks,
                            const Vector_<String_>& labels,
                            XvaMarketRiskResult_* res) {
            const size_t nParams = labels.size();
            Vector_<> sums(ctx.nOutputs_, 0.0);
            Vector_<Vector_<>> adjs(ctx.nOutputs_, Vector_<>(nParams, 0.0));
            for (const auto& c : chunks)
                for (size_t oi = 0; oi < ctx.nOutputs_; ++oi) {
                    sums[oi] += c.sums_[oi];
                    for (size_t i = 0; i < nParams; ++i)
                        adjs[oi][i] += c.adjs_[oi][i];
                }
            for (size_t oi = 0; oi < ctx.nOutputs_; ++oi) {
                sums[oi] *= ctx.seedWeight_;
                for (double& v : adjs[oi])
                    v *= ctx.seedWeight_;
            }
            res->parameterLabels_ = labels;
            AssignMcOutputsAndTotal(ctx, &sums, &adjs, nParams, res);
        }

        template <class PackT_>
        bool ExecuteMultiCcyTyped(const AAD::Jit::Kernel_& kernel,
                                  const MultiCcyRiskCtx_& ctx,
                                  const Vector_<>& paramValues,
                                  const Vector_<String_>& labels,
                                  XvaMarketRiskResult_* res) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nPaths = ctx.config_.simulation_.nPaths_;
            const auto [chunkPaths, nChunks] = PlanParallelAadChunks(nPaths, LANES);
            std::vector<McChunkAcc_> chunks(nChunks);
            std::vector<uint8_t> okFlags(nChunks, 0);
            const auto runRange = [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t start = c * chunkPaths;
                    okFlags[c] = ExecuteMultiCcyChunk<PackT_>(kernel, ctx, paramValues, start, std::min(chunkPaths, nPaths - start), &chunks[c]) ? 1 : 0;
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            if (std::any_of(okFlags.begin(), okFlags.end(), [](uint8_t ok) { return !ok; }))
                return false;
            UnpackMcResult(ctx, chunks, labels, res);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        struct BasisBind_ {
            Number_* target_ = nullptr;
            size_t rawIdx_ = 0;
            size_t basisIdx_ = 0;
        };

        struct McTapeInputs_ {
            Vector_<AAD::GSR_<Number_>> kernels_;
            Vector_<Number_> rawDiscStorage_, basisStorage_, fxSpots_;
            Vector_<Vector_<Number_>> fxVols_;
            Vector_<BasisBind_> basisBinds_;
            Vector_<Number_*> allParams_;
            Vector_<String_> labels_;
        };

        void PutSingleCcyRateParamsOnTape(const MultiCcyRiskCtx_& ctx, size_t c, McTapeInputs_* in) {
            const String_ pfx = c == 0 ? String_("dom:") : ("for:" + ctx.model_.foreignCurrencies_[c - 1].currency_ + ":");
            const auto kLabels = in->kernels_[c].ParameterLabels();
            const auto& kParams = in->kernels_[c].Parameters();
            const size_t nDisc = c > 0 ? GetCurveDiscParamCount(ctx.model_.foreignCurrencies_[c - 1].ratesModel_) : 0;
            const bool hasBasis = c > 0 && !ctx.model_.foreignCurrencies_[c - 1].xccyBasisLogDf_.empty();
            for (size_t i = 0; i < kParams.size(); ++i) {
                if (hasBasis && i < nDisc) {
                    in->rawDiscStorage_.push_back(Number_(Value(*kParams[i])));
                    PutOnTape(in->rawDiscStorage_.back());
                    in->allParams_.push_back(&in->rawDiscStorage_.back());
                    in->labels_.push_back(pfx + kLabels[i]);
                    in->basisStorage_.push_back(Number_(ctx.model_.foreignCurrencies_[c - 1].xccyBasisLogDf_[1 + i]));
                    PutOnTape(in->basisStorage_.back());
                    in->allParams_.push_back(&in->basisStorage_.back());
                    in->labels_.push_back("xccy_basis:" + ctx.model_.foreignCurrencies_[c - 1].currency_ + ":log_df:" +
                                          String_(std::to_string(1 + i)));
                    in->basisBinds_.push_back({kParams[i], in->rawDiscStorage_.size() - 1, in->basisStorage_.size() - 1});
                } else {
                    PutOnTape(*kParams[i]);
                    in->allParams_.push_back(kParams[i]);
                    in->labels_.push_back(pfx + kLabels[i]);
                }
            }
        }

        void PutMcRateParamsOnTape(const MultiCcyRiskCtx_& ctx, McTapeInputs_* in) {
            in->kernels_.reserve(ctx.nCcy_);
            in->kernels_.push_back(BuildActiveGsrKernel<Number_>(ctx.model_.domesticModel_));
            for (const auto& fc : ctx.model_.foreignCurrencies_)
                in->kernels_.push_back(BuildActiveGsrKernel<Number_>(fc.ratesModel_));
            in->rawDiscStorage_.reserve(64);
            in->basisStorage_.reserve(64);
            for (size_t c = 0; c < ctx.nCcy_; ++c)
                PutSingleCcyRateParamsOnTape(ctx, c, in);
        }

        void PutMcFxParamsOnTape(const MultiCcyRiskCtx_& ctx, McTapeInputs_* in) {
            in->fxSpots_.Resize(ctx.nCcy_ - 1);
            in->fxVols_.Resize(ctx.nCcy_ - 1);
            for (size_t m = 0; m + 1 < ctx.nCcy_; ++m) {
                const auto& fc = ctx.model_.foreignCurrencies_[m];
                in->fxSpots_[m] = Number_(fc.fxSpot_);
                PutOnTape(in->fxSpots_[m]);
                in->allParams_.push_back(&in->fxSpots_[m]);
                in->labels_.push_back("fx:" + fc.currency_ + ":spot");
                in->fxVols_[m].Resize(fc.fxVolValues_.size());
                for (size_t k = 0; k < fc.fxVolValues_.size(); ++k) {
                    in->fxVols_[m][k] = Number_(fc.fxVolValues_[k]);
                    PutOnTape(in->fxVols_[m][k]);
                    in->allParams_.push_back(&in->fxVols_[m][k]);
                    in->labels_.push_back("fx:" + fc.currency_ + ":vol:" + String_(std::to_string(k)));
                }
            }
        }

        Number_ SelectMcTapeOutput(const MultiCcyRiskCtx_& ctx,
                                   size_t oi,
                                   const Number_& cvaOut,
                                   const Number_& dvaOut,
                                   const Number_& fvaOut,
                                   const Number_& colvaOut) {
            Vector_<Number_> outs;
            if (ctx.hasCva_)
                outs.push_back(cvaOut);
            if (ctx.hasDva_)
                outs.push_back(dvaOut);
            if (ctx.hasFva_)
                outs.push_back(fvaOut);
            if (ctx.hasColva_)
                outs.push_back(colvaOut);
            return outs[oi];
        }

        void RunMcTapePathsLoop(const MultiCcyRiskCtx_& ctx,
                                const Vector_<ActiveMcStep_<Number_>>& steps,
                                const Vector_<ActiveMcObsPlan_<Number_>>& closePlans,
                                const Vector_<ActiveMcObsPlan_<Number_>>& marginPlans,
                                const Matrix_<>& endCorrLower,
                                const Vector_<Number_>& fxSpots,
                                bool hasDistMargin,
                                size_t oi,
                                double* sumOut) {
            const size_t dim = ctx.refEngine_.SimDim();
            const size_t nSim = ctx.refEngine_.SimDates().size();
            auto gen = dim > 0 ? CreateGsrRiskGenerator(ctx.config_.simulation_, dim, ctx.config_.simulation_.pathOffset_) : nullptr;
            Vector_<> normals(dim, 0.0);
            Vector_<Vector_<Vector_<Number_>>> states(ctx.nCcy_);
            for (size_t c = 0; c < ctx.nCcy_; ++c)
                states[c] = Vector_<Vector_<Number_>>(nSim, Vector_<Number_>(ctx.ccyNumFactors_[c], Number_(0.0)));
            Vector_<Vector_<Number_>> logN(ctx.nCcy_, Vector_<Number_>(nSim, Number_(0.0)));
            Vector_<Vector_<Number_>> logFx(ctx.nCcy_ - 1, Vector_<Number_>(nSim, Number_(0.0)));
            for (size_t p = 0; p < ctx.config_.simulation_.nPaths_; ++p) {
                if (gen)
                    gen->FillNormal(&normals);
                for (size_t c = 0; c < ctx.nCcy_; ++c) {
                    std::fill(states[c][0].begin(), states[c][0].end(), Number_(0.0));
                    logN[c][0] = Number_(0.0);
                }
                EvolveActiveMcPath(ctx, steps, endCorrLower, fxSpots, [&](size_t idx) { return Number_(normals[idx]); }, &states, &logN, &logFx);
                Number_ cvaOut(0.0), dvaOut(0.0), fvaOut(0.0), colvaOut(0.0);
                AccumulateActiveMcOutputs(ctx, closePlans, marginPlans, hasDistMargin, states, logN, logFx, &cvaOut, &dvaOut, &fvaOut, &colvaOut);
                const Number_ tgt = SelectMcTapeOutput(ctx, oi, cvaOut, dvaOut, fvaOut, colvaOut);
                *sumOut += Value(tgt);
                if (!tgt.IsPassive()) {
                    Adjoint(tgt) = 1.0;
                    PropagateToMark(*Tape());
                }
                RewindToMark(*Tape());
            }
        }

        void RunMcTapeSingleOutput(const MultiCcyRiskCtx_& ctx,
                                   const Matrix_<>& endCorrLower,
                                   bool hasDistMargin,
                                   size_t oi,
                                   Vector_<String_>* labelsOut,
                                   McChunkAcc_* acc) {
            Clear(*Tape());
            McTapeInputs_ in;
            PutMcRateParamsOnTape(ctx, &in);
            PutMcFxParamsOnTape(ctx, &in);
            if (oi == 0) {
                *labelsOut = in.labels_;
                acc->adjs_ = Vector_<Vector_<>>(ctx.nOutputs_, Vector_<>(in.allParams_.size(), 0.0));
            }
            NewRecording(*Tape());
            for (const auto& bb : in.basisBinds_)
                *bb.target_ = in.rawDiscStorage_[bb.rawIdx_] - in.basisStorage_[bb.basisIdx_];
            for (auto& k : in.kernels_)
                k.ResetAnchorsForRecording();
            Vector_<ActGsrMemo_<Number_>> memos;
            memos.reserve(ctx.nCcy_);
            for (size_t c = 0; c < ctx.nCcy_; ++c)
                memos.emplace_back(in.kernels_[c]);
            const auto steps = BuildActiveMcSteps(ctx, in.kernels_, memos, in.fxVols_);
            Vector_<ActiveMcObsPlan_<Number_>> closePlans, marginPlans;
            BuildActiveMcObsPlans(ctx, in.kernels_, memos, ctx.config_.paymentBoundary_, &closePlans);
            if (hasDistMargin)
                BuildActiveMcObsPlans(ctx, in.kernels_, memos, PaymentBoundary_::Value_::PostPayment, &marginPlans);
            Mark(*Tape());
            RunMcTapePathsLoop(ctx, steps, closePlans, marginPlans, endCorrLower, in.fxSpots_, hasDistMargin, oi, &acc->sums_[oi]);
            PropagateMarkToStart(*Tape());
            for (size_t i = 0; i < in.allParams_.size(); ++i)
                acc->adjs_[oi][i] = Adjoint(*in.allParams_[i]);
        }

        void RunMultiCcyTapeFallback(const MultiCcyRiskCtx_& ctx, XvaMarketRiskResult_* res) {
            const Matrix_<> endCorrLower = AAD::CovarianceFactor(ctx.model_.jointCorrelation_);
            const bool hasDistMargin =
                std::any_of(ctx.csaInfos_.begin(), ctx.csaInfos_.end(), [](const McCsaInfo_& i) { return i.distinctMargin_; });
            McChunkAcc_ acc;
            acc.sums_ = Vector_<>(ctx.nOutputs_, 0.0);
            Vector_<String_> labels;
            for (size_t oi = 0; oi < ctx.nOutputs_; ++oi)
                RunMcTapeSingleOutput(ctx, endCorrLower, hasDistMargin, oi, &labels, &acc);
            UnpackMcResult(ctx, {acc}, labels, res);
            res->aadDiagnostics_.usedCompiledJit_ = false;
            res->aadDiagnostics_.aadEngine_ = AAD::CurrentEngine();
        }

        Handle_<ModelData_> BumpRateModelHandle(const Handle_<ModelData_>& model, size_t idx, double delta) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(model.get())) {
                const auto& c = *g1->curve_;
                const auto& v = *g1->vol_;
                Vector_<> dLog = c.discountLogDF_;
                Matrix_<> pLog = c.projectionLogDF_;
                Vector_<> gV = v.gValues_, hV = v.hValues_;
                const size_t nD = dLog.size() - 1, nPR = c.nodeDates_.size() - 1, nPT = c.projectionTenors_.size() * nPR;
                if (idx < nD)
                    dLog[1 + idx] += delta;
                else if (idx < nD + nPT)
                    pLog(static_cast<int>((idx - nD) / nPR), static_cast<int>(1 + ((idx - nD) % nPR))) += delta;
                else if (idx < nD + nPT + gV.size())
                    gV[idx - nD - nPT] += delta;
                else
                    hV[idx - nD - nPT - gV.size()] += delta;
                return Handle_<ModelData_>(new GSRModelData_(
                    g1->name_,
                    Handle_<GSRCurveData_>(new GSRCurveData_(c.name_, c.evaluationDate_, c.currency_, c.nodeDates_, dLog, c.projectionTenors_, pLog)),
                    Handle_<GSRVolData_>(new GSRVolData_(v.name_, v.gKnotDates_, gV, v.hKnotDates_, hV))));
            }
            const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(model.get());
            const auto& c = *gm->curve_;
            const auto& v = *gm->vol_;
            Vector_<> dLog = c.discountLogDF_;
            Matrix_<> pLog = c.projectionLogDF_;
            Matrix_<> gV = v.gValues_, hV = v.hValues_;
            const size_t nD = dLog.size() - 1, nPR = c.nodeDates_.size() - 1, nPT = c.projectionTenors_.size() * nPR;
            const size_t nGC = v.gKnotDates_.size(), nGT = v.factorNames_.size() * nGC, nHC = v.hKnotDates_.size();
            if (idx < nD)
                dLog[1 + idx] += delta;
            else if (idx < nD + nPT)
                pLog(static_cast<int>((idx - nD) / nPR), static_cast<int>(1 + ((idx - nD) % nPR))) += delta;
            else if (idx < nD + nPT + nGT)
                gV(static_cast<int>((idx - nD - nPT) / nGC), static_cast<int>((idx - nD - nPT) % nGC)) += delta;
            else
                hV(static_cast<int>((idx - nD - nPT - nGT) / nHC), static_cast<int>((idx - nD - nPT - nGT) % nHC)) += delta;
            return Handle_<ModelData_>(new MultiFactorGSRModelData_(
                gm->name_,
                Handle_<GSRCurveData_>(new GSRCurveData_(c.name_, c.evaluationDate_, c.currency_, c.nodeDates_, dLog, c.projectionTenors_, pLog)),
                Handle_<MultiFactorGSRVolData_>(
                    new MultiFactorGSRVolData_(v.name_, v.factorNames_, v.gKnotDates_, gV, v.hKnotDates_, hV, v.correlations_))));
        }

        void VerifyMultiCcyFd(const MultiCcyGsrFxModel_& model,
                              const Vector_<MultiCcyXvaTrade_>& trades,
                              const XvaEvaluationConfig_& config,
                              const XvaMarketRiskSettings_& riskSettings,
                              XvaMarketRiskResult_* res) {
            if (!riskSettings.verifyWithFiniteDiff_ || !config.counterpartyCredit_.has_value())
                return;
            auto cvaCfg = config;
            cvaCfg.ownCredit_.reset();
            auto prSettings = riskSettings;
            prSettings.verifyWithFiniteDiff_ = false;
            prSettings.fundingCapital_.reset();
            const size_t domCount = BuildActiveGsrKernel<double>(model.domesticModel_).ParameterLabels().size();
            const size_t nCheck = std::min(riskSettings.maxFdChecks_, std::min(domCount, res->cvaSensitivities_.size()));
            const double h = riskSettings.fdBump_;
            for (size_t i = 0; i < nCheck; ++i) {
                auto evalWith = [&](double d) {
                    MultiCcyGsrFxModel_ bumped = model;
                    bumped.domesticModel_ = BumpRateModelHandle(model.domesticModel_, i, d);
                    return EvaluateMultiCcyMarketRiskImpl(bumped, trades, cvaCfg, prSettings).cva_;
                };
                const double fd = (evalWith(h) - evalWith(-h)) / (2.0 * h);
                const double absErr = std::abs(res->cvaSensitivities_[i] - fd);
                res->maxFdCvaAbsError_ = std::max(res->maxFdCvaAbsError_, absErr);
                res->maxFdCvaRelError_ = std::max(res->maxFdCvaRelError_, absErr / std::max(1.0, std::abs(fd)));
            }
        }
        Vector_<McCsaInfo_> BuildMcCsaInfos(const XvaEvaluationConfig_& config,
                                            const MultiCcyPathEngine_& refEngine,
                                            const Vector_<NettingSetGrouping_>& groupings) {
            std::map<String_, const CsaTerms_*> csaMap;
            for (const auto& csa : config.csaAgreements_)
                csaMap.emplace(csa.nettingSetId_, &csa);
            Vector_<McCsaInfo_> csaInfos(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g) {
                const auto it = csaMap.find(groupings[g].nettingSetId_);
                if (it == csaMap.end())
                    continue;
                csaInfos[g].hasCsa_ = true;
                csaInfos[g].terms_ = *it->second;
                csaInfos[g].distinctMargin_ = (csaInfos[g].terms_.marginCallBoundary_ != config.paymentBoundary_);
                csaInfos[g].schedule_ = BuildCsaScheduleMap(config.clockGrid_, csaInfos[g].terms_);
                if (!csaInfos[g].terms_.collateralCcy_.empty() && csaInfos[g].terms_.collateralCcy_ != refEngine.DomesticCurrency())
                    csaInfos[g].foreignIdx_ = refEngine.CurrencyIndex(csaInfos[g].terms_.collateralCcy_) - 1;
            }
            return csaInfos;
        }

        void BuildMcFactorOffsets(const MultiCcyGsrFxModel_& model,
                                  size_t nCcy,
                                  Vector_<size_t>* ccyNF,
                                  Vector_<size_t>* rateOff,
                                  Vector_<size_t>* fxIdx,
                                  size_t* totalEndOut) {
            auto getNF = [](const Handle_<ModelData_>& m) -> size_t {
                return dynamic_cast<const MultiFactorGSRModelData_*>(m.get()) != nullptr
                           ? dynamic_cast<const MultiFactorGSRModelData_*>(m.get())->vol_->factorNames_.size()
                           : 1;
            };
            ccyNF->Resize(nCcy);
            rateOff->Resize(nCcy);
            *fxIdx = Vector_<size_t>(nCcy, 0);
            (*ccyNF)[0] = getNF(model.domesticModel_);
            (*rateOff)[0] = 0;
            size_t cursor = (*ccyNF)[0];
            for (size_t m = 0; m + 1 < nCcy; ++m) {
                (*ccyNF)[m + 1] = getNF(model.foreignCurrencies_[m].ratesModel_);
                (*rateOff)[m + 1] = cursor;
                (*fxIdx)[m + 1] = cursor + (*ccyNF)[m + 1];
                cursor += (*ccyNF)[m + 1] + 1;
            }
            *totalEndOut = cursor;
        }

        bool TryExecuteMultiCcyJit(const MultiCcyRiskCtx_& ctx, XvaMarketRiskResult_* res) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                res->aadDiagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            try {
                const auto t0 = std::chrono::steady_clock::now();
                Vector_<> paramValues;
                Vector_<String_> labels;
                const AAD::Jit::Kernel_ compiled = CompileMultiCcyKernel(ctx, &paramValues, &labels);
                const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                const bool ok = compiled.lanes_ == 8 ? ExecuteMultiCcyTyped<AAD::Jit::Pack512_>(compiled, ctx, paramValues, labels, res)
                                                     : ExecuteMultiCcyTyped<AAD::Jit::Pack_>(compiled, ctx, paramValues, labels, res);
                if (ok) {
                    res->aadDiagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
                    return true;
                }
                res->aadDiagnostics_.fallbackReason_ = "JIT runtime guard triggered";
            } catch (const AAD::Jit::Unsupported_& e) {
                res->aadDiagnostics_.fallbackReason_ = e.reason_;
            } catch (...) {
                res->aadDiagnostics_.fallbackReason_ = "MultiCcy JIT compilation exception";
            }
            return false;
        }
        Vector_<NettingSetGrouping_> GroupAndValidateMcTrades(const Vector_<MultiCcyXvaTrade_>& trades, Vector_<size_t>* tradeToNs) {
            Vector_<String_> tradeIds, nsIds;
            for (const auto& tr : trades) {
                REQUIRE(tr.resettingDomesticCoupons_.empty(),
                        "UnsupportedMultiCcyMarketRisk: resetting domestic coupons are evaluated via EvaluateMultiCcyPortfolioXva");
                tradeIds.push_back(tr.tradeId_);
                nsIds.push_back(tr.nettingSetId_);
            }
            const auto groupings = BuildNettingSetGroupings(tradeIds, nsIds);
            *tradeToNs = Vector_<size_t>(trades.size(), 0);
            for (size_t g = 0; g < groupings.size(); ++g)
                for (const size_t idx : groupings[g].tradeIndices_)
                    (*tradeToNs)[idx] = g;
            return groupings;
        }
    } // namespace

    XvaMarketRiskResult_ EvaluateMultiCcyMarketRiskImpl(const MultiCcyGsrFxModel_& model,
                                                        const Vector_<MultiCcyXvaTrade_>& trades,
                                                        const XvaEvaluationConfig_& config,
                                                        const XvaMarketRiskSettings_& riskSettings) {
        config.Validate();
        model.Validate();
        REQUIRE(!trades.empty(), "InvalidMultiCcyMarketRisk: trades must be non-empty");
        REQUIRE(riskSettings.smoothEpsilon_ >= 0.0 && riskSettings.csaSmoothEpsilon_ >= 0.0 && riskSettings.fdBump_ > 0.0,
                "InvalidXvaMarketRiskSettings");
        Vector_<size_t> tradeToNs;
        const auto groupings = GroupAndValidateMcTrades(trades, &tradeToNs);
        const MultiCcyPathEngine_ refEngine(
            model, CollectRequiredMultiCcyDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_), config.simulation_,
            config.paymentBoundary_);

        const size_t nCcy = refEngine.NumCurrencies();
        Vector_<size_t> ccyNF, rateOff, fxIdx;
        size_t totalEnd = 0;
        BuildMcFactorOffsets(model, nCcy, &ccyNF, &rateOff, &fxIdx, &totalEnd);
        const auto csaInfos = BuildMcCsaInfos(config, refEngine, groupings);
        const auto cvaW = ComputeObsCreditW(config, true);
        const auto dvaW = ComputeObsCreditW(config, false);
        const auto fundingW = BuildFundingObsWeights(config, groupings, riskSettings.fundingCapital_);
        const bool hasCva = config.counterpartyCredit_.has_value(), hasDva = config.ownCredit_.has_value();
        const size_t nOutputs =
            static_cast<size_t>(hasCva) + static_cast<size_t>(hasDva) + static_cast<size_t>(fundingW.hasFva_) + static_cast<size_t>(fundingW.hasColva_);
        const double seedWeight =
            (config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0) / static_cast<double>(config.simulation_.nPaths_);

        const MultiCcyRiskCtx_ ctx{model, refEngine, trades, groupings, tradeToNs, csaInfos, cvaW,   dvaW,          fundingW,        config,   riskSettings,
                                   nCcy,  totalEnd,  ccyNF,  rateOff,   fxIdx,     hasCva,   hasDva, fundingW.hasFva_, fundingW.hasColva_, nOutputs, seedWeight};
        XvaMarketRiskResult_ res;
        if (nOutputs == 0)
            return res;
        if (!TryExecuteMultiCcyJit(ctx, &res))
            RunMultiCcyTapeFallback(ctx, &res);
        VerifyMultiCcyFd(model, trades, config, riskSettings, &res);
        return res;
    }
} // namespace Dal::Xva::Detail
