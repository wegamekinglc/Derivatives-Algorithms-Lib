#include <dal-public/src/gsrtermsnapshot.hpp>

namespace Dal {
    Handle_<GSRCurveData_> SnapshotGSRTermCurves(const String_& name,
                                                const String_& collateralType,
                                                const String_& agreement,
                                                const Handle_<DiscountCurve_>& discount,
                                                const Vector_<GsrTermProjection_>& projections,
                                                const Vector_<Date_>& nodes) {
        REQUIRE(discount, "GSR term snapshot requires a discount curve");
        const TermCollateral_ csa{discount->ccy_, CollateralType_(collateralType), agreement};
        TermCurveBook_ book;
        book.AddDiscount(csa, discount);
        Vector_<TermIndex_> indices;
        for (const auto& row : projections) {
            REQUIRE(row.baseFamily_.empty() == row.baseTenor_.empty(), "Supply both base family and base tenor for a spread projection");
            indices.push_back({csa.currency_, row.family_, PeriodLength_(row.tenor_)});
            if (row.baseFamily_.empty())
                book.AddProjection(csa, indices.back(), row.curve_);
        }
        // Resolve parents after all direct projections, preserving the requested route order.
        for (size_t i = 0; i < indices.size(); ++i) {
            const auto& row = projections[i];
            if (!row.baseFamily_.empty())
                book.AddSpreadProjection(csa, indices[i], {csa.currency_, row.baseFamily_, PeriodLength_(row.baseTenor_)}, row.curve_);
        }
        return SnapshotGSRTermCurves(name, book, csa, indices, nodes);
    }
} // namespace Dal
