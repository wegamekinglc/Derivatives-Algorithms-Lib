#pragma once

#include <dal/curve/ratecashflowpricing.hpp>

namespace Dal {
    struct XccyFxSpotRefitSide_ {
        std::optional<double> pv_;
        std::optional<double> maxAbsResidual_;
        String_ status_;
        String_ error_;
    };

    struct XccyFxSpotRefitDeltaResult_ {
        XccyFxSpotDeltaResult_ fixed_;
        XccyFxSpotRefitSide_ up_, down_;
        std::optional<double> refitDelta_;
        std::optional<double> difference_;
        String_ status_;
    };

    // Absolute domestic-per-foreign spot step. Difference is refitted minus fixed-curve Delta.
    Vector_<XccyFxSpotRefitDeltaResult_>
    XccyFxSpotRefitDeltaBatch(const Vector_<RateTradeDefinition_>& trades, const CrossCurrencyCalibrationResult_& base, double step);
} // namespace Dal
