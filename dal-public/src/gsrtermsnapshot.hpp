#pragma once

#include <dal/curve/termcurves.hpp>
#include <dal/model/gsrdata.hpp>

namespace Dal {
    struct GsrTermProjection_ {
        String_ family_, tenor_;
        Handle_<DiscountCurve_> curve_;
        String_ baseFamily_, baseTenor_;
    };

    [[nodiscard]] Handle_<GSRCurveData_> SnapshotGSRTermCurves(const String_& name,
                                                              const String_& collateralType,
                                                              const String_& agreement,
                                                              const Handle_<DiscountCurve_>& discount,
                                                              const Vector_<GsrTermProjection_>& projections,
                                                              const Vector_<Date_>& nodes);
} // namespace Dal
