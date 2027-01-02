#pragma once

#include <dal/model/gsrslvcalibration.hpp>
#include <dal/model/gsrslvpricinginternal.hpp>

namespace Dal::GSRSLVCalibrationInternal {
    // Bumped risk fits need the solution and active bounds, without pricing/Jacobian diagnostics.
    GSRSLVCalibrationResult_ FitModel(const GSRSLVModelData_& initial,
                                      const Vector_<CalibrationQuote_>& quotes,
                                      const Vector_<GSRSLVCalibrationParameter_>& parameters,
                                      const GSRSLVCalibrationSettings_& settings);
    GSRSLVCalibrationResult_ FitModelWithPricer(const GSRSLVModelData_& initial,
                                                const Vector_<CalibrationQuote_>& quotes,
                                                const Vector_<GSRSLVCalibrationParameter_>& parameters,
                                                const GSRSLVCalibrationSettings_& settings,
                                                const GSRSLVPricingInternal::PreparedPricer_& pricer);
} // namespace Dal::GSRSLVCalibrationInternal
