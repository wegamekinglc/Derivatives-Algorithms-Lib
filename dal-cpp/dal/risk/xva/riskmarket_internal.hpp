#pragma once

#include <dal/model/gsr.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/risk.hpp>

namespace Dal::Xva::Detail {
    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrMarketRisk1F(const GSRModelData_& model,
                                                               const Vector_<XvaTrade_>& trades,
                                                               const XvaEvaluationConfig_& config,
                                                               const XvaMarketRiskSettings_& riskSettings);

    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrMarketRiskMF(const MultiFactorGSRModelData_& model,
                                                               const Vector_<XvaTrade_>& trades,
                                                               const XvaEvaluationConfig_& config,
                                                               const XvaMarketRiskSettings_& riskSettings);
} // namespace Dal::Xva::Detail
