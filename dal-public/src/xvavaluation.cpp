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
} // namespace Dal
