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
        THROW("UnsupportedXvaModel: Phase 1 xVA requires a single- or multi-factor GSR model");
    }
} // namespace Dal
