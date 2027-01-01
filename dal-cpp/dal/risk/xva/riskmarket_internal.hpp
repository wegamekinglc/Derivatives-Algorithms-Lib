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

    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrExtendedMarketRisk1F(const GSRModelData_& model,
                                                                       const Vector_<XvaTrade_>& trades,
                                                                       const XvaEvaluationConfig_& config,
                                                                       const XvaMarketRiskSettings_& riskSettings);

    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrExtendedMarketRiskMF(const MultiFactorGSRModelData_& model,
                                                                       const Vector_<XvaTrade_>& trades,
                                                                       const XvaEvaluationConfig_& config,
                                                                       const XvaMarketRiskSettings_& riskSettings);

    [[nodiscard]] XvaMarketRiskResult_ EvaluateMultiCcyMarketRiskImpl(const MultiCcyGsrFxModel_& model,
                                                                      const Vector_<MultiCcyXvaTrade_>& trades,
                                                                      const XvaEvaluationConfig_& config,
                                                                      const XvaMarketRiskSettings_& riskSettings);

    [[nodiscard]] XvaMarketRiskResult_ EvaluateBermudanMarketRisk1F(const GSRModelData_& model,
                                                                    const Vector_<XvaTrade_>& linearTrades,
                                                                    const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                    const XvaEvaluationConfig_& config,
                                                                    const XvaMarketRiskSettings_& riskSettings);

    [[nodiscard]] XvaMarketRiskResult_ EvaluateBermudanMarketRiskMF(const MultiFactorGSRModelData_& model,
                                                                    const Vector_<XvaTrade_>& linearTrades,
                                                                    const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                    const XvaEvaluationConfig_& config,
                                                                    const XvaMarketRiskSettings_& riskSettings);
} // namespace Dal::Xva::Detail
