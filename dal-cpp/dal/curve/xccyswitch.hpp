#pragma once

#include <dal/curve/xccyinstrument.hpp>
#include <dal/math/vectors.hpp>

namespace Dal {
    struct XccyCashPeriod_ {
        Date_ start_, end_;
        XccyCashCollateral_ collateral_;
    };

    class XccyCashSchedule_ {
        Vector_<XccyCashPeriod_> periods_;
        XccyCashCollateral_ collateral_;

        static XccyCashCollateral_ Route(const Vector_<XccyCashPeriod_>& periods);

    public:
        explicit XccyCashSchedule_(Vector_<XccyCashPeriod_> periods);
        [[nodiscard]] const Vector_<XccyCashPeriod_>& Periods() const { return periods_; }
        [[nodiscard]] const XccyCashCollateral_& Collateral() const { return collateral_; }
        [[nodiscard]] static XccyCashSchedule_ FromRoute(const String_& route);
    };
} // namespace Dal
