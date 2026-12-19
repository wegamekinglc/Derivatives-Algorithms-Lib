#pragma once

#include <dal/curve/eventcurve.hpp>
#include <dal/curve/termcurves.hpp>

namespace Dal::MeetingExample {
    inline const Date_ TODAY(2029, 12, 3), START(2029, 12, 12), END(2030, 1, 14), PAY(2030, 1, 16);
    inline const Ccy_ USD("USD");
    inline const TermCollateral_ CSA{USD, CollateralType_("OIS"), "CSA1"};
    inline const TermIndex_ BASE{USD, "BASE", PeriodLength_("1M")}, TERM{USD, "TERM1", PeriodLength_("1M")};
    inline const TermCoupon_ COUPON{CSA, TERM, {}, START, START, END, PAY, DayBasis_("ACT_360"), 1.e7, .043};
    inline const PreparedEventCurve_
        DISCOUNT(PAY, {{"Before", TODAY}, {"After", Date_(2029, 12, 19)}}, {{"YearEnd", Date_(2029, 12, 31), Date_(2030, 1, 2)}});
    inline const PreparedEventCurve_ SPREAD(PAY, {{"Spread1", TODAY}, {"Spread2", Date_(2029, 12, 27)}});

    inline TermCurveBook_ Market(const Vector_<>& overnight, const Vector_<>& spreads) {
        const auto discount = DISCOUNT.Build("OIS", "USD", overnight);
        TermCurveBook_ book;
        book.AddDiscount(CSA, discount);
        book.AddProjection(CSA, BASE, discount);
        book.AddSpreadProjection(CSA, TERM, BASE, SPREAD.Build("spread", "USD", spreads));
        return book;
    }

    inline CurveInstrumentGeometry_ Geometry(const PreparedEventCurve_& plan) {
        CurveInstrumentGeometry_ geometry;
        geometry.today_ = TODAY;
        geometry.knotDates_ = plan.KnotDates();
        geometry.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        return geometry;
    }
} // namespace Dal::MeetingExample
