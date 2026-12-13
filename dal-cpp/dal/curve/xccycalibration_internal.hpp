#pragma once

#include <dal/curve/xccycalibration.hpp>

namespace Dal::XccyCalibrationInternal {
    // Resolve an original component registration to its frozen node coordinates, if any.
    const DiscountCurve_* ResolveComponent(const CrossCurrencyMarket_& market, const DiscountCurve_* component);

    // Reuse the validated base snapshot without capturing another one for each shock.
    CrossCurrencyCalibrationResult_ RefitBasis(const XccyBasisRefitInputs_& inputs, double spot);
} // namespace Dal::XccyCalibrationInternal
