#include <dal-public/src/xvavaluation.hpp>

#include <dal/model/gsrmultidata.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    SurvivalCurve_ BuildSurvivalCurveFromCdsQuotes(const CdsSchedule_& schedule,
                                                   const Vector_<CdsQuote_>& quotes,
                                                   const DiscountCurve_& discount) {
        const auto hazards = BootstrapCdsHazards(schedule, quotes, discount);
        return SurvivalCurve_(schedule.valuationDate_, hazards);
    }

    PortfolioXvaResult_ EvaluateGsrPortfolioXva(const Handle_<ModelData_>& model,
                                                const Vector_<XvaTrade_>& trades,
                                                const XvaEvaluationConfig_& config) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioXva(*gsr1f, trades, config);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioXva(*gsrmf, trades, config);
        THROW("UnsupportedXvaModel: xVA requires a single- or multi-factor GSR model");
    }

    IncrementalXvaResult_ EvaluateIncrementalGsrPortfolioXva(const Handle_<ModelData_>& model,
                                                             const Vector_<XvaTrade_>& baseTrades,
                                                             const Vector_<XvaTrade_>& incrementalTrades,
                                                             const XvaEvaluationConfig_& config) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateIncrementalGsrPortfolioXva(*gsr1f, baseTrades, incrementalTrades, config);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateIncrementalGsrPortfolioXva(*gsrmf, baseTrades, incrementalTrades, config);
        THROW("UnsupportedXvaModel: incremental xVA requires a single- or multi-factor GSR model");
    }

    XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const Handle_<ModelData_>& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const XvaMarketRiskSettings_& riskSettings) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioXvaMarketRisk(*gsr1f, trades, config, riskSettings);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioXvaMarketRisk(*gsrmf, trades, config, riskSettings);
        THROW("UnsupportedXvaModel: xVA market risk requires a single- or multi-factor GSR model");
    }

    BermudanExposureResult_ EvaluateBermudanSwaptionExposure(const Handle_<ModelData_>& model,
                                                             const BermudanSwaptionSpec_& spec,
                                                             const XvaEvaluationConfig_& config,
                                                             const Vector_<Date_>& extraRequiredDates) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateBermudanSwaptionExposure(*gsr1f, spec, config, extraRequiredDates);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateBermudanSwaptionExposure(*gsrmf, spec, config, extraRequiredDates);
        THROW("UnsupportedXvaModel: Bermudan exposure requires a single- or multi-factor GSR model");
    }

    PortfolioWithBermudansResult_ EvaluateGsrPortfolioWithBermudansXva(const Handle_<ModelData_>& model,
                                                                       const Vector_<XvaTrade_>& linearTrades,
                                                                       const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                       const XvaEvaluationConfig_& config) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioWithBermudansXva(*gsr1f, linearTrades, bermudans, config);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioWithBermudansXva(*gsrmf, linearTrades, bermudans, config);
        THROW("UnsupportedXvaModel: portfolio with Bermudans requires a single- or multi-factor GSR model");
    }

    XvaMarketRiskResult_ EvaluatePortfolioWithBermudansMarketRisk(const Handle_<ModelData_>& model,
                                                                  const Vector_<XvaTrade_>& linearTrades,
                                                                  const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                  const XvaEvaluationConfig_& config,
                                                                  const XvaMarketRiskSettings_& riskSettings) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluatePortfolioWithBermudansMarketRisk(*gsr1f, linearTrades, bermudans, config, riskSettings);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluatePortfolioWithBermudansMarketRisk(*gsrmf, linearTrades, bermudans, config, riskSettings);
        THROW("UnsupportedXvaModel: Bermudan market risk requires a single- or multi-factor GSR model");
    }

    XvaSecondOrderRiskResult_ EvaluateGsrPortfolioXvaSecondOrderRisk(const Handle_<ModelData_>& model,
                                                                     const Vector_<XvaTrade_>& trades,
                                                                     const XvaEvaluationConfig_& config,
                                                                     const XvaSecondOrderRiskSettings_& settings) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioXvaSecondOrderRisk(*gsr1f, trades, config, settings);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioXvaSecondOrderRisk(*gsrmf, trades, config, settings);
        THROW("UnsupportedXvaModel: xVA second-order risk requires a single- or multi-factor GSR model");
    }

    NettingSetSnapshot_ BuildGsrNettingSetSnapshot(const Handle_<ModelData_>& model,
                                                   const Vector_<XvaTrade_>& baseTrades,
                                                   const XvaEvaluationConfig_& config,
                                                   const Vector_<Date_>& extraSimulationDates) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::BuildGsrNettingSetSnapshot(*gsr1f, baseTrades, config, extraSimulationDates);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::BuildGsrNettingSetSnapshot(*gsrmf, baseTrades, config, extraSimulationDates);
        THROW("UnsupportedXvaModel: netting set snapshot requires a single- or multi-factor GSR model");
    }

    PortfolioTradeAllocationResult_ ComputeXvaTradeAllocation(const Handle_<ModelData_>& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config,
                                                              const XvaTradeAllocationSettings_& settings) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::ComputeXvaTradeAllocation(*gsr1f, trades, config, settings);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::ComputeXvaTradeAllocation(*gsrmf, trades, config, settings);
        THROW("UnsupportedXvaModel: trade allocation requires a single- or multi-factor GSR model");
    }

    PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrXva(const Handle_<ModelData_>& model,
                                                      const Vector_<XvaTrade_>& trades,
                                                      const XvaEvaluationConfig_& config,
                                                      const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                      const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                      CirPlusPlusWwrResult_* wwrDiagnostics) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioCirWwrXva(*gsr1f, trades, config, counterpartySpec, ownSpec, wwrDiagnostics);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateGsrPortfolioCirWwrXva(*gsrmf, trades, config, counterpartySpec, ownSpec, wwrDiagnostics);
        THROW("UnsupportedXvaModel: CIR++ WWR xVA requires a single- or multi-factor GSR model");
    }

    DynamicSimmMvaResult_ EvaluateDynamicSimmMva(const Handle_<ModelData_>& model,
                                                 const Vector_<XvaTrade_>& trades,
                                                 const XvaEvaluationConfig_& config,
                                                 const DynamicSimmMvaConfig_& simmConfig) {
        REQUIRE(bool(model), "InvalidXvaModel: null model handle");
        if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get()))
            return Xva::EvaluateDynamicSimmMva(*gsr1f, trades, config, simmConfig);
        if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
            return Xva::EvaluateDynamicSimmMva(*gsrmf, trades, config, simmConfig);
        THROW("UnsupportedXvaModel: dynamic SIMM MVA requires a single- or multi-factor GSR model");
    }
} // namespace Dal
