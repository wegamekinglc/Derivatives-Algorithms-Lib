#include <dal/platform/platform.hpp>

#include <chrono>
#include <optional>
#include <vector>

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/riskmarket_internal.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        using Dal::AAD::Adjoint;
        using Dal::AAD::Clear;
        using Dal::AAD::NewRecording;
        using Dal::AAD::Number_;
        using Dal::AAD::PropagateToStart;
        using Dal::AAD::PutOnTape;
        using Dal::AAD::Tape;
        using Dal::AAD::Value;
        using Rec_ = Dal::AAD::Jit::RecordNumber_;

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

        struct CreditJitLayout_ {
            Vector_<> inputs_;
            size_t nCHaz_ = 0;
            size_t cRecSlot_ = 0;
            size_t oHazBase_ = 0;
            size_t nOHaz_ = 0;
            size_t oRecSlot_ = 0;
        };

        template <class PackT_>
        void RunCreditKernelOutput(const AAD::Jit::Kernel_& kernel,
                                   const CreditJitLayout_& layout,
                                   std::vector<PackT_>* space,
                                   size_t outIdx,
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
                res->cvaCounterpartyHazardDelta_.Resize(layout.nCHaz_);
                for (size_t i = 0; i < layout.nCHaz_; ++i)
                    res->cvaCounterpartyHazardDelta_[i] = (*space)[adjBase + i][0];
                res->cvaOwnHazardDelta_.Resize(layout.nOHaz_);
                for (size_t i = 0; i < layout.nOHaz_; ++i)
                    res->cvaOwnHazardDelta_[i] = (*space)[adjBase + layout.oHazBase_ + i][0];
                res->cvaCounterpartyRecoveryDelta_ = (*space)[adjBase + layout.cRecSlot_][0];
            } else {
                res->dva_ = val;
                res->dvaOwnHazardDelta_.Resize(layout.nOHaz_);
                for (size_t i = 0; i < layout.nOHaz_; ++i)
                    res->dvaOwnHazardDelta_[i] = (*space)[adjBase + layout.oHazBase_ + i][0];
                res->dvaCounterpartyHazardDelta_.Resize(layout.nCHaz_);
                for (size_t i = 0; i < layout.nCHaz_; ++i)
                    res->dvaCounterpartyHazardDelta_[i] = (*space)[adjBase + i][0];
                res->dvaOwnRecoveryDelta_ = (*space)[adjBase + layout.oRecSlot_][0];
            }
        }

        template <class PackT_>
        void EvalCompiledCreditKernelTyped(const AAD::Jit::Kernel_& kernel,
                                           const CreditJitLayout_& layout,
                                           bool hasCva,
                                           bool hasDva,
                                           CreditRiskResult_* res) {
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < layout.inputs_.size(); ++i)
                space[i].fill(layout.inputs_[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            size_t outIdx = 0;
            if (hasCva)
                RunCreditKernelOutput(kernel, layout, &space, outIdx++, true, res);
            if (hasDva)
                RunCreditKernelOutput(kernel, layout, &space, outIdx++, false, res);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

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

        void EvalCreditRiskCompiled(const PortfolioXvaResult_& baseResult,
                                    const XvaEvaluationConfig_& config,
                                    bool hasCva,
                                    bool hasDva,
                                    CreditRiskResult_* res) {
            const auto t0 = std::chrono::steady_clock::now();
            CreditJitLayout_ layout;
            const AAD::Jit::Kernel_ compiled = CompileCreditRiskKernel(baseResult, config, &layout);
            const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (compiled.lanes_ == 8)
                EvalCompiledCreditKernelTyped<AAD::Jit::Pack512_>(compiled, layout, hasCva, hasDva, res);
            else
                EvalCompiledCreditKernelTyped<AAD::Jit::Pack_>(compiled, layout, hasCva, hasDva, res);
            res->aadDiagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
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
            try {
                EvalCreditRiskCompiled(baseResult, config, hasCva, hasDva, res);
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

        void PopulateCdsQuoteRisk(const CdsQuoteRiskContext_& ctx, const Vector_<>& hazardDelta, Vector_<>* spreadDelta, Vector_<>* cs01) {
            REQUIRE(bool(ctx.discount_), "InvalidCdsQuoteRisk: null discount curve");
            const auto jac = BootstrapCdsHazardJacobian(ctx.schedule_, ctx.quotes_, *ctx.discount_);
            *spreadDelta = MultiplyTransposeJacobian(jac.dHazardDSpread_, hazardDelta);
            cs01->Resize(spreadDelta->size());
            for (size_t i = 0; i < spreadDelta->size(); ++i)
                (*cs01)[i] = (*spreadDelta)[i] * 1e-4;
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

        // -------------------- Layer-1 Full Profile Risk (CVA/DVA/FVA/ColVA/MVA/KVA) --------------------

        template <class T_> T_ ActivePartySurv(const std::optional<Tape::SurvivalCurve_<T_>>& c, const Date_& d) {
            return c.has_value() ? c->Survival(d) : T_(1.0);
        }

        template <class T_>
        T_ ActiveStopSurv(const std::optional<Tape::SurvivalCurve_<T_>>& cC,
                          const std::optional<Tape::SurvivalCurve_<T_>>& cO,
                          FundingStoppingRule_ rule,
                          const Date_& d) {
            if (rule == FundingStoppingRule_::Value_::NoDefault)
                return T_(1.0);
            if (rule == FundingStoppingRule_::Value_::CounterpartyDefault)
                return ActivePartySurv(cC, d);
            if (rule == FundingStoppingRule_::Value_::OwnDefault)
                return ActivePartySurv(cO, d);
            return ActivePartySurv(cC, d) * ActivePartySurv(cO, d);
        }

        template <class T_> T_ LookupSpreadAct(const SpreadCurve_& src, const Vector_<T_>& rates, const Date_& d) {
            if (src.pillarDates_.empty())
                return rates[0];
            const auto it = std::lower_bound(src.pillarDates_.begin(), src.pillarDates_.end(), d);
            return it == src.pillarDates_.end() ? rates.back() : rates[static_cast<size_t>(it - src.pillarDates_.begin())];
        }

        struct FullProfileInputs_ {
            Vector_<double> values_;
            Vector_<String_> labels_;
            size_t cHazBase_ = 0, nCHaz_ = 0;
            size_t oHazBase_ = 0, nOHaz_ = 0;
        };

        void MarkSpreadInputs(const SpreadCurve_& curve,
                              const String_& prefix,
                              AAD::Jit::RecordScope_* scope,
                              FullProfileInputs_* meta,
                              Vector_<Rec_>* out) {
            out->Resize(curve.rates_.size());
            for (size_t i = 0; i < curve.rates_.size(); ++i) {
                (*out)[i] = scope->MarkInput(curve.rates_[i]);
                meta->values_.push_back(curve.rates_[i]);
                meta->labels_.push_back(prefix + ":" + String_(std::to_string(i)));
            }
        }

        void MarkProfileCreditInputs(const std::optional<CreditPartyInput_>& party,
                                     const String_& prefix,
                                     AAD::Jit::RecordScope_* scope,
                                     FullProfileInputs_* meta,
                                     size_t* hazBaseOut,
                                     size_t* nHazOut,
                                     Vector_<Rec_>* hazOut,
                                     Rec_* recOut) {
            *hazBaseOut = meta->values_.size();
            if (!party.has_value()) {
                *nHazOut = 0;
                return;
            }
            const auto& h = party->survivalCurve_.Hazards();
            *nHazOut = h.size();
            hazOut->Resize(h.size());
            for (size_t i = 0; i < h.size(); ++i) {
                (*hazOut)[i] = scope->MarkInput(h[i]);
                meta->values_.push_back(h[i]);
                meta->labels_.push_back(prefix + ":hazard:" + String_(std::to_string(i)));
            }
            *recOut = scope->MarkInput(party->recoveryRate_);
            meta->values_.push_back(party->recoveryRate_);
            meta->labels_.push_back(prefix + ":recovery");
        }

        Rec_ EvalActiveProfileIntegral(const PortfolioXvaResult_& base,
                                       const XvaEvaluationConfig_& cfg,
                                       const std::optional<Tape::SurvivalCurve_<Rec_>>& cC,
                                       const std::optional<Tape::SurvivalCurve_<Rec_>>& cO,
                                       const Vector_<>& profile,
                                       bool alreadyDiscounted,
                                       const SpreadCurve_& srcSpread,
                                       const Vector_<Rec_>& actRates,
                                       FundingStoppingRule_ rule,
                                       double costSign) {
            const auto& defGrid = cfg.clockGrid_.defaultGrid_;
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            const double rho = cfg.integrationRightWeight_;
            Rec_ total(0.0);
            for (size_t k = 0; k + 1 < defGrid.size(); ++k) {
                const double dt = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
                const Rec_ sAvg = Rec_(0.5) * (ActiveStopSurv(cC, cO, rule, defGrid[k]) + ActiveStopSurv(cC, cO, rule, defGrid[k + 1]));
                const double df0 = alreadyDiscounted ? 1.0 : (co[k] < base.meanDiscountFactors_.size() ? base.meanDiscountFactors_[co[k]] : 1.0);
                const double df1 =
                    alreadyDiscounted ? 1.0 : (co[k + 1] < base.meanDiscountFactors_.size() ? base.meanDiscountFactors_[co[k + 1]] : 1.0);
                const double val = (1.0 - rho) * df0 * profile[co[k]] + rho * df1 * profile[co[k + 1]];
                total += Rec_(costSign * dt * val) * LookupSpreadAct(srcSpread, actRates, defGrid[k + 1]) * sAvg;
            }
            return total;
        }

        Rec_ EvalSingleNsActiveColva(const PortfolioXvaResult_& base,
                                     const XvaEvaluationConfig_& cfg,
                                     const ColvaConfig_& colva,
                                     const NettingSetResult_& ns,
                                     const std::optional<Tape::SurvivalCurve_<Rec_>>& cC,
                                     const std::optional<Tape::SurvivalCurve_<Rec_>>& cO,
                                     const std::map<String_, Vector_<Rec_>>& nsRates,
                                     const Vector_<Rec_>& defRates,
                                     double costSign) {
            if (!ns.hasCsa_ || ns.discountedExpectedCollateralBalance_.size() != base.observationDates_.size())
                return Rec_(0.0);
            const auto it = colva.spreadByNettingSet_.find(ns.nettingSetId_);
            if (it != colva.spreadByNettingSet_.end())
                return EvalActiveProfileIntegral(base, cfg, cC, cO, ns.discountedExpectedCollateralBalance_, true, it->second,
                                                 nsRates.at(ns.nettingSetId_), colva.stoppingRule_, costSign);
            if (!colva.defaultSpread_.rates_.empty())
                return EvalActiveProfileIntegral(base, cfg, cC, cO, ns.discountedExpectedCollateralBalance_, true, colva.defaultSpread_, defRates,
                                                 colva.stoppingRule_, costSign);
            return Rec_(0.0);
        }

        Rec_ EvalActiveColvaProfile(const PortfolioXvaResult_& base,
                                    const XvaEvaluationConfig_& cfg,
                                    const ColvaConfig_& colva,
                                    const std::optional<Tape::SurvivalCurve_<Rec_>>& cC,
                                    const std::optional<Tape::SurvivalCurve_<Rec_>>& cO,
                                    AAD::Jit::RecordScope_* scope,
                                    FullProfileInputs_* meta,
                                    double costSign) {
            if (!colva.enabled_)
                return Rec_(0.0);
            colva.Validate();
            Vector_<Rec_> defRates;
            if (!colva.defaultSpread_.rates_.empty())
                MarkSpreadInputs(colva.defaultSpread_, "colva:default", scope, meta, &defRates);
            std::map<String_, Vector_<Rec_>> nsRates;
            for (const auto& [nsId, sc] : colva.spreadByNettingSet_)
                MarkSpreadInputs(sc, "colva:" + nsId, scope, meta, &nsRates[nsId]);
            Rec_ total(0.0);
            for (const auto& ns : base.nettingSets_)
                total += EvalSingleNsActiveColva(base, cfg, colva, ns, cC, cO, nsRates, defRates, costSign);
            return total;
        }

        Rec_ EvalActiveFvaProfile(const PortfolioXvaResult_& base,
                                  const XvaEvaluationConfig_& cfg,
                                  const FvaConfig_& fvaCfg,
                                  const std::optional<Tape::SurvivalCurve_<Rec_>>& cC,
                                  const std::optional<Tape::SurvivalCurve_<Rec_>>& cO,
                                  AAD::Jit::RecordScope_* scope,
                                  FullProfileInputs_* meta,
                                  double costSign) {
            if (!fvaCfg.enabled_)
                return Rec_(0.0);
            fvaCfg.Validate();
            Vector_<Rec_> bRates, lRates;
            MarkSpreadInputs(fvaCfg.borrowingSpread_, "fva:borrow", scope, meta, &bRates);
            MarkSpreadInputs(fvaCfg.lendingSpread_, "fva:lend", scope, meta, &lRates);
            const Rec_ fca = EvalActiveProfileIntegral(base, cfg, cC, cO, base.portfolioDiscountedEe_, true, fvaCfg.borrowingSpread_, bRates,
                                                       fvaCfg.stoppingRule_, costSign);
            Vector_<> posEne(base.portfolioDiscountedEne_.size());
            for (size_t i = 0; i < posEne.size(); ++i)
                posEne[i] = -base.portfolioDiscountedEne_[i];
            const Rec_ fba = EvalActiveProfileIntegral(base, cfg, cC, cO, posEne, true, fvaCfg.lendingSpread_, lRates, fvaCfg.stoppingRule_,
                                                       -costSign);
            return fca + fba;
        }

        Rec_ EvalOptionalSpreadProfile(const PortfolioXvaResult_& base,
                                       const XvaEvaluationConfig_& cfg,
                                       bool enabled,
                                       const Vector_<>& profile,
                                       const SpreadCurve_& spread,
                                       const String_& prefix,
                                       FundingStoppingRule_ rule,
                                       const std::optional<Tape::SurvivalCurve_<Rec_>>& cC,
                                       const std::optional<Tape::SurvivalCurve_<Rec_>>& cO,
                                       AAD::Jit::RecordScope_* scope,
                                       FullProfileInputs_* meta,
                                       double costSign) {
            if (!enabled)
                return Rec_(0.0);
            Vector_<Rec_> rates;
            MarkSpreadInputs(spread, prefix, scope, meta, &rates);
            return EvalActiveProfileIntegral(base, cfg, cC, cO, profile, false, spread, rates, rule, costSign);
        }

        template <class T_>
        std::optional<Tape::SurvivalCurve_<T_>> BuildOptActSurv(const std::optional<CreditPartyInput_>& party, const Vector_<T_>& haz) {
            if (!party.has_value())
                return std::nullopt;
            return Tape::SurvivalCurve_<T_>(party->survivalCurve_.ValuationDate(), party->survivalCurve_.PillarDates(), haz);
        }

        template <class T_>
        T_ EvalOptCreditTotal(const std::optional<Tape::SurvivalCurve_<T_>>& primary,
                              const std::optional<Tape::SurvivalCurve_<T_>>& other,
                              const T_& rec,
                              const Vector_<>& expProfile,
                              const XvaEvaluationConfig_& cfg,
                              double costSign) {
            if (!primary.has_value())
                return T_(0.0);
            return EvaluateCreditTotal(*primary, other ? &(*other) : nullptr, rec, expProfile, cfg, costSign);
        }

        AAD::Jit::Kernel_ CompileFullProfileRiskKernel(const PortfolioXvaResult_& base,
                                                       const XvaEvaluationConfig_& cfg,
                                                       const FundingCapitalConfig_& fc,
                                                       const FullXvaSummary_& refSummary,
                                                       FullProfileInputs_* meta) {
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            Vector_<Rec_> cHaz, oHaz;
            Rec_ cRec(0.0), oRec(0.0);
            MarkProfileCreditInputs(cfg.counterpartyCredit_, "cpty", &scope, meta, &meta->cHazBase_, &meta->nCHaz_, &cHaz, &cRec);
            MarkProfileCreditInputs(cfg.ownCredit_, "own", &scope, meta, &meta->oHazBase_, &meta->nOHaz_, &oHaz, &oRec);
            const auto cCurve = BuildOptActSurv(cfg.counterpartyCredit_, cHaz);
            const auto oCurve = BuildOptActSurv(cfg.ownCredit_, oHaz);

            const double costSign = cfg.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            const Rec_ cva = EvalOptCreditTotal(cCurve, oCurve, cRec, base.portfolioDiscountedEe_, cfg, costSign);
            const Rec_ dva = EvalOptCreditTotal(oCurve, cCurve, oRec, base.portfolioDiscountedEne_, cfg, costSign);
            const Rec_ fva = EvalActiveFvaProfile(base, cfg, fc.fva_, cCurve, oCurve, &scope, meta, costSign);
            const Rec_ colva = EvalActiveColvaProfile(base, cfg, fc.colva_, cCurve, oCurve, &scope, meta, costSign);
            const Rec_ mva = EvalOptionalSpreadProfile(base, cfg, fc.mva_.enabled_, refSummary.imProfile_, fc.mva_.imFundingSpread_, "mva:spread",
                                                       fc.mva_.stoppingRule_, cCurve, oCurve, &scope, meta, costSign);
            const Rec_ kva = EvalOptionalSpreadProfile(base, cfg, fc.kva_.enabled_, refSummary.capitalProfile_, fc.kva_.hurdleRate_, "kva:hurdle",
                                                       fc.kva_.stoppingRule_, cCurve, oCurve, &scope, meta, costSign);
            const double valSign = cfg.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? 1.0 : -1.0;
            scope.MarkOutput(Rec_(valSign) * (cva + dva + fva + colva + mva + kva));
            scope.MarkOutput(cva);
            scope.MarkOutput(dva);
            scope.MarkOutput(fva);
            scope.MarkOutput(colva);
            scope.MarkOutput(mva);
            scope.MarkOutput(kva);
            return scope.CompileWide();
        }

        template <class PackT_>
        void EvalFullProfileKernelTyped(const AAD::Jit::Kernel_& compiled, const FullProfileInputs_& meta, FullXvaProfileRiskResult_* res) {
            const size_t nIn = meta.values_.size();
            std::vector<PackT_> space(compiled.workspacePacks_);
            for (size_t i = 0; i < nIn; ++i)
                space[i].fill(meta.values_[i]);
            compiled.Prepare(space.data());
            compiled.Forward(space.data());
            auto harvest = [&](size_t outIdx, double* valOut, Vector_<>* sensOut) {
                compiled.ClearSeeds(space.data());
                space[compiled.outputSeeds_[outIdx]][0] = 1.0;
                compiled.ClearAdjoints(space.data());
                compiled.Reverse(space.data());
                *valOut = space[compiled.outputs_[outIdx]][0];
                sensOut->Resize(nIn);
                for (size_t i = 0; i < nIn; ++i)
                    (*sensOut)[i] = space[compiled.primalPacks_ + i][0];
            };
            harvest(0, &res->totalXvaValueImpact_, &res->totalXvaSensitivities_);
            harvest(1, &res->cva_, &res->cvaSensitivities_);
            harvest(2, &res->dva_, &res->dvaSensitivities_);
            harvest(3, &res->fva_, &res->fvaSensitivities_);
            harvest(4, &res->colva_, &res->colvaSensitivities_);
            harvest(5, &res->mva_, &res->mvaSensitivities_);
            harvest(6, &res->kva_, &res->kvaSensitivities_);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }
        template <class T_>
        T_ EvalActiveProfileIntegralT(const PortfolioXvaResult_& base,
                                      const XvaEvaluationConfig_& cfg,
                                      const std::optional<Tape::SurvivalCurve_<T_>>& cC,
                                      const std::optional<Tape::SurvivalCurve_<T_>>& cO,
                                      const Vector_<>& profile,
                                      bool alreadyDiscounted,
                                      const SpreadCurve_& srcSpread,
                                      const Vector_<T_>& actRates,
                                      FundingStoppingRule_ rule,
                                      double costSign) {
            const auto& defGrid = cfg.clockGrid_.defaultGrid_;
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            const double rho = cfg.integrationRightWeight_;
            T_ total(0.0);
            for (size_t k = 0; k + 1 < defGrid.size(); ++k) {
                const double dt = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
                const T_ sAvg = T_(0.5) * (ActiveStopSurv(cC, cO, rule, defGrid[k]) + ActiveStopSurv(cC, cO, rule, defGrid[k + 1]));
                const double df0 = alreadyDiscounted ? 1.0 : (co[k] < base.meanDiscountFactors_.size() ? base.meanDiscountFactors_[co[k]] : 1.0);
                const double df1 =
                    alreadyDiscounted ? 1.0 : (co[k + 1] < base.meanDiscountFactors_.size() ? base.meanDiscountFactors_[co[k + 1]] : 1.0);
                const double val = (1.0 - rho) * df0 * profile[co[k]] + rho * df1 * profile[co[k + 1]];
                total += T_(costSign * dt * val) * LookupSpreadAct(srcSpread, actRates, defGrid[k + 1]) * sAvg;
            }
            return total;
        }

        struct TapeProfileInputs_ {
            Vector_<Number_> vals_;
            Vector_<size_t> cHaz_, oHaz_, bIdx_, lIdx_, colDef_, imIdx_, kvaIdx_;
            std::map<String_, Vector_<size_t>> colNs_;
            size_t cRec_ = 0, oRec_ = 0, cHazBase_ = 0, oHazBase_ = 0;

            size_t Add(double v, const String_& lbl, bool recordLbl, Vector_<String_>* labels) {
                vals_.push_back(Number_(v));
                PutOnTape(vals_.back());
                if (recordLbl)
                    labels->push_back(lbl);
                return vals_.size() - 1;
            }
            void AddSpread(const SpreadCurve_& sc, const String_& pfx, bool recordLbl, Vector_<String_>* labels, Vector_<size_t>* dst) {
                for (size_t i = 0; i < sc.rates_.size(); ++i)
                    dst->push_back(Add(sc.rates_[i], pfx + ":" + String_(std::to_string(i)), recordLbl, labels));
            }
            Vector_<Number_> Gather(const Vector_<size_t>& idx) const {
                Vector_<Number_> out(idx.size());
                for (size_t i = 0; i < idx.size(); ++i)
                    out[i] = vals_[idx[i]];
                return out;
            }
        };

        void PopulateTapePartyInputs(const std::optional<CreditPartyInput_>& party,
                                     const String_& pfx,
                                     bool recordLbl,
                                     Vector_<String_>* labels,
                                     TapeProfileInputs_* in,
                                     size_t* baseOut,
                                     Vector_<size_t>* hazOut,
                                     size_t* recOut) {
            *baseOut = in->vals_.size();
            if (!party.has_value())
                return;
            const auto& h = party->survivalCurve_.Hazards();
            for (size_t i = 0; i < h.size(); ++i)
                hazOut->push_back(in->Add(h[i], pfx + ":hazard:" + String_(std::to_string(i)), recordLbl, labels));
            *recOut = in->Add(party->recoveryRate_, pfx + ":recovery", recordLbl, labels);
        }

        void PopulateTapeProfileInputs(const XvaEvaluationConfig_& cfg,
                                       const FundingCapitalConfig_& fc,
                                       bool recordLbl,
                                       Vector_<String_>* labels,
                                       TapeProfileInputs_* in) {
            PopulateTapePartyInputs(cfg.counterpartyCredit_, "cpty", recordLbl, labels, in, &in->cHazBase_, &in->cHaz_, &in->cRec_);
            PopulateTapePartyInputs(cfg.ownCredit_, "own", recordLbl, labels, in, &in->oHazBase_, &in->oHaz_, &in->oRec_);
            if (fc.fva_.enabled_) {
                in->AddSpread(fc.fva_.borrowingSpread_, "fva:borrow", recordLbl, labels, &in->bIdx_);
                in->AddSpread(fc.fva_.lendingSpread_, "fva:lend", recordLbl, labels, &in->lIdx_);
            }
            if (fc.colva_.enabled_) {
                in->AddSpread(fc.colva_.defaultSpread_, "colva:default", recordLbl, labels, &in->colDef_);
                for (const auto& [nsId, sc] : fc.colva_.spreadByNettingSet_)
                    in->AddSpread(sc, "colva:" + nsId, recordLbl, labels, &in->colNs_[nsId]);
            }
            if (fc.mva_.enabled_)
                in->AddSpread(fc.mva_.imFundingSpread_, "mva:spread", recordLbl, labels, &in->imIdx_);
            if (fc.kva_.enabled_)
                in->AddSpread(fc.kva_.hurdleRate_, "kva:hurdle", recordLbl, labels, &in->kvaIdx_);
        }

        Number_ EvalTapeSingleNsColva(const PortfolioXvaResult_& base,
                                      const XvaEvaluationConfig_& cfg,
                                      const ColvaConfig_& colvaCfg,
                                      const NettingSetResult_& ns,
                                      const std::optional<Tape::SurvivalCurve_<Number_>>& cC,
                                      const std::optional<Tape::SurvivalCurve_<Number_>>& cO,
                                      const TapeProfileInputs_& in,
                                      double costSign) {
            if (!ns.hasCsa_ || ns.discountedExpectedCollateralBalance_.size() != base.observationDates_.size())
                return Number_(0.0);
            const auto it = colvaCfg.spreadByNettingSet_.find(ns.nettingSetId_);
            if (it != colvaCfg.spreadByNettingSet_.end())
                return EvalActiveProfileIntegralT(base, cfg, cC, cO, ns.discountedExpectedCollateralBalance_, true, it->second,
                                                  in.Gather(in.colNs_.at(ns.nettingSetId_)), colvaCfg.stoppingRule_, costSign);
            if (!colvaCfg.defaultSpread_.rates_.empty())
                return EvalActiveProfileIntegralT(base, cfg, cC, cO, ns.discountedExpectedCollateralBalance_, true, colvaCfg.defaultSpread_,
                                                  in.Gather(in.colDef_), colvaCfg.stoppingRule_, costSign);
            return Number_(0.0);
        }

        Number_ EvalTapeColvaProfile(const PortfolioXvaResult_& base,
                                     const XvaEvaluationConfig_& cfg,
                                     const ColvaConfig_& colvaCfg,
                                     const std::optional<Tape::SurvivalCurve_<Number_>>& cC,
                                     const std::optional<Tape::SurvivalCurve_<Number_>>& cO,
                                     const TapeProfileInputs_& in,
                                     double costSign) {
            if (!colvaCfg.enabled_)
                return Number_(0.0);
            Number_ total(0.0);
            for (const auto& ns : base.nettingSets_)
                total += EvalTapeSingleNsColva(base, cfg, colvaCfg, ns, cC, cO, in, costSign);
            return total;
        }

        Number_ EvalTapeFvaProfile(const PortfolioXvaResult_& base,
                                   const XvaEvaluationConfig_& cfg,
                                   const FvaConfig_& fvaCfg,
                                   const std::optional<Tape::SurvivalCurve_<Number_>>& cC,
                                   const std::optional<Tape::SurvivalCurve_<Number_>>& cO,
                                   const TapeProfileInputs_& in,
                                   double costSign) {
            if (!fvaCfg.enabled_)
                return Number_(0.0);
            Vector_<> posEne(base.portfolioDiscountedEne_.size());
            for (size_t i = 0; i < posEne.size(); ++i)
                posEne[i] = -base.portfolioDiscountedEne_[i];
            return EvalActiveProfileIntegralT(base, cfg, cC, cO, base.portfolioDiscountedEe_, true, fvaCfg.borrowingSpread_, in.Gather(in.bIdx_),
                                              fvaCfg.stoppingRule_, costSign) +
                   EvalActiveProfileIntegralT(base, cfg, cC, cO, posEne, true, fvaCfg.lendingSpread_, in.Gather(in.lIdx_), fvaCfg.stoppingRule_,
                                              -costSign);
        }

        Number_ EvalTapeProfileTarget(const PortfolioXvaResult_& base,
                                      const XvaEvaluationConfig_& cfg,
                                      const FundingCapitalConfig_& fc,
                                      const FullXvaSummary_& summary,
                                      const TapeProfileInputs_& in,
                                      size_t targetIdx) {
            const auto cC = BuildOptActSurv(cfg.counterpartyCredit_, in.Gather(in.cHaz_));
            const auto cO = BuildOptActSurv(cfg.ownCredit_, in.Gather(in.oHaz_));
            const double costSign = cfg.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            const Number_ cva = EvalOptCreditTotal(cC, cO, in.vals_[in.cRec_], base.portfolioDiscountedEe_, cfg, costSign);
            const Number_ dva = EvalOptCreditTotal(cO, cC, in.vals_[in.oRec_], base.portfolioDiscountedEne_, cfg, costSign);
            const Number_ fva = EvalTapeFvaProfile(base, cfg, fc.fva_, cC, cO, in, costSign);
            const Number_ colva = EvalTapeColvaProfile(base, cfg, fc.colva_, cC, cO, in, costSign);
            const Number_ mva = fc.mva_.enabled_ ? EvalActiveProfileIntegralT(base, cfg, cC, cO, summary.imProfile_, false, fc.mva_.imFundingSpread_,
                                                                              in.Gather(in.imIdx_), fc.mva_.stoppingRule_, costSign)
                                                 : Number_(0.0);
            const Number_ kva = fc.kva_.enabled_ ? EvalActiveProfileIntegralT(base, cfg, cC, cO, summary.capitalProfile_, false, fc.kva_.hurdleRate_,
                                                                              in.Gather(in.kvaIdx_), fc.kva_.stoppingRule_, costSign)
                                                 : Number_(0.0);
            const double valSign = cfg.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? 1.0 : -1.0;
            const Number_ outs[7] = {Number_(valSign) * (cva + dva + fva + colva + mva + kva), cva, dva, fva, colva, mva, kva};
            return outs[targetIdx];
        }

        void RunFullProfileTapeFallback(const PortfolioXvaResult_& base,
                                        const XvaEvaluationConfig_& cfg,
                                        const FundingCapitalConfig_& fc,
                                        const FullXvaSummary_& summary,
                                        FullXvaProfileRiskResult_* res,
                                        size_t* cHazBaseOut,
                                        size_t* nCHazOut,
                                        size_t* oHazBaseOut,
                                        size_t* nOHazOut) {
            Vector_<String_> labels;
            Vector_<>* targets[7] = {&res->totalXvaSensitivities_, &res->cvaSensitivities_,  &res->dvaSensitivities_, &res->fvaSensitivities_,
                                     &res->colvaSensitivities_,    &res->mvaSensitivities_, &res->kvaSensitivities_};
            for (size_t targetIdx = 0; targetIdx < 7; ++targetIdx) {
                Clear(*Tape());
                TapeProfileInputs_ in;
                PopulateTapeProfileInputs(cfg, fc, targetIdx == 0, &labels, &in);
                *cHazBaseOut = in.cHazBase_;
                *nCHazOut = in.cHaz_.size();
                *oHazBaseOut = in.oHazBase_;
                *nOHazOut = in.oHaz_.size();
                NewRecording(*Tape());
                const Number_ tgt = EvalTapeProfileTarget(base, cfg, fc, summary, in, targetIdx);
                if (!tgt.IsPassive()) {
                    Adjoint(tgt) = 1.0;
                    PropagateToStart(*Tape());
                }
                CopyTapeAdjoints(in.vals_, targets[targetIdx]);
            }
            res->parameterLabels_ = std::move(labels);
            res->aadDiagnostics_.usedCompiledJit_ = false;
            res->aadDiagnostics_.aadEngine_ = AAD::CurrentEngine();
        }

        bool TryComputeFullProfileJit(const PortfolioXvaResult_& baseResult,
                                      const XvaEvaluationConfig_& config,
                                      const FundingCapitalConfig_& fcConfig,
                                      const FullXvaSummary_& summary,
                                      FullXvaProfileRiskResult_* res,
                                      size_t* cHazBase,
                                      size_t* nCHaz,
                                      size_t* oHazBase,
                                      size_t* nOHaz) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                res->aadDiagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            try {
                const auto t0 = std::chrono::steady_clock::now();
                FullProfileInputs_ meta;
                const AAD::Jit::Kernel_ compiled = CompileFullProfileRiskKernel(baseResult, config, fcConfig, summary, &meta);
                const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (compiled.lanes_ == 8)
                    EvalFullProfileKernelTyped<AAD::Jit::Pack512_>(compiled, meta, res);
                else
                    EvalFullProfileKernelTyped<AAD::Jit::Pack_>(compiled, meta, res);
                res->parameterLabels_ = meta.labels_;
                res->aadDiagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
                *cHazBase = meta.cHazBase_;
                *nCHaz = meta.nCHaz_;
                *oHazBase = meta.oHazBase_;
                *nOHaz = meta.nOHaz_;
                return true;
            } catch (const AAD::Jit::Unsupported_& e) {
                res->aadDiagnostics_.fallbackReason_ = e.reason_;
            } catch (...) {
                res->aadDiagnostics_.fallbackReason_ = "JIT compilation exception";
            }
            return false;
        }

        void PopulateProfileCdsCs01(const std::optional<CdsQuoteRiskContext_>& cds,
                                    const Vector_<>& totalSens,
                                    size_t baseIdx,
                                    size_t nHaz,
                                    Vector_<>* cs01Out) {
            if (!cds.has_value() || nHaz == 0)
                return;
            Vector_<> hazDelta(nHaz), dummySpread;
            for (size_t i = 0; i < nHaz; ++i)
                hazDelta[i] = totalSens[baseIdx + i];
            PopulateCdsQuoteRisk(*cds, hazDelta, &dummySpread, cs01Out);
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

    FullXvaProfileRiskResult_ ComputeFullXvaProfileRisk(const PortfolioXvaResult_& baseResult,
                                                        const XvaEvaluationConfig_& config,
                                                        const FundingCapitalConfig_& fcConfig,
                                                        const std::optional<CdsQuoteRiskContext_>& counterpartyCds,
                                                        const std::optional<CdsQuoteRiskContext_>& ownCds) {
        const FullXvaSummary_ summary = EvaluateFundingAndCapitalXva(baseResult, config, fcConfig, 0.0);
        FullXvaProfileRiskResult_ res;
        res.cva_ = summary.cva_;
        res.dva_ = summary.dva_;
        res.fca_ = summary.fca_;
        res.fba_ = summary.fba_;
        res.fva_ = summary.fva_;
        res.colva_ = summary.colva_;
        res.mva_ = summary.mva_;
        res.kva_ = summary.kva_;
        res.totalXvaValueImpact_ = summary.TotalXvaValueImpact();
        if (config.clockGrid_.defaultGrid_.size() < 2)
            return res;

        size_t cHazBase = 0, nCHaz = 0, oHazBase = 0, nOHaz = 0;
        if (!TryComputeFullProfileJit(baseResult, config, fcConfig, summary, &res, &cHazBase, &nCHaz, &oHazBase, &nOHaz))
            RunFullProfileTapeFallback(baseResult, config, fcConfig, summary, &res, &cHazBase, &nCHaz, &oHazBase, &nOHaz);

        PopulateProfileCdsCs01(counterpartyCds, res.totalXvaSensitivities_, cHazBase, nCHaz, &res.totalCounterpartyCs01_);
        PopulateProfileCdsCs01(ownCds, res.totalXvaSensitivities_, oHazBase, nOHaz, &res.totalOwnCs01_);
        return res;
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const GSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        const bool extended =
            !config.csaAgreements_.empty() || riskSettings.fundingCapital_.has_value() || riskSettings.wwrCoupling_.has_value();
        return extended ? Detail::EvaluateGsrExtendedMarketRisk1F(model, trades, config, riskSettings)
                        : Detail::EvaluateGsrMarketRisk1F(model, trades, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const MultiFactorGSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        const bool extended =
            !config.csaAgreements_.empty() || riskSettings.fundingCapital_.has_value() || riskSettings.wwrCoupling_.has_value();
        return extended ? Detail::EvaluateGsrExtendedMarketRiskMF(model, trades, config, riskSettings)
                        : Detail::EvaluateGsrMarketRiskMF(model, trades, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluateMultiCcyPortfolioXvaMarketRisk(const MultiCcyGsrFxModel_& model,
                                                                const Vector_<MultiCcyXvaTrade_>& trades,
                                                                const XvaEvaluationConfig_& config,
                                                                const XvaMarketRiskSettings_& riskSettings) {
        return Detail::EvaluateMultiCcyMarketRiskImpl(model, trades, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluatePortfolioWithBermudansMarketRisk(const GSRModelData_& model,
                                                                  const Vector_<XvaTrade_>& linearTrades,
                                                                  const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                  const XvaEvaluationConfig_& config,
                                                                  const XvaMarketRiskSettings_& riskSettings) {
        return Detail::EvaluateBermudanMarketRisk1F(model, linearTrades, bermudans, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluatePortfolioWithBermudansMarketRisk(const MultiFactorGSRModelData_& model,
                                                                  const Vector_<XvaTrade_>& linearTrades,
                                                                  const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                  const XvaEvaluationConfig_& config,
                                                                  const XvaMarketRiskSettings_& riskSettings) {
        return Detail::EvaluateBermudanMarketRiskMF(model, linearTrades, bermudans, config, riskSettings);
    }
} // namespace Dal::Xva
