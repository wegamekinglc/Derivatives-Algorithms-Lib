#pragma once

#include <dal-public/src/pricingmethods.hpp>
#include <dal-public/src/value.hpp>

namespace Dal {
    struct ValuationSnapshot_ {
        String_ archive_, fingerprint_;
        std::map<String_, double> values_;
    };

    [[nodiscard]] ValuationSnapshot_ CaptureScriptValuation(const Handle_<ScriptProductData_>& product,
                                                            const Handle_<ModelData_>& model,
                                                            int paths,
                                                            const ScriptValuationSettings_& valuation = {},
                                                            const MonteCarloSettings_& simulation = {});
    [[nodiscard]] ValuationSnapshot_ CaptureEquityValuation(const PricingRequest_& request);
    [[nodiscard]] std::map<String_, double> ReplayValuation(const String_& archive, const String_& fingerprint);
} // namespace Dal
