#pragma once

#include <dal/model/gsreuropean.hpp>

namespace Dal::GSRInternal {
    Vector_<GSRPriceResult_> PriceEuropeanOptions(const MultiFactorGSRModelData_& model,
                                                  const Vector_<EuropeanRateOption_>& options,
                                                  const GSRPricingSettings_& settings = {});
} // namespace Dal::GSRInternal
