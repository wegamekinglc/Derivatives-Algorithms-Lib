#pragma once

#include <dal/curve/curvescriptevaluation.hpp>
#include <dal/curve/ratecashflowpricing.hpp>

namespace Dal {
    CurveScriptEvaluationRequest_
    MakeOisTradeScriptRequest(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& activeComponent);
} // namespace Dal
