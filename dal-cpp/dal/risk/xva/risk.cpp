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
        return Detail::EvaluateGsrMarketRisk1F(model, trades, config, riskSettings);
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const MultiFactorGSRModelData_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        return Detail::EvaluateGsrMarketRiskMF(model, trades, config, riskSettings);
    }
} // namespace Dal::Xva
