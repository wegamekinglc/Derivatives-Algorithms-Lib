#pragma once

#include <dal/curve/xccycalibration.hpp>

namespace Dal::XccyCalibrationInternal {
    // Reuse the validated base snapshot without capturing another one for each shock.
    CrossCurrencyCalibrationResult_ RefitBasis(const XccyBasisRefitInputs_& inputs, double spot);
} // namespace Dal::XccyCalibrationInternal
