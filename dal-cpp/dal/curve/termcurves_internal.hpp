#pragma once

#include <dal/curve/termcurves.hpp>

namespace Dal {
    struct TermCurveBindings_ {
        struct Entry_ {
            PeriodLength_ tenor_;
            // An absent primary curve selects the active candidate.
            Handle_<DiscountCurve_> background_, factor_;
        };
        TermCollateral_ collateral_;
        String_ targetRoute_;
        std::map<std::string, Entry_> entries_;

        void Validate(const CurveInstrumentCalibrationSpec_& spec) const;
        void ValidateRoutes(const Vector_<CurveScriptRoute_>& routes) const;
        void Freeze();
    };
} // namespace Dal
