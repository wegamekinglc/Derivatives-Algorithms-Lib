#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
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
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/amcpolicy_internal.hpp>
#include <dal/risk/xva/csaaad_internal.hpp>
#include <dal/risk/xva/gsractivemodel_internal.hpp>
#include <dal/risk/xva/riskmarket_internal.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/script/lsmc.hpp>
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

        struct ExtOutputLayout_ {
            bool hasCva_ = false;
            bool hasDva_ = false;
            bool hasFva_ = false;
            bool hasColva_ = false;
            size_t nOutputs_ = 0;
        };

        struct ExtChunkAccum_ {
            Vector_<> sums_;
            Vector_<Vector_<>> adjs_;
        };

        struct ExtSweepResult_ {
            double cva_ = 0.0;
            double dva_ = 0.0;
            double fva_ = 0.0;
            double colva_ = 0.0;
            Vector_<> cvaSens_;
            Vector_<> dvaSens_;
            Vector_<> fvaSens_;
            Vector_<> colvaSens_;
            Vector_<String_> labels_;
            XvaAadDiagnostics_ diagnostics_;
        };

        struct PreparedBermudanForRisk_ {
            const BermudanSwaptionSpec_* spec_ = nullptr;
            TrainedBermudanPolicy_ policy_;
            size_t nsIdx_ = 0;
            Vector_<size_t> exSimIdx_;
        };

        struct ExtMarketCtx_ {
            const GsrPathEngine_& refEngine_;
            const Vector_<XvaTrade_>& linearTrades_;
            const Vector_<size_t>& linearTradeToNs_;
            const Vector_<PreparedBermudanForRisk_>& bermudans_;
            const Vector_<NettingSetGrouping_>& groupings_;
            const Vector_<NsCsaRiskInfo_>& csaInfos_;
            const Vector_<>& cvaW_;
            const Vector_<>& dvaW_;
            const FundingObsWeights_& fundingW_;
            const CalibratedWwrMultipliers_& wwr_;
            const XvaEvaluationConfig_& config_;
            const XvaMarketRiskSettings_& riskSettings_;
            ExtOutputLayout_ outLayout_;
            size_t totalDim_ = 0;
            double seedWeight_ = 0.0;
            bool anyCsa_ = false;
            bool anyForeignCsaFx_ = false;
        };

        template <class T_> struct ActiveBermudanPlans_ {
            Vector_<ActObsPlan_<T_>> exIntrinsicPlans_;
            Vector_<Vector_<ActObsPlan_<T_>>> obsSubPlans_;
            Vector_<Vector_<ActObsPlan_<T_>>> marginSubPlans_;
        };

        template <class T_> struct ActiveExtState_ {
            Vector_<Vector_<T_>> pathStates_;
            Vector_<T_> pathLogN_;
            Vector_<Vector_<T_>> csaLogFx_;
            Vector_<Vector_<T_>> settledCsa_;
            Vector_<T_> curSettledCsa_;
            Vector_<T_> fxSpots_;
            Vector_<T_> fxForRates_;
            Vector_<T_> fxVols_;
            Vector_<T_> cptyWwrBeta_;
            Vector_<T_> ownWwrBeta_;
            T_ survCpty_ = T_(1.0);
            T_ survOwn_ = T_(1.0);
            Vector_<T_> discPosByObs_;
            Vector_<T_> discNegByObs_;
        };

        template <class T_> void InitActiveExtState(const ExtMarketCtx_& ctx, ActiveExtState_<T_>* st) {
            const size_t nSim = ctx.refEngine_.SimDates().size();
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            const size_t nF = ctx.refEngine_.NumFactors();
            const size_t nNs = ctx.groupings_.size();
            st->pathStates_ = Vector_<Vector_<T_>>(nSim, Vector_<T_>(nF, T_(0.0)));
            st->pathLogN_ = Vector_<T_>(nSim, T_(0.0));
            st->csaLogFx_.Resize(nNs);
            st->settledCsa_.Resize(nNs);
            st->curSettledCsa_ = Vector_<T_>(nNs, T_(0.0));
            for (size_t g = 0; g < nNs; ++g) {
                if (ctx.csaInfos_[g].hasForeignFx_)
                    st->csaLogFx_[g] = Vector_<T_>(nSim, T_(0.0));
                if (ctx.csaInfos_[g].hasCsa_) {
                    st->settledCsa_[g] = Vector_<T_>(nObs, T_(0.0));
                    st->curSettledCsa_[g] = T_(ctx.csaInfos_[g].terms_.initialBalance_);
                }
            }
            st->discPosByObs_ = Vector_<T_>(nObs, T_(0.0));
            st->discNegByObs_ = Vector_<T_>(nObs, T_(0.0));
            st->survCpty_ = T_(1.0);
            st->survOwn_ = T_(1.0);
        }

        template <class T_> T_ EvalFrozenRegressionAct(const Script::ExerciseRegression_& reg, const Vector_<T_>& state, size_t nF) {
            if (nF == 1)
                return Script::RegressionPredict<T_>(reg, state[0]);
            std::array<T_, 3> feat{T_(0.0), T_(0.0), T_(0.0)};
            for (size_t f = 0; f < nF; ++f)
                feat[f] = state[f];
            return Script::RegressionPredict<T_>(reg, feat);
        }

        template <class T_> T_ MakeExtraActiveScalar(double val, const String_& lbl, AAD::Jit::RecordScope_* scope, bool recordMeta, Vector_<double>* pVals, Vector_<String_>* labels) {
            if (recordMeta && pVals != nullptr)
                pVals->push_back(val);
            if (recordMeta && labels != nullptr)
                labels->push_back(lbl);
            if constexpr (std::is_same_v<T_, Rec_>) {
                return scope->MarkInput(val);
            } else {
                Number_ x(val);
                PutOnTape(x);
                return x;
            }
        }

        template <class T_>
        void MarkExtraActiveInputs(const ExtMarketCtx_& ctx,
                                   AAD::Jit::RecordScope_* scope,
                                   bool recordMeta,
                                   Vector_<double>* paramValues,
                                   Vector_<String_>* labels,
                                   ActiveExtState_<T_>* st) {
            const size_t nNs = ctx.groupings_.size();
            st->fxSpots_.Resize(nNs);
            st->fxForRates_.Resize(nNs);
            st->fxVols_.Resize(nNs);
            for (size_t g = 0; g < nNs; ++g) {
                if (!ctx.csaInfos_[g].hasForeignFx_)
                    continue;
                const auto& fx = *ctx.csaInfos_[g].terms_.fxSpec_;
                const String_ pfx = "csa_fx:" + ctx.groupings_[g].nettingSetId_ + ":";
                st->fxSpots_[g] = MakeExtraActiveScalar<T_>(fx.spot_, pfx + "spot", scope, recordMeta, paramValues, labels);
                st->fxForRates_[g] = MakeExtraActiveScalar<T_>(fx.foreignFlatRate_, pfx + "foreign_rate", scope, recordMeta, paramValues, labels);
                st->fxVols_[g] = MakeExtraActiveScalar<T_>(fx.volatility_, pfx + "vol", scope, recordMeta, paramValues, labels);
            }
            st->cptyWwrBeta_.Resize(ctx.wwr_.hasCptyWwr_ ? ctx.wwr_.cptyBeta_.size() : 0);
            for (size_t f = 0; f < st->cptyWwrBeta_.size(); ++f)
                st->cptyWwrBeta_[f] =
                    MakeExtraActiveScalar<T_>(ctx.wwr_.cptyBeta_[f], "wwr:cpty:beta:" + String_(std::to_string(f)), scope, recordMeta, paramValues, labels);
            st->ownWwrBeta_.Resize(ctx.wwr_.hasOwnWwr_ ? ctx.wwr_.ownBeta_.size() : 0);
            for (size_t f = 0; f < st->ownWwrBeta_.size(); ++f)
                st->ownWwrBeta_[f] =
                    MakeExtraActiveScalar<T_>(ctx.wwr_.ownBeta_[f], "wwr:own:beta:" + String_(std::to_string(f)), scope, recordMeta, paramValues, labels);
        }

        template <class T_, class FxNorm_>
        void EvolveCsaFxOneStep(const ExtMarketCtx_& ctx,
                                size_t k,
                                size_t simBegin,
                                size_t simEnd,
                                double dt,
                                const T_& dLogNd,
                                const Vector_<T_>& correlated,
                                const FxNorm_& fxNormAt,
                                ActiveExtState_<T_>* st) {
            const size_t nF = ctx.refEngine_.NumFactors();
            const double sqrtDt = std::sqrt(dt);
            size_t fxCursor = 0;
            for (size_t g = 0; g < ctx.groupings_.size(); ++g) {
                const auto& info = ctx.csaInfos_[g];
                if (!info.hasForeignFx_)
                    continue;
                T_ zFx(0.0);
                if (info.fxOrthNormalCount_ > 0)
                    zFx = T_(info.fxDecomp_.orthVolScale_) * fxNormAt((fxCursor++) * (simEnd - simBegin) + (k - 1 - simBegin));
                if (info.fxDecomp_.hasCorr_)
                    for (size_t f = 0; f < nF; ++f)
                        if (info.fxDecomp_.factorWeights_[f] != 0.0)
                            zFx += T_(info.fxDecomp_.factorWeights_[f]) * correlated[f];
                const T_ vol = st->fxVols_[g];
                st->csaLogFx_[g][k] =
                    st->csaLogFx_[g][k - 1] + dLogNd - (st->fxForRates_[g] + T_(0.5) * vol * vol) * T_(dt) + vol * T_(sqrtDt) * zFx;
            }
        }

        template <class T_, class GsrNorm_, class FxNorm_>
        void EvolveGsrAndCsaFxSteps(const ExtMarketCtx_& ctx,
                                    const Vector_<ActStep_<T_>>& steps,
                                    const Matrix_<>& corrLower,
                                    size_t simBegin,
                                    size_t simEnd,
                                    const GsrNorm_& gsrNormAt,
                                    const FxNorm_& fxNormAt,
                                    ActiveExtState_<T_>* st) {
            const size_t nF = ctx.refEngine_.NumFactors();
            const auto& simTimes = ctx.refEngine_.SimTimes();
            if (simBegin == 0)
                for (size_t g = 0; g < ctx.groupings_.size(); ++g)
                    if (ctx.csaInfos_[g].hasForeignFx_)
                        st->csaLogFx_[g][0] = Dal::log(st->fxSpots_[g]);
            for (size_t k = simBegin + 1; k <= simEnd; ++k) {
                Vector_<T_> correlated;
                EvolveActGsrStep(steps[k], corrLower, nF, gsrNormAt, (k - 1 - simBegin) * (nF + 1), st->pathStates_[k - 1], st->pathLogN_[k - 1],
                                 &st->pathStates_[k], &st->pathLogN_[k], &correlated);
                if (ctx.anyForeignCsaFx_) {
                    const T_ dLogNd = st->pathLogN_[k] - st->pathLogN_[k - 1];
                    EvolveCsaFxOneStep(ctx, k, simBegin, simEnd, simTimes[k] - simTimes[k - 1], dLogNd, correlated, fxNormAt, st);
                }
            }
        }

        template <class T_>
        bool BuildExtObsPlanSingle(const AAD::GSR_<T_>& kernel,
                                   ActGsrMemo_<T_>& memo,
                                   const ExtMarketCtx_& ctx,
                                   size_t o,
                                   ActObsPlan_<T_>* closePlan,
                                   ActObsPlan_<T_>* marginPlan) {
            const Date_ evalDate = ctx.config_.clockGrid_.valuationDate_;
            const Date_ obsDate = ctx.config_.clockGrid_.observationDates_[o];
            const auto dateIdx = [&](const Date_& d) { return ctx.refEngine_.DateIndex(d); };
            closePlan->obsSimIdx_ = dateIdx(obsDate);
            ActFoldBuilder_<T_> fb(kernel, memo, evalDate, obsDate, closePlan);
            for (size_t t = 0; t < ctx.linearTrades_.size(); ++t)
                AddActTradeToPlan(kernel, dateIdx, ctx.refEngine_.SimTimes(), evalDate, obsDate, ctx.config_.paymentBoundary_, ctx.linearTradeToNs_[t],
                                  ctx.linearTrades_[t], &fb);
            fb.Finalize();
            const bool needM = std::any_of(ctx.csaInfos_.begin(), ctx.csaInfos_.end(),
                                           [o](const auto& i) { return i.hasCsa_ && i.distinctMarginBoundary_ && i.schedule_.isMarginCallObs_[o]; });
            if (!needM)
                return false;
            marginPlan->obsSimIdx_ = closePlan->obsSimIdx_;
            ActFoldBuilder_<T_> mfb(kernel, memo, evalDate, obsDate, marginPlan);
            for (size_t t = 0; t < ctx.linearTrades_.size(); ++t) {
                const size_t g = ctx.linearTradeToNs_[t];
                if (ctx.csaInfos_[g].hasCsa_ && ctx.csaInfos_[g].distinctMarginBoundary_)
                    AddActTradeToPlan(kernel, dateIdx, ctx.refEngine_.SimTimes(), evalDate, obsDate, ctx.csaInfos_[g].terms_.marginCallBoundary_, g,
                                      ctx.linearTrades_[t], &mfb);
            }
            mfb.Finalize();
            return true;
        }

        template <class T_>
        void BuildExtObsPlans(const AAD::GSR_<T_>& kernel,
                              ActGsrMemo_<T_>& memo,
                              const ExtMarketCtx_& ctx,
                              size_t obsBegin,
                              size_t obsEnd,
                              Vector_<ActObsPlan_<T_>>* closeoutPlans,
                              Vector_<ActObsPlan_<T_>>* marginPlans,
                              Vector_<bool>* hasMarginPlan) {
            const size_t nSlice = obsEnd - obsBegin;
            closeoutPlans->Resize(nSlice);
            marginPlans->Resize(nSlice);
            *hasMarginPlan = Vector_<bool>(nSlice, false);
            for (size_t i = 0; i < nSlice; ++i)
                (*hasMarginPlan)[i] = BuildExtObsPlanSingle(kernel, memo, ctx, obsBegin + i, &(*closeoutPlans)[i], &(*marginPlans)[i]);
        }

        template <class T_>
        Vector_<ActiveBermudanPlans_<T_>> BuildActiveBermudanPlans(const AAD::GSR_<T_>& kernel,
                                                                   ActGsrMemo_<T_>& memo,
                                                                   const ExtMarketCtx_& ctx,
                                                                   size_t obsBegin,
                                                                   size_t obsEnd) {
            const Date_ evalDate = ctx.config_.clockGrid_.valuationDate_;
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const auto dateIdx = [&](const Date_& d) { return ctx.refEngine_.DateIndex(d); };
            const size_t nSlice = obsEnd - obsBegin;
            Vector_<ActiveBermudanPlans_<T_>> out(ctx.bermudans_.size());
            for (size_t b = 0; b < ctx.bermudans_.size(); ++b) {
                const auto& bp = ctx.bermudans_[b];
                const size_t nEx = bp.spec_->exerciseDates_.size();
                out[b].exIntrinsicPlans_.Resize(nEx);
                out[b].obsSubPlans_.Resize(nEx);
                out[b].marginSubPlans_.Resize(nEx);
                const bool distMargin = ctx.csaInfos_[bp.nsIdx_].hasCsa_ && ctx.csaInfos_[bp.nsIdx_].distinctMarginBoundary_;
                for (size_t j = 0; j < nEx; ++j) {
                    out[b].exIntrinsicPlans_[j].obsSimIdx_ = bp.exSimIdx_[j];
                    ActFoldBuilder_<T_> efb(kernel, memo, evalDate, bp.spec_->exerciseDates_[j], &out[b].exIntrinsicPlans_[j]);
                    AddActTradeToPlan(kernel, dateIdx, ctx.refEngine_.SimTimes(), evalDate, bp.spec_->exerciseDates_[j], ctx.config_.paymentBoundary_, 0,
                                      bp.spec_->underlyingSwaps_[j], &efb);
                    efb.Finalize();
                    out[b].obsSubPlans_[j].Resize(nSlice);
                    if (distMargin)
                        out[b].marginSubPlans_[j].Resize(nSlice);
                    for (size_t i = 0; i < nSlice; ++i) {
                        const size_t o = obsBegin + i;
                        if (obsDates[o] < bp.spec_->exerciseDates_[j])
                            continue;
                        out[b].obsSubPlans_[j][i].obsSimIdx_ = dateIdx(obsDates[o]);
                        ActFoldBuilder_<T_> ofb(kernel, memo, evalDate, obsDates[o], &out[b].obsSubPlans_[j][i]);
                        AddActTradeToPlan(kernel, dateIdx, ctx.refEngine_.SimTimes(), evalDate, obsDates[o], ctx.config_.paymentBoundary_, 0,
                                          bp.spec_->underlyingSwaps_[j], &ofb);
                        ofb.Finalize();
                        if (distMargin) {
                            out[b].marginSubPlans_[j][i].obsSimIdx_ = out[b].obsSubPlans_[j][i].obsSimIdx_;
                            ActFoldBuilder_<T_> mfb(kernel, memo, evalDate, obsDates[o], &out[b].marginSubPlans_[j][i]);
                            AddActTradeToPlan(kernel, dateIdx, ctx.refEngine_.SimTimes(), evalDate, obsDates[o],
                                              ctx.csaInfos_[bp.nsIdx_].terms_.marginCallBoundary_, 0, bp.spec_->underlyingSwaps_[j], &mfb);
                            mfb.Finalize();
                        }
                    }
                }
            }
            return out;
        }

        template <class T_>
        Vector_<Vector_<T_>> EvaluateFrozenBermudanIndicators(const ExtMarketCtx_& ctx,
                                                              const Vector_<ActiveBermudanPlans_<T_>>& bermPlans,
                                                              const ActiveExtState_<T_>& st) {
            const size_t nF = ctx.refEngine_.NumFactors();
            Vector_<Vector_<T_>> indicators(ctx.bermudans_.size());
            Vector_<T_> singleMtm(1, T_(0.0));
            for (size_t b = 0; b < ctx.bermudans_.size(); ++b) {
                const auto& bp = ctx.bermudans_[b];
                const size_t nEx = bp.spec_->exerciseDates_.size();
                indicators[b] = Vector_<T_>(nEx, T_(0.0));
                T_ alive(1.0);
                for (size_t j = 0; j < nEx; ++j) {
                    EvalActPlanMtm(bermPlans[b].exIntrinsicPlans_[j], st.pathStates_, st.pathLogN_, &singleMtm);
                    const T_ u = singleMtm[0];
                    const T_ cont = j + 1 < nEx
                                        ? SmoothPosPart<T_>(EvalFrozenRegressionAct<T_>(bp.policy_.exerciseRegressions_[j],
                                                                                        st.pathStates_[bp.exSimIdx_[j]], nF),
                                                            0.0)
                                        : T_(0.0);
                    const T_ aboveCont = SelectActive<T_>(u, cont, false, T_(1.0), T_(0.0));
                    const T_ trigger = SelectActive<T_>(u, T_(0.0), false, aboveCont, T_(0.0));
                    indicators[b][j] = alive * trigger;
                    alive = alive * (T_(1.0) - trigger);
                }
            }
            return indicators;
        }

        template <class T_>
        T_ EvalBermudanUnexValue(const PreparedBermudanForRisk_& bp, const Date_& obsDate, size_t o, const Vector_<T_>& obsState, size_t nF) {
            if (!(obsDate < bp.spec_->exerciseDates_.back()))
                return T_(0.0);
            if (bp.policy_.constantObsValues_[o].has_value())
                return T_(*bp.policy_.constantObsValues_[o]);
            if (bp.policy_.hasObsRegression_[o])
                return SmoothPosPart<T_>(EvalFrozenRegressionAct<T_>(bp.policy_.obsRegressions_[o], obsState, nF), 0.0);
            return T_(0.0);
        }

        template <class T_>
        void AddBermudanMtmAtObs(const ExtMarketCtx_& ctx,
                                 const Vector_<ActiveBermudanPlans_<T_>>& bermPlans,
                                 const Vector_<Vector_<T_>>& exInd,
                                 const ActiveExtState_<T_>& st,
                                 size_t o,
                                 size_t sliceIdx,
                                 Vector_<T_>* closeoutMtm,
                                 Vector_<T_>* marginMtm) {
            const size_t nF = ctx.refEngine_.NumFactors();
            const Date_ obsDate = ctx.config_.clockGrid_.observationDates_[o];
            const size_t obsSimIdx = ctx.refEngine_.DateIndex(obsDate);
            Vector_<T_> singleMtm(1, T_(0.0));
            for (size_t b = 0; b < ctx.bermudans_.size(); ++b) {
                const auto& bp = ctx.bermudans_[b];
                const double posSign = bp.spec_->isLong_ ? 1.0 : -1.0;
                T_ exercisedByObs(0.0), deliveredClose(0.0), deliveredMargin(0.0);
                const bool distMargin = !bermPlans[b].marginSubPlans_[0].empty();
                for (size_t j = 0; j < bp.spec_->exerciseDates_.size(); ++j) {
                    if (obsDate < bp.spec_->exerciseDates_[j])
                        continue;
                    exercisedByObs += exInd[b][j];
                    EvalActPlanMtm(bermPlans[b].obsSubPlans_[j][sliceIdx], st.pathStates_, st.pathLogN_, &singleMtm);
                    deliveredClose += exInd[b][j] * singleMtm[0];
                    if (distMargin)
                        EvalActPlanMtm(bermPlans[b].marginSubPlans_[j][sliceIdx], st.pathStates_, st.pathLogN_, &singleMtm);
                    deliveredMargin += exInd[b][j] * singleMtm[0];
                }
                const T_ unexVal = EvalBermudanUnexValue<T_>(bp, obsDate, o, st.pathStates_[obsSimIdx], nF);
                const T_ notEx = T_(1.0) - exercisedByObs;
                (*closeoutMtm)[bp.nsIdx_] += T_(posSign) * (deliveredClose + notEx * unexVal);
                (*marginMtm)[bp.nsIdx_] += T_(posSign) * (deliveredMargin + notEx * unexVal);
            }
        }

        template <class T_> T_ ClampAct20(const T_& v) {
            return SelectActive<T_>(v, T_(20.0), true, T_(20.0), SelectActive<T_>(v, T_(-20.0), false, v, T_(-20.0)));
        }

        template <class T_>
        void AccumulateWwrCreditParty(const ExtMarketCtx_& ctx,
                                      size_t obsBegin,
                                      size_t obsEnd,
                                      const Vector_<double>& mults,
                                      const Vector_<T_>& beta,
                                      double lgd,
                                      const Vector_<T_>& discExp,
                                      const ActiveExtState_<T_>& st,
                                      T_* surv,
                                      T_* outVal) {
            const auto& co = ctx.config_.clockGrid_.closeoutDateIndex_;
            const double rho = ctx.config_.integrationRightWeight_;
            for (size_t k = 0; k + 1 < ctx.config_.clockGrid_.defaultGrid_.size(); ++k) {
                if (co[k + 1] < obsBegin || co[k + 1] >= obsEnd)
                    continue;
                const T_ sNext = (*surv) * Dal::exp(T_(-mults[k] * ctx.wwr_.intervalDt_[k]) *
                                                    Dal::exp(ClampAct20(DotAct(beta, st.pathStates_[ctx.wwr_.intervalSimIdx_[k]]))));
                const T_ pDef = SmoothPosPart<T_>(T_((*surv) - sNext), 0.0);
                *surv = sNext;
                *outVal += T_(lgd) * pDef * (T_(1.0 - rho) * discExp[co[k]] + T_(rho) * discExp[co[k + 1]]);
            }
        }

        template <class T_>
        void AccumulateWwrCreditRange(const ExtMarketCtx_& ctx,
                                      size_t obsBegin,
                                      size_t obsEnd,
                                      bool isCva,
                                      ActiveExtState_<T_>* st,
                                      T_* outVal) {
            if (isCva) {
                AccumulateWwrCreditParty(ctx, obsBegin, obsEnd, ctx.wwr_.cptyMultipliers_, st->cptyWwrBeta_,
                                         1.0 - ctx.config_.counterpartyCredit_->recoveryRate_, st->discPosByObs_, *st,
                                         &st->survCpty_, outVal);
            } else {
                AccumulateWwrCreditParty(ctx, obsBegin, obsEnd, ctx.wwr_.ownMultipliers_, st->ownWwrBeta_,
                                         1.0 - ctx.config_.ownCredit_->recoveryRate_, st->discNegByObs_, *st,
                                         &st->survOwn_, outVal);
            }
        }

        template <class T_>
        T_ UpdateExtNsCollateral(const ExtMarketCtx_& ctx,
                                 size_t g,
                                 size_t o,
                                 size_t obsSimIdx,
                                 const T_& marginMtmG,
                                 const T_& dfObs,
                                 ActiveExtState_<T_>* st,
                                 T_* colvaOut) {
            if (!ctx.csaInfos_[g].hasCsa_)
                return T_(0.0);
            const auto& info = ctx.csaInfos_[g];
            const T_ fxObs = info.hasForeignFx_ ? Dal::exp(st->csaLogFx_[g][obsSimIdx]) : T_(1.0);
            if (info.schedule_.isMarginCallObs_[o]) {
                const T_ mtmInCsa = marginMtmG / fxObs;
                st->curSettledCsa_[g] = AdvanceCollateralActive<T_>(mtmInCsa, st->curSettledCsa_[g], info.terms_, info.schedule_.isPostMaturityCall_[o],
                                                                    ctx.riskSettings_.csaSmoothEpsilon_);
            }
            st->settledCsa_[g][o] = st->curSettledCsa_[g];
            const auto effIdx = info.schedule_.effectiveCallObsIndex_[o];
            const T_ effColl = (effIdx.has_value() ? st->settledCsa_[g][*effIdx] : T_(info.terms_.initialBalance_)) * fxObs;
            if (ctx.fundingW_.hasColva_ && ctx.fundingW_.colvaObsWeightsByNs_[g][o] != 0.0)
                *colvaOut += T_(ctx.fundingW_.colvaObsWeightsByNs_[g][o]) * dfObs * effColl;
            return effColl;
        }

        template <class T_> void AddExtWeightedIf(bool enabled, double w, const T_& val, T_* dst) {
            if (enabled && w != 0.0)
                *dst += T_(w) * val;
        }

        template <class T_>
        void AccumulateExtObsMetrics(const ExtMarketCtx_& ctx,
                                     size_t o,
                                     const T_& portDiscPos,
                                     const T_& portDiscNeg,
                                     ActiveExtState_<T_>* st,
                                     T_* cvaOut,
                                     T_* dvaOut,
                                     T_* fvaOut) {
            if (ctx.wwr_.hasCptyWwr_)
                st->discPosByObs_[o] = portDiscPos;
            else
                AddExtWeightedIf(ctx.outLayout_.hasCva_, ctx.cvaW_[o], portDiscPos, cvaOut);
            if (ctx.wwr_.hasOwnWwr_)
                st->discNegByObs_[o] = portDiscNeg;
            else
                AddExtWeightedIf(ctx.outLayout_.hasDva_, ctx.dvaW_[o], portDiscNeg, dvaOut);
            if (ctx.outLayout_.hasFva_) {
                AddExtWeightedIf(true, ctx.fundingW_.fcaObsWeights_[o], portDiscPos, fvaOut);
                AddExtWeightedIf(true, ctx.fundingW_.fbaObsWeights_[o], T_(-portDiscNeg), fvaOut);
            }
        }

        template <class T_>
        void EvalExtObsMtmPair(const ExtMarketCtx_& ctx,
                               const ActObsPlan_<T_>& closePlan,
                               const ActObsPlan_<T_>& marginPlan,
                               bool hasMargin,
                               const Vector_<ActiveBermudanPlans_<T_>>& bermPlans,
                               const Vector_<Vector_<T_>>& exInd,
                               const ActiveExtState_<T_>& st,
                               size_t o,
                               size_t i,
                               Vector_<T_>* closeMtm,
                               Vector_<T_>* marginMtm) {
            EvalActPlanMtm(closePlan, st.pathStates_, st.pathLogN_, closeMtm);
            *marginMtm = *closeMtm;
            if (hasMargin) {
                Vector_<T_> mTmp(ctx.groupings_.size(), T_(0.0));
                EvalActPlanMtm(marginPlan, st.pathStates_, st.pathLogN_, &mTmp);
                for (size_t g = 0; g < ctx.groupings_.size(); ++g)
                    if (ctx.csaInfos_[g].hasCsa_ && ctx.csaInfos_[g].distinctMarginBoundary_)
                        (*marginMtm)[g] = mTmp[g];
            }
            if (!ctx.bermudans_.empty())
                AddBermudanMtmAtObs(ctx, bermPlans, exInd, st, o, i, closeMtm, marginMtm);
        }

        template <class T_>
        void AccumulateExtObsSlice(const ExtMarketCtx_& ctx,
                                   const Vector_<ActObsPlan_<T_>>& closeoutPlans,
                                   const Vector_<ActObsPlan_<T_>>& marginPlans,
                                   const Vector_<bool>& hasMarginPlan,
                                   const Vector_<ActiveBermudanPlans_<T_>>& bermPlans,
                                   const Vector_<Vector_<T_>>& exInd,
                                   size_t obsBegin,
                                   size_t obsEnd,
                                   ActiveExtState_<T_>* st,
                                   T_* cvaOut,
                                   T_* dvaOut,
                                   T_* fvaOut,
                                   T_* colvaOut) {
            const size_t nNs = ctx.groupings_.size();
            const double eps = ctx.riskSettings_.smoothEpsilon_;
            Vector_<T_> closeMtm(nNs, T_(0.0)), marginMtm(nNs, T_(0.0));
            for (size_t i = 0; i < obsEnd - obsBegin; ++i) {
                const size_t o = obsBegin + i;
                EvalExtObsMtmPair(ctx, closeoutPlans[i], marginPlans[i], hasMarginPlan[i], bermPlans, exInd, *st, o, i, &closeMtm, &marginMtm);
                const size_t obsSimIdx = closeoutPlans[i].obsSimIdx_;
                const T_ dfObs = Dal::exp(-st->pathLogN_[obsSimIdx]);
                T_ portDiscPos(0.0), portDiscNeg(0.0);
                for (size_t g = 0; g < nNs; ++g) {
                    const T_ effColl = UpdateExtNsCollateral(ctx, g, o, obsSimIdx, marginMtm[g], dfObs, st, colvaOut);
                    portDiscPos += dfObs * SmoothPosPart<T_>(closeMtm[g] - effColl, eps);
                    portDiscNeg += dfObs * SmoothNegPart<T_>(closeMtm[g] - effColl, eps);
                }
                AccumulateExtObsMetrics(ctx, o, portDiscPos, portDiscNeg, st, cvaOut, dvaOut, fvaOut);
            }
        }

        template <class PackT_>
        void FillOneStreamIntoTile(Random_* gen,
                                   size_t streamDim,
                                   size_t dimOff,
                                   size_t totDim,
                                   size_t fullPacks,
                                   size_t remPaths,
                                   std::vector<PackT_>* tile,
                                   std::vector<PackT_>* tailTile) {
            if (gen == nullptr || streamDim == 0)
                return;
            Vector_<> draw(streamDim);
            if (fullPacks > 0) {
                std::vector<PackT_> sub(fullPacks * streamDim);
                FillSimdNormalsTile(gen, streamDim, fullPacks, &draw, &sub);
                for (size_t pk = 0; pk < fullPacks; ++pk)
                    for (size_t d = 0; d < streamDim; ++d)
                        (*tile)[pk * totDim + dimOff + d] = sub[pk * streamDim + d];
            }
            for (size_t l = 0; l < remPaths; ++l) {
                gen->FillNormal(&draw);
                for (size_t d = 0; d < streamDim; ++d)
                    (*tailTile)[dimOff + d][l] = draw[d];
            }
        }

        template <class PackT_>
        void FillExtChunkNormalTiles(const ExtMarketCtx_& ctx,
                                     size_t pathStart,
                                     size_t fullPacks,
                                     size_t remPaths,
                                     std::vector<PackT_>* tile,
                                     std::vector<PackT_>* tailTile) {
            const size_t baseDim = ctx.refEngine_.SimDim();
            const size_t totDim = ctx.totalDim_;
            const size_t absOff = ctx.config_.simulation_.pathOffset_ + pathStart;
            if (remPaths > 0)
                for (size_t d = 0; d < totDim; ++d)
                    (*tailTile)[d].fill(0.0);
            if (baseDim > 0) {
                auto baseGen = CreateGsrRiskGenerator(ctx.config_.simulation_, baseDim, absOff);
                FillOneStreamIntoTile(baseGen.get(), baseDim, 0, totDim, fullPacks, remPaths, tile, tailTile);
            }
            for (const auto& info : ctx.csaInfos_) {
                if (info.fxOrthNormalCount_ == 0)
                    continue;
                auto fxGen = CreateCsaFxGenerator(ctx.config_.simulation_, info.terms_.fxSpec_->seedOffset_, info.fxOrthNormalCount_, absOff);
                FillOneStreamIntoTile(fxGen.get(), info.fxOrthNormalCount_, info.fxOrthNormalOffset_, totDim, fullPacks, remPaths, tile, tailTile);
            }
        }

        template <class PackT_>
        bool ExecuteExtSingleChunk(const AAD::Jit::Kernel_& kernel,
                                   const ExtMarketCtx_& ctx,
                                   const Vector_<>& paramValues,
                                   size_t pathStart,
                                   size_t pathCount,
                                   ExtChunkAccum_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramValues.size();
            const size_t nOut = ctx.outLayout_.nOutputs_;
            out->sums_ = Vector_<>(nOut, 0.0);
            out->adjs_ = Vector_<Vector_<>>(nOut, Vector_<>(nParams, 0.0));

            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < nParams; ++i)
                space[i].fill(paramValues[i]);
            kernel.Prepare(space.data());

            const size_t fullPacks = pathCount / LANES;
            const size_t remPaths = pathCount % LANES;
            std::vector<PackT_> tile(fullPacks * ctx.totalDim_);
            std::vector<PackT_> tailTile(remPaths > 0 ? ctx.totalDim_ : 0);
            FillExtChunkNormalTiles(ctx, pathStart, fullPacks, remPaths, &tile, &tailTile);

            for (size_t oi = 0; oi < nOut; ++oi) {
                if (fullPacks > 0 &&
                    !RunBatchSliceGeneric(kernel, oi, nParams, fullPacks, LANES, nOut, tile.data(), &space, &out->sums_[oi], &out->adjs_[oi]))
                    return false;
                if (remPaths > 0 &&
                    !RunBatchSliceGeneric(kernel, oi, nParams, 1, remPaths, nOut, tailTile.data(), &space, &out->sums_[oi], &out->adjs_[oi]))
                    return false;
            }
            return true;
        }

        void UnpackExtSweepResult(const ExtMarketCtx_& ctx,
                                  const std::vector<ExtChunkAccum_>& chunks,
                                  size_t nParams,
                                  ExtSweepResult_* out) {
            const size_t nOut = ctx.outLayout_.nOutputs_;
            Vector_<> sums(nOut, 0.0);
            Vector_<Vector_<>> adjs(nOut, Vector_<>(nParams, 0.0));
            for (const auto& c : chunks)
                for (size_t oi = 0; oi < nOut; ++oi) {
                    sums[oi] += c.sums_[oi];
                    for (size_t i = 0; i < nParams; ++i)
                        adjs[oi][i] += c.adjs_[oi][i];
                }
            for (size_t oi = 0; oi < nOut; ++oi) {
                sums[oi] *= ctx.seedWeight_;
                for (double& v : adjs[oi])
                    v *= ctx.seedWeight_;
            }
            size_t idx = 0;
            auto take = [&](bool en, double* v, Vector_<>* s) {
                if (!en)
                    return;
                *v = sums[idx];
                *s = std::move(adjs[idx++]);
            };
            take(ctx.outLayout_.hasCva_, &out->cva_, &out->cvaSens_);
            take(ctx.outLayout_.hasDva_, &out->dva_, &out->dvaSens_);
            take(ctx.outLayout_.hasFva_, &out->fva_, &out->fvaSens_);
            take(ctx.outLayout_.hasColva_, &out->colva_, &out->colvaSens_);
        }

        template <class PackT_>
        void ExecuteExtDeterministicTyped(const AAD::Jit::Kernel_& kernel,
                                          const ExtMarketCtx_& ctx,
                                          const Vector_<>& paramValues,
                                          ExtSweepResult_* out) {
            const size_t nPaths = ctx.config_.simulation_.nPaths_;
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < paramValues.size(); ++i)
                space[i].fill(paramValues[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            std::vector<ExtChunkAccum_> one(1);
            one[0].sums_ = Vector_<>(ctx.outLayout_.nOutputs_, 0.0);
            one[0].adjs_ = Vector_<Vector_<>>(ctx.outLayout_.nOutputs_, Vector_<>(paramValues.size(), 0.0));
            for (size_t oi = 0; oi < ctx.outLayout_.nOutputs_; ++oi) {
                kernel.ClearSeeds(space.data());
                space[kernel.outputSeeds_[oi]][0] = 1.0;
                kernel.ClearAdjoints(space.data());
                kernel.Reverse(space.data());
                one[0].sums_[oi] = static_cast<double>(nPaths) * space[kernel.outputs_[oi]][0];
                for (size_t i = 0; i < paramValues.size(); ++i)
                    one[0].adjs_[oi][i] = static_cast<double>(nPaths) * space[kernel.primalPacks_ + i][0];
            }
            UnpackExtSweepResult(ctx, one, paramValues.size(), out);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

        template <class PackT_>
        bool ExecuteExtJitTyped(const AAD::Jit::Kernel_& kernel,
                                const ExtMarketCtx_& ctx,
                                const Vector_<>& paramValues,
                                ExtSweepResult_* out) {
            if (ctx.totalDim_ == 0) {
                ExecuteExtDeterministicTyped<PackT_>(kernel, ctx, paramValues, out);
                return true;
            }
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nPaths = ctx.config_.simulation_.nPaths_;
            const auto [chunkPaths, nChunks] = PlanParallelAadChunks(nPaths, LANES);
            std::vector<ExtChunkAccum_> chunks(nChunks);
            std::vector<uint8_t> okFlags(nChunks, 0);
            const auto runRange = [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t start = c * chunkPaths;
                    okFlags[c] = ExecuteExtSingleChunk<PackT_>(kernel, ctx, paramValues, start, std::min(chunkPaths, nPaths - start), &chunks[c])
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
            UnpackExtSweepResult(ctx, chunks, paramValues.size(), out);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        void MarkExtOutputsRec(const ExtOutputLayout_& lay,
                               const Rec_& cvaOut,
                               const Rec_& dvaOut,
                               const Rec_& fvaOut,
                               const Rec_& colvaOut,
                               AAD::Jit::RecordScope_* scope) {
            if (lay.hasCva_)
                scope->MarkOutput(cvaOut);
            if (lay.hasDva_)
                scope->MarkOutput(dvaOut);
            if (lay.hasFva_)
                scope->MarkOutput(fvaOut);
            if (lay.hasColva_)
                scope->MarkOutput(colvaOut);
        }

        template <class T_>
        void ApplyExtWwrRange(const ExtMarketCtx_& ctx, size_t obsBegin, size_t obsEnd, ActiveExtState_<T_>* st, T_* cvaOut, T_* dvaOut) {
            if (ctx.wwr_.hasCptyWwr_ && ctx.outLayout_.hasCva_)
                AccumulateWwrCreditRange(ctx, obsBegin, obsEnd, true, st, cvaOut);
            if (ctx.wwr_.hasOwnWwr_ && ctx.outLayout_.hasDva_)
                AccumulateWwrCreditRange(ctx, obsBegin, obsEnd, false, st, dvaOut);
        }

        template <class ModelDataT_>
        AAD::Jit::Kernel_ CompileExtSingleSegment(const ModelDataT_& modelData,
                                                  const ExtMarketCtx_& ctx,
                                                  Vector_<>* paramValues,
                                                  Vector_<String_>* labels) {
            const size_t nSim = ctx.refEngine_.SimDates().size();
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            AAD::GSR_<Rec_> kernel(modelData);
            paramValues->clear();
            *labels = kernel.ParameterLabels();
            for (Rec_* p : kernel.Parameters()) {
                paramValues->push_back(p->PrimalValue());
                *p = scope.MarkInput(p->PrimalValue());
            }
            kernel.ResetAnchorsForRecording();
            ActiveExtState_<Rec_> st;
            InitActiveExtState(ctx, &st);
            MarkExtraActiveInputs(ctx, &scope, true, paramValues, labels, &st);

            ActGsrMemo_<Rec_> memo(kernel);
            const auto steps = BuildActStepsRange(kernel, memo, ctx.refEngine_.SimTimes(), 0, nSim > 0 ? nSim - 1 : 0);
            Vector_<ActObsPlan_<Rec_>> closePlans, marginPlans;
            Vector_<bool> hasMarginPlan;
            BuildExtObsPlans(kernel, memo, ctx, 0, nObs, &closePlans, &marginPlans, &hasMarginPlan);
            const auto bermPlans = BuildActiveBermudanPlans(kernel, memo, ctx, 0, nObs);

            Vector_<Rec_> zVars;
            zVars.reserve(ctx.totalDim_);
            for (size_t d = 0; d < ctx.totalDim_; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const size_t baseDim = ctx.refEngine_.SimDim();
            EvolveGsrAndCsaFxSteps(ctx, steps, AAD::CovarianceFactor(ctx.refEngine_.FactorCorrelations()), 0, nSim > 0 ? nSim - 1 : 0,
                                   [&](size_t idx) -> const Rec_& { return zVars[idx]; },
                                   [&](size_t idx) -> const Rec_& { return zVars[baseDim + idx]; }, &st);
            const auto exInd = EvaluateFrozenBermudanIndicators(ctx, bermPlans, st);
            Rec_ cvaOut(0.0), dvaOut(0.0), fvaOut(0.0), colvaOut(0.0);
            AccumulateExtObsSlice(ctx, closePlans, marginPlans, hasMarginPlan, bermPlans, exInd, 0, nObs, &st, &cvaOut, &dvaOut, &fvaOut, &colvaOut);
            ApplyExtWwrRange(ctx, 0, nObs, &st, &cvaOut, &dvaOut);
            MarkExtOutputsRec(ctx.outLayout_, cvaOut, dvaOut, fvaOut, colvaOut, &scope);
            return AAD::Jit::CompileWide(scope.BuildGraph(), ctx.totalDim_ > 0 ? AAD::Jit::EntryProfile_::AAD_BATCH : AAD::Jit::EntryProfile_::ALL);
        }

        // -------------------- Checkpointed Multi-Segment Extended JIT (Linear + CSA + FX + FVA/ColVA + WWR) --------------------

        struct ExtSegCarrySpec_ {
            Vector_<size_t> gsrSimIndices_;
            Vector_<size_t> fxCsaGroups_;
            Vector_<size_t> activeCsaGroups_;
            Vector_<std::pair<size_t, size_t>> settledCsaPairs_; // (groupIdx, obsIdx) for MPOR lookback
            Vector_<size_t> wwrPosObs_;
            Vector_<size_t> wwrNegObs_;
            bool carrySurvCpty_ = false;
            bool carrySurvOwn_ = false;

            size_t SlotCount(size_t nF) const {
                return gsrSimIndices_.size() * (nF + 1) + fxCsaGroups_.size() + activeCsaGroups_.size() + settledCsaPairs_.size() +
                       wwrPosObs_.size() + wwrNegObs_.size() + static_cast<size_t>(carrySurvCpty_) + static_cast<size_t>(carrySurvOwn_);
            }
        };

        struct CompiledExtSeg_ {
            AAD::Jit::Kernel_ kernel_;
            size_t simBegin_ = 0;
            size_t simEnd_ = 0;
            size_t gsrSegDim_ = 0;
            size_t fxSegDim_ = 0;
            size_t inCarrySlots_ = 0;
            size_t outCarrySlots_ = 0;
        };

        void PushCarryDateIfSimFixed(const ExtMarketCtx_& ctx,
                                     const Date_& payDate,
                                     const Date_& fixDate,
                                     bool hasHist,
                                     const Date_& obsDate,
                                     size_t boundarySimIdx,
                                     std::vector<size_t>* idx) {
            if (!IsCashflowAlive(payDate, obsDate, ctx.config_.paymentBoundary_) || hasHist || fixDate > obsDate ||
                fixDate <= ctx.refEngine_.EvaluationDate())
                return;
            const size_t s = ctx.refEngine_.DateIndex(fixDate);
            if (s <= boundarySimIdx)
                idx->push_back(s);
        }

        void CollectTradeGsrCarryAtObs(const ExtMarketCtx_& ctx, const XvaTrade_& tr, const Date_& obsDate, size_t boundarySimIdx, std::vector<size_t>* idx) {
            for (const auto& flt : tr.floatCoupons_)
                PushCarryDateIfSimFixed(ctx, flt.paymentDate_, flt.fixingDate_, flt.historicalFixing_.has_value(), obsDate, boundarySimIdx, idx);
            for (const auto& fra : tr.fras_)
                PushCarryDateIfSimFixed(ctx, fra.paymentDate_, fra.fixingDate_, fra.historicalFixing_.has_value(), obsDate, boundarySimIdx, idx);
        }

        void CollectSingleOisGsrCarry(const ExtMarketCtx_& ctx,
                                      const OisCouponSpec_& ois,
                                      const Date_& obsDate,
                                      size_t boundarySimIdx,
                                      std::vector<size_t>* idx) {
            const Date_ evalDate = ctx.refEngine_.EvaluationDate();
            auto pushIfLe = [&](const Date_& d) {
                const size_t s = ctx.refEngine_.DateIndex(d);
                if (s <= boundarySimIdx)
                    idx->push_back(s);
            };
            if (CanActOisTelescope(ois, evalDate)) {
                const Date_ rEnd = std::min(obsDate, ois.accrualEnd_);
                if (rEnd > ois.accrualStart_) {
                    pushIfLe(ois.accrualStart_);
                    pushIfLe(rEnd);
                }
                return;
            }
            for (const auto& ob : ois.observations_)
                if (ob.rateStart_ <= obsDate && !ob.historicalFixing_.has_value() && ob.rateStart_ > evalDate)
                    pushIfLe(ob.rateStart_);
        }

        void CollectOisGsrCarryAtObs(const ExtMarketCtx_& ctx, const XvaTrade_& tr, const Date_& obsDate, size_t boundarySimIdx, std::vector<size_t>* idx) {
            for (const auto& ois : tr.oisCoupons_)
                if (IsCashflowAlive(ois.paymentDate_, obsDate, ctx.config_.paymentBoundary_))
                    CollectSingleOisGsrCarry(ctx, ois, obsDate, boundarySimIdx, idx);
        }

        void AppendSortedUnique(std::vector<size_t>* v, Vector_<size_t>* out) {
            std::sort(v->begin(), v->end());
            v->erase(std::unique(v->begin(), v->end()), v->end());
            out->Resize(v->size());
            std::copy(v->begin(), v->end(), out->begin());
        }

        void CollectExtFutureGsrCarry(const ExtMarketCtx_& ctx, size_t obsFrom, size_t boundarySimIdx, Vector_<size_t>* out) {
            std::vector<size_t> idx;
            if (boundarySimIdx > 0)
                idx.push_back(boundarySimIdx);
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            for (size_t o = obsFrom; o < obsDates.size(); ++o)
                for (const auto& tr : ctx.linearTrades_) {
                    CollectTradeGsrCarryAtObs(ctx, tr, obsDates[o], boundarySimIdx, &idx);
                    CollectOisGsrCarryAtObs(ctx, tr, obsDates[o], boundarySimIdx, &idx);
                }
            const auto& co = ctx.config_.clockGrid_.closeoutDateIndex_;
            for (size_t k = 0; k < ctx.wwr_.intervalSimIdx_.size(); ++k)
                if (co[k + 1] >= obsFrom && ctx.wwr_.intervalSimIdx_[k] <= boundarySimIdx)
                    idx.push_back(ctx.wwr_.intervalSimIdx_[k]);
            AppendSortedUnique(&idx, out);
        }

        void CollectWwrBoundaryCarry(const ExtMarketCtx_& ctx, size_t obsEnd, ExtSegCarrySpec_* spec) {
            if (!ctx.wwr_.hasCptyWwr_ && !ctx.wwr_.hasOwnWwr_)
                return;
            const auto& co = ctx.config_.clockGrid_.closeoutDateIndex_;
            std::vector<size_t> posObs, negObs;
            for (size_t k = 0; k + 1 < ctx.config_.clockGrid_.defaultGrid_.size(); ++k) {
                if (co[k + 1] < obsEnd || co[k] >= obsEnd)
                    continue;
                if (ctx.wwr_.hasCptyWwr_)
                    posObs.push_back(co[k]);
                if (ctx.wwr_.hasOwnWwr_)
                    negObs.push_back(co[k]);
            }
            AppendSortedUnique(&posObs, &spec->wwrPosObs_);
            AppendSortedUnique(&negObs, &spec->wwrNegObs_);
            spec->carrySurvCpty_ = ctx.wwr_.hasCptyWwr_;
            spec->carrySurvOwn_ = ctx.wwr_.hasOwnWwr_;
        }

        void CollectCsaBoundaryCarry(const ExtMarketCtx_& ctx, size_t obsEnd, ExtSegCarrySpec_* spec) {
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            for (size_t g = 0; g < ctx.groupings_.size(); ++g) {
                if (!ctx.csaInfos_[g].hasCsa_)
                    continue;
                spec->activeCsaGroups_.push_back(g);
                if (ctx.csaInfos_[g].hasForeignFx_)
                    spec->fxCsaGroups_.push_back(g);
                std::vector<size_t> mporObs;
                for (size_t o = obsEnd; o < nObs; ++o) {
                    const auto eff = ctx.csaInfos_[g].schedule_.effectiveCallObsIndex_[o];
                    if (eff.has_value() && *eff < obsEnd)
                        mporObs.push_back(*eff);
                }
                std::sort(mporObs.begin(), mporObs.end());
                mporObs.erase(std::unique(mporObs.begin(), mporObs.end()), mporObs.end());
                for (const size_t eo : mporObs)
                    spec->settledCsaPairs_.emplace_back(g, eo);
            }
        }

        ExtSegCarrySpec_ BuildExtBoundaryCarry(const ExtMarketCtx_& ctx, size_t obsEnd, size_t simEnd) {
            ExtSegCarrySpec_ spec;
            if (obsEnd >= ctx.config_.clockGrid_.observationDates_.size())
                return spec;
            CollectExtFutureGsrCarry(ctx, obsEnd, simEnd, &spec.gsrSimIndices_);
            CollectCsaBoundaryCarry(ctx, obsEnd, &spec);
            CollectWwrBoundaryCarry(ctx, obsEnd, &spec);
            return spec;
        }

        void MarkCarryPort(AAD::Jit::RecordScope_* scope, bool isInput, Rec_* var) {
            if (isInput)
                *var = scope->MarkInput(0.0);
            else
                scope->MarkOutput(*var);
        }

        void MarkExtWwrCarryPorts(AAD::Jit::RecordScope_* scope, const ExtSegCarrySpec_& spec, bool isInput, ActiveExtState_<Rec_>* st) {
            for (const size_t o : spec.wwrPosObs_)
                MarkCarryPort(scope, isInput, &st->discPosByObs_[o]);
            for (const size_t o : spec.wwrNegObs_)
                MarkCarryPort(scope, isInput, &st->discNegByObs_[o]);
            if (spec.carrySurvCpty_)
                MarkCarryPort(scope, isInput, &st->survCpty_);
            if (spec.carrySurvOwn_)
                MarkCarryPort(scope, isInput, &st->survOwn_);
        }

        void MarkExtCarryPorts(AAD::Jit::RecordScope_* scope,
                               const ExtSegCarrySpec_& spec,
                               size_t nF,
                               size_t boundarySimIdx,
                               bool isInput,
                               ActiveExtState_<Rec_>* st) {
            for (const size_t sIdx : spec.gsrSimIndices_) {
                for (size_t f = 0; f < nF; ++f)
                    MarkCarryPort(scope, isInput, &st->pathStates_[sIdx][f]);
                MarkCarryPort(scope, isInput, &st->pathLogN_[sIdx]);
            }
            for (const size_t g : spec.fxCsaGroups_)
                MarkCarryPort(scope, isInput, &st->csaLogFx_[g][boundarySimIdx]);
            for (const size_t g : spec.activeCsaGroups_)
                MarkCarryPort(scope, isInput, &st->curSettledCsa_[g]);
            for (const auto& [g, o] : spec.settledCsaPairs_)
                MarkCarryPort(scope, isInput, &st->settledCsa_[g][o]);
            MarkExtWwrCarryPorts(scope, spec, isInput, st);
        }

        template <class ModelDataT_>
        CompiledExtSeg_ CompileOneExtSeg(const ModelDataT_& modelData,
                                         const ExtMarketCtx_& ctx,
                                         size_t obsBegin,
                                         size_t obsEnd,
                                         size_t simBegin,
                                         size_t simEnd,
                                         const ExtSegCarrySpec_& inSpec,
                                         const ExtSegCarrySpec_& outSpec,
                                         Vector_<>* paramValues,
                                         Vector_<String_>* labels) {
            const size_t nF = ctx.refEngine_.NumFactors();
            const bool recordMeta = paramValues->empty();
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            AAD::GSR_<Rec_> kernel(modelData);
            if (recordMeta)
                *labels = kernel.ParameterLabels();
            for (Rec_* p : kernel.Parameters()) {
                const double v = p->PrimalValue();
                if (recordMeta)
                    paramValues->push_back(v);
                *p = scope.MarkInput(v);
            }
            kernel.ResetAnchorsForRecording();
            ActiveExtState_<Rec_> st;
            InitActiveExtState(ctx, &st);
            MarkExtraActiveInputs(ctx, &scope, recordMeta, paramValues, labels, &st);
            MarkExtCarryPorts(&scope, inSpec, nF, simBegin, true, &st);

            ActGsrMemo_<Rec_> memo(kernel);
            const auto steps = BuildActStepsRange(kernel, memo, ctx.refEngine_.SimTimes(), simBegin, simEnd);
            Vector_<ActObsPlan_<Rec_>> closePlans, marginPlans;
            Vector_<bool> hasMarginPlan;
            BuildExtObsPlans(kernel, memo, ctx, obsBegin, obsEnd, &closePlans, &marginPlans, &hasMarginPlan);

            const size_t nStepsSeg = simEnd - simBegin;
            const size_t gsrSegDim = nStepsSeg * (nF + 1);
            const size_t nFxStreams = static_cast<size_t>(
                std::count_if(ctx.csaInfos_.begin(), ctx.csaInfos_.end(), [](const auto& i) { return i.fxOrthNormalCount_ > 0; }));
            const size_t fxSegDim = nStepsSeg * nFxStreams;

            Vector_<Rec_> zVars;
            zVars.reserve(gsrSegDim + fxSegDim);
            for (size_t d = 0; d < gsrSegDim + fxSegDim; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            EvolveGsrAndCsaFxSteps(ctx, steps, AAD::CovarianceFactor(ctx.refEngine_.FactorCorrelations()), simBegin, simEnd,
                                   [&](size_t idx) -> const Rec_& { return zVars[idx]; },
                                   [&](size_t idx) -> const Rec_& { return zVars[gsrSegDim + idx]; }, &st);

            Vector_<ActiveBermudanPlans_<Rec_>> emptyBerms;
            Vector_<Vector_<Rec_>> emptyInd;
            Rec_ cvaOut(0.0), dvaOut(0.0), fvaOut(0.0), colvaOut(0.0);
            AccumulateExtObsSlice(ctx, closePlans, marginPlans, hasMarginPlan, emptyBerms, emptyInd, obsBegin, obsEnd, &st, &cvaOut, &dvaOut, &fvaOut,
                                  &colvaOut);
            ApplyExtWwrRange(ctx, obsBegin, obsEnd, &st, &cvaOut, &dvaOut);
            MarkExtOutputsRec(ctx.outLayout_, cvaOut, dvaOut, fvaOut, colvaOut, &scope);
            MarkExtCarryPorts(&scope, outSpec, nF, simEnd, false, &st);
            return {scope.CompileWide(), simBegin, simEnd, gsrSegDim, fxSegDim, inSpec.SlotCount(nF), outSpec.SlotCount(nF)};
        }

        template <class PackT_>
        void CopyExtSegNormals(const ExtMarketCtx_& ctx,
                               const CompiledExtSeg_& seg,
                               size_t nParams,
                               const PackT_* normPackBase,
                               std::vector<PackT_>* sp) {
            const size_t stride = ctx.refEngine_.NumFactors() + 1;
            const size_t dstBase = nParams + seg.inCarrySlots_;
            for (size_t d = 0; d < seg.gsrSegDim_; ++d)
                (*sp)[dstBase + d] = normPackBase[seg.simBegin_ * stride + d];
            size_t fxDst = dstBase + seg.gsrSegDim_;
            const size_t nStepsSeg = seg.simEnd_ - seg.simBegin_;
            for (const auto& info : ctx.csaInfos_) {
                if (info.fxOrthNormalCount_ == 0)
                    continue;
                for (size_t s = 0; s < nStepsSeg; ++s)
                    (*sp)[fxDst++] = normPackBase[info.fxOrthNormalOffset_ + seg.simBegin_ + s];
            }
        }

        template <class PackT_>
        void ForwardExtSegPack(const std::vector<CompiledExtSeg_>& segs,
                               const ExtMarketCtx_& ctx,
                               size_t nParams,
                               const PackT_* normBase,
                               size_t liveLanes,
                               std::vector<std::vector<PackT_>>* spaces,
                               ExtChunkAccum_* out) {
            const size_t nOut = ctx.outLayout_.nOutputs_;
            for (size_t s = 0; s < segs.size(); ++s) {
                const auto& seg = segs[s];
                auto& sp = (*spaces)[s];
                if (s > 0) {
                    const auto& prev = segs[s - 1];
                    for (size_t c = 0; c < seg.inCarrySlots_; ++c)
                        sp[nParams + c] = (*spaces)[s - 1][prev.kernel_.outputs_[nOut + c]];
                    seg.kernel_.Prepare(sp.data());
                }
                CopyExtSegNormals(ctx, seg, nParams, normBase, &sp);
                seg.kernel_.Forward(sp.data());
                for (size_t oi = 0; oi < nOut; ++oi)
                    for (size_t l = 0; l < liveLanes; ++l)
                        out->sums_[oi] += sp[seg.kernel_.outputs_[oi]][l];
            }
        }

        template <class PackT_>
        void ReverseExtSegPack(const std::vector<CompiledExtSeg_>& segs,
                               size_t nOut,
                               size_t nParams,
                               size_t liveLanes,
                               std::vector<std::vector<PackT_>>* spaces,
                               ExtChunkAccum_* out) {
            for (size_t oi = 0; oi < nOut; ++oi) {
                std::vector<PackT_> carryAdj;
                for (size_t s = segs.size(); s-- > 0;) {
                    const auto& seg = segs[s];
                    auto& sp = (*spaces)[s];
                    seg.kernel_.ClearSeeds(sp.data());
                    for (size_t l = 0; l < liveLanes; ++l)
                        sp[seg.kernel_.outputSeeds_[oi]][l] = 1.0;
                    for (size_t c = 0; c < seg.outCarrySlots_; ++c)
                        sp[seg.kernel_.outputSeeds_[nOut + c]] = carryAdj[c];
                    seg.kernel_.ClearAdjoints(sp.data());
                    seg.kernel_.Reverse(sp.data());
                    for (size_t l = 0; l < liveLanes; ++l)
                        for (size_t i = 0; i < nParams; ++i)
                            out->adjs_[oi][i] += sp[seg.kernel_.primalPacks_ + i][l];
                    carryAdj.resize(seg.inCarrySlots_);
                    for (size_t c = 0; c < seg.inCarrySlots_; ++c)
                        carryAdj[c] = sp[seg.kernel_.primalPacks_ + nParams + c];
                }
            }
        }

        template <class PackT_>
        void RunExtSegmentedChunk(const std::vector<CompiledExtSeg_>& segs,
                                  const ExtMarketCtx_& ctx,
                                  const Vector_<>& paramValues,
                                  size_t pathStart,
                                  size_t pathCount,
                                  ExtChunkAccum_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramValues.size();
            const size_t nOut = ctx.outLayout_.nOutputs_;
            out->sums_ = Vector_<>(nOut, 0.0);
            out->adjs_ = Vector_<Vector_<>>(nOut, Vector_<>(nParams, 0.0));
            std::vector<std::vector<PackT_>> spaces(segs.size());
            for (size_t s = 0; s < segs.size(); ++s) {
                spaces[s].resize(segs[s].kernel_.workspacePacks_);
                for (size_t i = 0; i < nParams; ++i)
                    spaces[s][i].fill(paramValues[i]);
                if (s == 0)
                    segs[s].kernel_.Prepare(spaces[s].data());
            }
            const size_t fullPacks = pathCount / LANES;
            const size_t remPaths = pathCount % LANES;
            std::vector<PackT_> tile(fullPacks * ctx.totalDim_), tailTile(remPaths > 0 ? ctx.totalDim_ : 0);
            FillExtChunkNormalTiles(ctx, pathStart, fullPacks, remPaths, &tile, &tailTile);
            for (size_t pk = 0; pk < fullPacks; ++pk) {
                ForwardExtSegPack(segs, ctx, nParams, tile.data() + pk * ctx.totalDim_, LANES, &spaces, out);
                ReverseExtSegPack(segs, nOut, nParams, LANES, &spaces, out);
            }
            if (remPaths > 0) {
                ForwardExtSegPack(segs, ctx, nParams, tailTile.data(), remPaths, &spaces, out);
                ReverseExtSegPack(segs, nOut, nParams, remPaths, &spaces, out);
            }
        }

        template <class PackT_>
        void ExecuteExtSegmentedTyped(const std::vector<CompiledExtSeg_>& segs,
                                      const ExtMarketCtx_& ctx,
                                      const Vector_<>& paramValues,
                                      ExtSweepResult_* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nPaths = ctx.config_.simulation_.nPaths_;
            const auto [chunkPaths, nChunks] = PlanParallelAadChunks(nPaths, LANES);
            std::vector<ExtChunkAccum_> chunks(nChunks);
            const auto runRange = [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t start = c * chunkPaths;
                    RunExtSegmentedChunk<PackT_>(segs, ctx, paramValues, start, std::min(chunkPaths, nPaths - start), &chunks[c]);
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            UnpackExtSweepResult(ctx, chunks, paramValues.size(), out);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

        template <class ModelDataT_>
        std::vector<CompiledExtSeg_> CompileExtSegChain(const ModelDataT_& modelData,
                                                        const ExtMarketCtx_& ctx,
                                                        size_t cap,
                                                        Vector_<>* paramValues,
                                                        Vector_<String_>* labels) {
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            std::vector<CompiledExtSeg_> segs;
            size_t obsBegin = 0, simBegin = 0;
            ExtSegCarrySpec_ inCarry;
            while (obsBegin < nObs) {
                const size_t obsEnd = std::min(nObs, obsBegin + cap);
                const size_t simEnd = obsEnd < nObs ? ctx.refEngine_.DateIndex(obsDates[obsEnd - 1]) : (ctx.refEngine_.SimDates().size() - 1);
                const auto outCarry = BuildExtBoundaryCarry(ctx, obsEnd, simEnd);
                segs.push_back(CompileOneExtSeg(modelData, ctx, obsBegin, obsEnd, simBegin, simEnd, inCarry, outCarry, paramValues, labels));
                obsBegin = obsEnd;
                simBegin = simEnd;
                inCarry = outCarry;
            }
            return segs;
        }

        void ExecuteCompiledExtSegs(const std::vector<CompiledExtSeg_>& segs,
                                    const ExtMarketCtx_& ctx,
                                    const Vector_<>& paramValues,
                                    Vector_<String_>&& labels,
                                    double compileSec,
                                    ExtSweepResult_* out) {
            size_t totalBytes = 0;
            for (const auto& s : segs)
                totalBytes += s.kernel_.codeBytes_;
            const size_t lanes = segs.front().kernel_.lanes_;
            if (lanes == 8)
                ExecuteExtSegmentedTyped<AAD::Jit::Pack512_>(segs, ctx, paramValues, out);
            else
                ExecuteExtSegmentedTyped<AAD::Jit::Pack_>(segs, ctx, paramValues, out);
            out->labels_ = std::move(labels);
            out->diagnostics_ = {true, lanes, totalBytes, compileSec, AAD::CurrentEngine(), String_(), segs.size()};
        }

        template <class ModelDataT_>
        bool TryRunExtSegmentedJit(const ModelDataT_& modelData, const ExtMarketCtx_& ctx, ExtSweepResult_* out) {
            if (!ctx.bermudans_.empty())
                return false;
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            size_t cap = ctx.riskSettings_.maxObsPerSegment_ > 0 ? ctx.riskSettings_.maxObsPerSegment_ : std::max<size_t>(1, nObs / 2);
            const auto t0 = std::chrono::steady_clock::now();
            while (cap >= 1) {
                try {
                    Vector_<> paramValues;
                    Vector_<String_> labels;
                    const auto segs = CompileExtSegChain(modelData, ctx, cap, &paramValues, &labels);
                    const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    ExecuteCompiledExtSegs(segs, ctx, paramValues, std::move(labels), compileSec, out);
                    return true;
                } catch (const AAD::Jit::Unsupported_& e) {
                    if (cap == 1) {
                        out->diagnostics_.fallbackReason_ = e.reason_;
                        return false;
                    }
                    cap = std::max<size_t>(1, cap / 2);
                } catch (...) {
                    out->diagnostics_.fallbackReason_ = "Extended segmented JIT compilation exception";
                    return false;
                }
            }
            return false;
        }

        void CollectTapeExtraParamPtrs(const ExtMarketCtx_& ctx, ActiveExtState_<Number_>* st, Vector_<Number_*>* allParams) {
            for (size_t g = 0; g < ctx.groupings_.size(); ++g)
                if (ctx.csaInfos_[g].hasForeignFx_) {
                    allParams->push_back(&st->fxSpots_[g]);
                    allParams->push_back(&st->fxForRates_[g]);
                    allParams->push_back(&st->fxVols_[g]);
                }
            for (auto& b : st->cptyWwrBeta_)
                allParams->push_back(&b);
            for (auto& b : st->ownWwrBeta_)
                allParams->push_back(&b);
        }

        void DrawExtTapePathNormals(const ExtMarketCtx_& ctx,
                                    Random_* baseGen,
                                    const std::vector<std::unique_ptr<Random_>>& fxGens,
                                    Vector_<>* normals) {
            Vector_<> subDraw;
            if (baseGen != nullptr) {
                subDraw.Resize(ctx.refEngine_.SimDim());
                baseGen->FillNormal(&subDraw);
                std::copy(subDraw.begin(), subDraw.end(), normals->begin());
            }
            for (size_t g = 0; g < ctx.groupings_.size(); ++g) {
                if (!fxGens[g])
                    continue;
                subDraw.Resize(ctx.csaInfos_[g].fxOrthNormalCount_);
                fxGens[g]->FillNormal(&subDraw);
                std::copy(subDraw.begin(), subDraw.end(), normals->begin() + static_cast<ptrdiff_t>(ctx.csaInfos_[g].fxOrthNormalOffset_));
            }
        }

        Number_ SelectExtTapeOutput(const ExtOutputLayout_& lay,
                                    size_t outIdx,
                                    const Number_& cvaOut,
                                    const Number_& dvaOut,
                                    const Number_& fvaOut,
                                    const Number_& colvaOut) {
            Vector_<Number_> outs;
            if (lay.hasCva_)
                outs.push_back(cvaOut);
            if (lay.hasDva_)
                outs.push_back(dvaOut);
            if (lay.hasFva_)
                outs.push_back(fvaOut);
            if (lay.hasColva_)
                outs.push_back(colvaOut);
            return outs[outIdx];
        }

        void ResetExtTapePathState(const ExtMarketCtx_& ctx, ActiveExtState_<Number_>* st) {
            std::fill(st->pathStates_[0].begin(), st->pathStates_[0].end(), Number_(0.0));
            st->pathLogN_[0] = Number_(0.0);
            st->survCpty_ = Number_(1.0);
            st->survOwn_ = Number_(1.0);
            for (size_t g = 0; g < ctx.groupings_.size(); ++g)
                if (ctx.csaInfos_[g].hasCsa_)
                    st->curSettledCsa_[g] = Number_(ctx.csaInfos_[g].terms_.initialBalance_);
        }

        double RunExtTapePathsLoop(const ExtMarketCtx_& ctx,
                                   const Vector_<ActStep_<Number_>>& steps,
                                   const Vector_<ActObsPlan_<Number_>>& closePlans,
                                   const Vector_<ActObsPlan_<Number_>>& marginPlans,
                                   const Vector_<bool>& hasMarginPlan,
                                   const Vector_<ActiveBermudanPlans_<Number_>>& bermPlans,
                                   const Matrix_<>& corrLower,
                                   size_t outIdx,
                                   ActiveExtState_<Number_>* st) {
            const size_t nSim = ctx.refEngine_.SimDates().size();
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            const size_t baseDim = ctx.refEngine_.SimDim();
            auto baseGen = baseDim > 0 ? CreateGsrRiskGenerator(ctx.config_.simulation_, baseDim, ctx.config_.simulation_.pathOffset_) : nullptr;
            std::vector<std::unique_ptr<Random_>> fxGens(ctx.groupings_.size());
            for (size_t g = 0; g < ctx.groupings_.size(); ++g)
                if (ctx.csaInfos_[g].fxOrthNormalCount_ > 0)
                    fxGens[g] = CreateCsaFxGenerator(ctx.config_.simulation_, ctx.csaInfos_[g].terms_.fxSpec_->seedOffset_,
                                                     ctx.csaInfos_[g].fxOrthNormalCount_, ctx.config_.simulation_.pathOffset_);
            Vector_<> normals(ctx.totalDim_, 0.0);
            double totalPrimal = 0.0;
            for (size_t p = 0; p < ctx.config_.simulation_.nPaths_; ++p) {
                DrawExtTapePathNormals(ctx, baseGen.get(), fxGens, &normals);
                ResetExtTapePathState(ctx, st);
                EvolveGsrAndCsaFxSteps(ctx, steps, corrLower, 0, nSim > 0 ? nSim - 1 : 0, [&](size_t idx) { return Number_(normals[idx]); },
                                       [&](size_t idx) { return Number_(normals[baseDim + idx]); }, st);
                const auto exInd = EvaluateFrozenBermudanIndicators(ctx, bermPlans, *st);
                Number_ cvaOut(0.0), dvaOut(0.0), fvaOut(0.0), colvaOut(0.0);
                AccumulateExtObsSlice(ctx, closePlans, marginPlans, hasMarginPlan, bermPlans, exInd, 0, nObs, st, &cvaOut, &dvaOut, &fvaOut,
                                      &colvaOut);
                ApplyExtWwrRange(ctx, 0, nObs, st, &cvaOut, &dvaOut);
                const Number_ tgt = SelectExtTapeOutput(ctx.outLayout_, outIdx, cvaOut, dvaOut, fvaOut, colvaOut);
                totalPrimal += ctx.seedWeight_ * Value(tgt);
                if (!tgt.IsPassive()) {
                    Adjoint(tgt) = ctx.seedWeight_;
                    PropagateToMark(*Tape());
                }
                RewindToMark(*Tape());
            }
            return totalPrimal;
        }

        template <class ModelDataT_>
        void RunExtTapeOneSide(const ModelDataT_& modelData,
                               const ExtMarketCtx_& ctx,
                               const Matrix_<>& corrLower,
                               size_t outIdx,
                               double* valOut,
                               Vector_<>* sensOut,
                               Vector_<String_>* labelsOut) {
            const size_t nSim = ctx.refEngine_.SimDates().size();
            const size_t nObs = ctx.config_.clockGrid_.observationDates_.size();
            Clear(*Tape());
            AAD::GSR_<Number_> kernel(modelData);
            Vector_<Number_*> allParams;
            Vector_<String_> labels = kernel.ParameterLabels();
            for (Number_* p : kernel.Parameters()) {
                PutOnTape(*p);
                allParams.push_back(p);
            }
            ActiveExtState_<Number_> st;
            InitActiveExtState(ctx, &st);
            MarkExtraActiveInputs(ctx, nullptr, true, nullptr, &labels, &st);
            CollectTapeExtraParamPtrs(ctx, &st, &allParams);
            NewRecording(*Tape());
            kernel.ResetAnchorsForRecording();
            ActGsrMemo_<Number_> memo(kernel);
            const auto steps = BuildActStepsRange(kernel, memo, ctx.refEngine_.SimTimes(), 0, nSim > 0 ? nSim - 1 : 0);
            Vector_<ActObsPlan_<Number_>> closePlans, marginPlans;
            Vector_<bool> hasMarginPlan;
            BuildExtObsPlans(kernel, memo, ctx, 0, nObs, &closePlans, &marginPlans, &hasMarginPlan);
            const auto bermPlans = BuildActiveBermudanPlans(kernel, memo, ctx, 0, nObs);
            Mark(*Tape());
            *valOut = RunExtTapePathsLoop(ctx, steps, closePlans, marginPlans, hasMarginPlan, bermPlans, corrLower, outIdx, &st);
            PropagateMarkToStart(*Tape());
            sensOut->Resize(allParams.size());
            for (size_t i = 0; i < allParams.size(); ++i)
                (*sensOut)[i] = Adjoint(*allParams[i]);
            if (labelsOut->empty())
                *labelsOut = std::move(labels);
        }

        template <class ModelDataT_>
        void RunExtTapeFallback(const ModelDataT_& modelData, const ExtMarketCtx_& ctx, ExtSweepResult_* out) {
            const Matrix_<> corrLower = AAD::CovarianceFactor(ctx.refEngine_.FactorCorrelations());
            size_t oi = 0;
            if (ctx.outLayout_.hasCva_)
                RunExtTapeOneSide(modelData, ctx, corrLower, oi++, &out->cva_, &out->cvaSens_, &out->labels_);
            if (ctx.outLayout_.hasDva_)
                RunExtTapeOneSide(modelData, ctx, corrLower, oi++, &out->dva_, &out->dvaSens_, &out->labels_);
            if (ctx.outLayout_.hasFva_)
                RunExtTapeOneSide(modelData, ctx, corrLower, oi++, &out->fva_, &out->fvaSens_, &out->labels_);
            if (ctx.outLayout_.hasColva_)
                RunExtTapeOneSide(modelData, ctx, corrLower, oi++, &out->colva_, &out->colvaSens_, &out->labels_);
            out->diagnostics_.usedCompiledJit_ = false;
            out->diagnostics_.aadEngine_ = AAD::CurrentEngine();
        }

        void PopulateTotalXvaFromSweep(const XvaEvaluationConfig_& config, const ExtSweepResult_& sweep, XvaMarketRiskResult_* res) {
            res->cva_ = sweep.cva_;
            res->dva_ = sweep.dva_;
            res->fva_ = sweep.fva_;
            res->colva_ = sweep.colva_;
            res->parameterLabels_ = sweep.labels_;
            res->cvaSensitivities_ = sweep.cvaSens_;
            res->dvaSensitivities_ = sweep.dvaSens_;
            res->fvaSensitivities_ = sweep.fvaSens_;
            res->colvaSensitivities_ = sweep.colvaSens_;
            res->aadDiagnostics_ = sweep.diagnostics_;
            const double valSign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? 1.0 : -1.0;
            res->totalXvaValueImpact_ = valSign * (res->cva_ + res->dva_ + res->fva_ + res->colva_);
            const size_t nP = res->parameterLabels_.size();
            res->totalXvaSensitivities_ = Vector_<>(nP, 0.0);
            auto addInto = [&](const Vector_<>& v) {
                for (size_t i = 0; i < v.size(); ++i)
                    res->totalXvaSensitivities_[i] += valSign * v[i];
            };
            addInto(res->cvaSensitivities_);
            addInto(res->dvaSensitivities_);
            addInto(res->fvaSensitivities_);
            addInto(res->colvaSensitivities_);
        }

        GSRModelData_ BumpModel1F(const GSRModelData_& model, size_t idx, double delta) {
            const auto& c = *model.curve_;
            const auto& v = *model.vol_;
            Vector_<> dLog = c.discountLogDF_;
            Matrix_<> pLog = c.projectionLogDF_;
            Vector_<> gV = v.gValues_, hV = v.hValues_;
            const size_t nD = dLog.size() - 1;
            const size_t nPR = c.nodeDates_.size() - 1;
            const size_t nPT = c.projectionTenors_.size() * nPR;
            if (idx < nD)
                dLog[1 + idx] += delta;
            else if (idx < nD + nPT)
                pLog(static_cast<int>((idx - nD) / nPR), static_cast<int>(1 + ((idx - nD) % nPR))) += delta;
            else if (idx < nD + nPT + gV.size())
                gV[idx - nD - nPT] += delta;
            else
                hV[idx - nD - nPT - gV.size()] += delta;
            return {model.name_,
                    Handle_<GSRCurveData_>(new GSRCurveData_(c.name_, c.evaluationDate_, c.currency_, c.nodeDates_, dLog, c.projectionTenors_, pLog)),
                    Handle_<GSRVolData_>(new GSRVolData_(v.name_, v.gKnotDates_, gV, v.hKnotDates_, hV))};
        }

        MultiFactorGSRModelData_ BumpModelMF(const MultiFactorGSRModelData_& model, size_t idx, double delta) {
            const auto& c = *model.curve_;
            const auto& v = *model.vol_;
            Vector_<> dLog = c.discountLogDF_;
            Matrix_<> pLog = c.projectionLogDF_;
            Matrix_<> gV = v.gValues_, hV = v.hValues_;
            const size_t nD = dLog.size() - 1;
            const size_t nPR = c.nodeDates_.size() - 1;
            const size_t nPT = c.projectionTenors_.size() * nPR;
            const size_t nGC = v.gKnotDates_.size(), nGT = v.factorNames_.size() * nGC, nHC = v.hKnotDates_.size();
            if (idx < nD)
                dLog[1 + idx] += delta;
            else if (idx < nD + nPT)
                pLog(static_cast<int>((idx - nD) / nPR), static_cast<int>(1 + ((idx - nD) % nPR))) += delta;
            else if (idx < nD + nPT + nGT)
                gV(static_cast<int>((idx - nD - nPT) / nGC), static_cast<int>((idx - nD - nPT) % nGC)) += delta;
            else
                hV(static_cast<int>((idx - nD - nPT - nGT) / nHC), static_cast<int>((idx - nD - nPT - nGT) % nHC)) += delta;
            return {model.name_,
                    Handle_<GSRCurveData_>(new GSRCurveData_(c.name_, c.evaluationDate_, c.currency_, c.nodeDates_, dLog, c.projectionTenors_, pLog)),
                    Handle_<MultiFactorGSRVolData_>(
                        new MultiFactorGSRVolData_(v.name_, v.factorNames_, v.gKnotDates_, gV, v.hKnotDates_, hV, v.correlations_))};
        }

        template <class ModelDataT_>
        XvaMarketRiskResult_ RunExtendedRiskImpl(const ModelDataT_& model,
                                                 const Vector_<XvaTrade_>& linearTrades,
                                                 const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                 const XvaEvaluationConfig_& config,
                                                 const XvaMarketRiskSettings_& riskSettings,
                                                 const CalibratedWwrMultipliers_* fixedWwr = nullptr);

        template <class ModelDataT_>
        void VerifyExtWithFiniteDiff(const ModelDataT_& model,
                                     const Vector_<XvaTrade_>& linearTrades,
                                     const Vector_<BermudanSwaptionSpec_>& bermudans,
                                     const XvaEvaluationConfig_& config,
                                     const XvaMarketRiskSettings_& riskSettings,
                                     const CalibratedWwrMultipliers_& fixedWwr,
                                     size_t nModelParams,
                                     XvaMarketRiskResult_* res) {
            if (!riskSettings.verifyWithFiniteDiff_ || !config.counterpartyCredit_.has_value())
                return;
            auto cvaCfg = config;
            cvaCfg.ownCredit_.reset();
            auto primalSettings = riskSettings;
            primalSettings.verifyWithFiniteDiff_ = false;
            primalSettings.fundingCapital_.reset();
            const size_t nCheck = std::min(riskSettings.maxFdChecks_, std::min(nModelParams, res->cvaSensitivities_.size()));
            const double h = riskSettings.fdBump_;
            for (size_t i = 0; i < nCheck; ++i) {
                auto evalWith = [&](double d) {
                    if constexpr (std::is_same_v<ModelDataT_, GSRModelData_>)
                        return RunExtendedRiskImpl(BumpModel1F(model, i, d), linearTrades, bermudans, cvaCfg, primalSettings, &fixedWwr).cva_;
                    else
                        return RunExtendedRiskImpl(BumpModelMF(model, i, d), linearTrades, bermudans, cvaCfg, primalSettings, &fixedWwr).cva_;
                };
                const double fd = (evalWith(h) - evalWith(-h)) / (2.0 * h);
                const double absErr = std::abs(res->cvaSensitivities_[i] - fd);
                res->maxFdCvaAbsError_ = std::max(res->maxFdCvaAbsError_, absErr);
                res->maxFdCvaRelError_ = std::max(res->maxFdCvaRelError_, absErr / std::max(1.0, std::abs(fd)));
            }
        }

        template <class ModelDataT_>
        Vector_<PreparedBermudanForRisk_> PrepareBermudansForRisk(const ModelDataT_& model,
                                                                  const GsrPathEngine_& refEngine,
                                                                  const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                  const Vector_<size_t>& bermToNs,
                                                                  const XvaEvaluationConfig_& config) {
            Vector_<PreparedBermudanForRisk_> out(bermudans.size());
            for (size_t b = 0; b < bermudans.size(); ++b) {
                out[b].spec_ = &bermudans[b];
                out[b].nsIdx_ = bermToNs[b];
                if constexpr (std::is_same_v<ModelDataT_, GSRModelData_>)
                    out[b].policy_ = TrainBermudanPolicy1F(model, bermudans[b], config);
                else
                    out[b].policy_ = TrainBermudanPolicyMF(model, bermudans[b], config);
                out[b].exSimIdx_.Resize(bermudans[b].exerciseDates_.size());
                for (size_t j = 0; j < bermudans[b].exerciseDates_.size(); ++j)
                    out[b].exSimIdx_[j] = refEngine.DateIndex(bermudans[b].exerciseDates_[j]);
            }
            return out;
        }

        template <class ModelDataT_>
        bool TryRunExtSingleSegJit(const ModelDataT_& model, const ExtMarketCtx_& ctx, ExtSweepResult_* sweep) {
            const auto t0 = std::chrono::steady_clock::now();
            Vector_<> paramValues;
            Vector_<String_> labels;
            const AAD::Jit::Kernel_ compiled = CompileExtSingleSegment(model, ctx, &paramValues, &labels);
            const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const bool ok = compiled.lanes_ == 8 ? ExecuteExtJitTyped<AAD::Jit::Pack512_>(compiled, ctx, paramValues, sweep)
                                                 : ExecuteExtJitTyped<AAD::Jit::Pack_>(compiled, ctx, paramValues, sweep);
            if (!ok) {
                sweep->diagnostics_.fallbackReason_ = "JIT runtime guard triggered";
                return false;
            }
            sweep->labels_ = std::move(labels);
            sweep->diagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
            return true;
        }

        bool ShouldForceExtSegmented(const ExtMarketCtx_& ctx) {
            return ctx.bermudans_.empty() && ctx.riskSettings_.maxObsPerSegment_ > 0 &&
                   ctx.riskSettings_.maxObsPerSegment_ < ctx.config_.clockGrid_.observationDates_.size();
        }

        template <class ModelDataT_>
        bool TryExecuteExtJit(const ModelDataT_& model, const ExtMarketCtx_& ctx, ExtSweepResult_* sweep) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                sweep->diagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            if (ShouldForceExtSegmented(ctx))
                return TryRunExtSegmentedJit(model, ctx, sweep);
            try {
                return TryRunExtSingleSegJit(model, ctx, sweep);
            } catch (const AAD::Jit::Unsupported_& e) {
                if (TryRunExtSegmentedJit(model, ctx, sweep))
                    return true;
                sweep->diagnostics_.fallbackReason_ = e.reason_;
            } catch (...) {
                sweep->diagnostics_.fallbackReason_ = "Extended JIT compilation exception";
            }
            return false;
        }

        Vector_<NettingSetGrouping_> BuildExtTradeGroupings(const Vector_<XvaTrade_>& linearTrades,
                                                            const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                            const Date_& valDate,
                                                            Vector_<size_t>* linearToNs,
                                                            Vector_<size_t>* bermToNs) {
            Vector_<String_> tradeIds, nsIds;
            for (const auto& t : linearTrades) {
                tradeIds.push_back(t.tradeId_);
                nsIds.push_back(t.nettingSetId_);
            }
            for (const auto& b : bermudans) {
                b.Validate(valDate);
                tradeIds.push_back(b.tradeId_);
                nsIds.push_back(b.nettingSetId_);
            }
            const auto groupings = BuildNettingSetGroupings(tradeIds, nsIds);
            *linearToNs = Vector_<size_t>(linearTrades.size(), 0);
            *bermToNs = Vector_<size_t>(bermudans.size(), 0);
            for (size_t g = 0; g < groupings.size(); ++g)
                for (const size_t idx : groupings[g].tradeIndices_)
                    (idx < linearTrades.size() ? (*linearToNs)[idx] : (*bermToNs)[idx - linearTrades.size()]) = g;
            return groupings;
        }

        ExtOutputLayout_ BuildExtOutputLayout(const XvaEvaluationConfig_& config, const FundingObsWeights_& fundingW) {
            const bool c = config.counterpartyCredit_.has_value();
            const bool d = config.ownCredit_.has_value();
            const size_t n =
                static_cast<size_t>(c) + static_cast<size_t>(d) + static_cast<size_t>(fundingW.hasFva_) + static_cast<size_t>(fundingW.hasColva_);
            return {c, d, fundingW.hasFva_, fundingW.hasColva_, n};
        }

        void ValidateExtRiskInputs(const Vector_<XvaTrade_>& linearTrades,
                                   const Vector_<BermudanSwaptionSpec_>& bermudans,
                                   const XvaEvaluationConfig_& config,
                                   const XvaMarketRiskSettings_& riskSettings) {
            config.Validate();
            REQUIRE(!linearTrades.empty() || !bermudans.empty(), "InvalidXvaMarketRisk: trades must be non-empty");
            REQUIRE(riskSettings.smoothEpsilon_ >= 0.0 && riskSettings.csaSmoothEpsilon_ >= 0.0 && riskSettings.fdBump_ > 0.0,
                    "InvalidXvaMarketRiskSettings");
        }

        template <class ModelDataT_>
        XvaMarketRiskResult_ RunExtendedRiskImpl(const ModelDataT_& model,
                                                 const Vector_<XvaTrade_>& linearTrades,
                                                 const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                 const XvaEvaluationConfig_& config,
                                                 const XvaMarketRiskSettings_& riskSettings,
                                                 const CalibratedWwrMultipliers_* fixedWwr) {
            ValidateExtRiskInputs(linearTrades, bermudans, config, riskSettings);
            const Date_ valDate = config.clockGrid_.valuationDate_;
            Vector_<size_t> linearToNs, bermToNs;
            const auto groupings = BuildExtTradeGroupings(linearTrades, bermudans, valDate, &linearToNs, &bermToNs);
            const auto reqDates = bermudans.empty()
                                      ? CollectRequiredSimulationDates(linearTrades, config.clockGrid_.observationDates_, valDate)
                                      : CollectRequiredSimulationDates(linearTrades, bermudans, config.clockGrid_.observationDates_, valDate);
            const GsrPathEngine_ refEngine(model, reqDates, config.simulation_, config.paymentBoundary_);
            const auto prepBerms = PrepareBermudansForRisk(model, refEngine, bermudans, bermToNs, config);
            size_t totalDim = 0;
            const size_t nSimSteps = refEngine.SimDates().size() > 1 ? refEngine.SimDates().size() - 1 : 0;
            const auto csaInfos = BuildNsCsaRiskInfos(config, groupings, linearTrades, refEngine.FactorCorrelations(), nSimSteps, refEngine.SimDim(),
                                                      &totalDim);
            const auto cvaW = ComputeObsCreditW(config, true);
            const auto dvaW = ComputeObsCreditW(config, false);
            const auto fundingW = BuildFundingObsWeights(config, groupings, riskSettings.fundingCapital_);
            const auto wwr = fixedWwr != nullptr ? *fixedWwr : PrepareCalibratedWwr(refEngine, config, riskSettings.wwrCoupling_);
            const ExtOutputLayout_ outLayout = BuildExtOutputLayout(config, fundingW);
            const double seedWeight =
                (config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0) / static_cast<double>(config.simulation_.nPaths_);
            const bool anyCsa = std::any_of(csaInfos.begin(), csaInfos.end(), [](const auto& i) { return i.hasCsa_; });
            const bool anyForeignFx = std::any_of(csaInfos.begin(), csaInfos.end(), [](const auto& i) { return i.hasForeignFx_; });
            const ExtMarketCtx_ ctx{refEngine, linearTrades, linearToNs, prepBerms, groupings, csaInfos, cvaW,      dvaW,   fundingW,
                                    wwr,       config,       riskSettings, outLayout, totalDim, seedWeight, anyCsa, anyForeignFx};
            if (outLayout.nOutputs_ == 0)
                return {};
            ExtSweepResult_ sweep;
            if (!TryExecuteExtJit(model, ctx, &sweep))
                RunExtTapeFallback(model, ctx, &sweep);
            XvaMarketRiskResult_ res;
            PopulateTotalXvaFromSweep(config, sweep, &res);
            VerifyExtWithFiniteDiff(model, linearTrades, bermudans, config, riskSettings, wwr, AAD::GSR_<double>(model).ParameterLabels().size(), &res);
            return res;
        }
    } // namespace

    XvaMarketRiskResult_ EvaluateGsrExtendedMarketRisk1F(const GSRModelData_& model,
                                                         const Vector_<XvaTrade_>& trades,
                                                         const XvaEvaluationConfig_& config,
                                                         const XvaMarketRiskSettings_& riskSettings) {
        return RunExtendedRiskImpl(model, trades, {}, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluateGsrExtendedMarketRiskMF(const MultiFactorGSRModelData_& model,
                                                         const Vector_<XvaTrade_>& trades,
                                                         const XvaEvaluationConfig_& config,
                                                         const XvaMarketRiskSettings_& riskSettings) {
        return RunExtendedRiskImpl(model, trades, {}, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluateBermudanMarketRisk1F(const GSRModelData_& model,
                                                      const Vector_<XvaTrade_>& linearTrades,
                                                      const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                      const XvaEvaluationConfig_& config,
                                                      const XvaMarketRiskSettings_& riskSettings) {
        return RunExtendedRiskImpl(model, linearTrades, bermudans, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluateBermudanMarketRiskMF(const MultiFactorGSRModelData_& model,
                                                      const Vector_<XvaTrade_>& linearTrades,
                                                      const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                      const XvaEvaluationConfig_& config,
                                                      const XvaMarketRiskSettings_& riskSettings) {
        return RunExtendedRiskImpl(model, linearTrades, bermudans, config, riskSettings);
    }
} // namespace Dal::Xva::Detail
