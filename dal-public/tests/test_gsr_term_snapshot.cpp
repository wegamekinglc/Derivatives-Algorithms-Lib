#include <gtest/gtest.h>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/gsrtermsnapshot.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 1, 5), END(2027, 1, 5);

    Handle_<DiscountCurve_> Curve(double logDf) { return DiscountLogDFNew("curve", "USD", {TODAY, END}, {0.0, logDf}); }
} // namespace

TEST(GsrTermSnapshotTest, TestPreserveOrderAndUseNamedSpreadParent) {
    const Vector_<GsrTermProjection_> projections{{"B", "3M", Curve(-0.01), "A", "3M"}, {"A", "3M", Curve(-0.04), {}, {}}};
    const auto snapshot = SnapshotGSRTermCurves("rates", "OIS", "CSA1", Curve(-0.02), projections, {TODAY, END});
    const TermCollateral_ collateral{Ccy_("USD"), CollateralType_("OIS"), "CSA1"};
    ASSERT_EQ(snapshot->projectionTenors_.size(), 2u);
    ASSERT_EQ(snapshot->projectionTenors_[0], collateral.ProjectionRoute({Ccy_("USD"), "B", PeriodLength_("3M")}));
    ASSERT_EQ(snapshot->projectionTenors_[1], collateral.ProjectionRoute({Ccy_("USD"), "A", PeriodLength_("3M")}));
    ASSERT_NEAR(snapshot->projectionLogDF_(0, 1), -0.05, 1e-14);
    ASSERT_NEAR(snapshot->projectionLogDF_(1, 1), -0.04, 1e-14);
    ASSERT_NEAR(snapshot->discountLogDF_[1], -0.02, 1e-14);
}

TEST(GsrTermSnapshotTest, TestRejectMissingDuplicateAndIncompleteRoutes) {
    const GsrTermProjection_ direct{"A", "3M", Curve(-0.04), {}, {}};
    const auto snapshot = [&](const Vector_<GsrTermProjection_>& projections) {
        return SnapshotGSRTermCurves("rates", "OIS", "CSA1", Curve(-0.02), projections, {TODAY, END});
    };
    ASSERT_THROW(snapshot({direct, direct}), Exception_);
    ASSERT_THROW(snapshot({{"B", "3M", Curve(-0.01), "A", "3M"}}), Exception_);
    ASSERT_THROW(snapshot({{"B", "3M", Curve(-0.01), "A", {}}}), Exception_);
    ASSERT_THROW(snapshot({{"B", "3M", Curve(-0.01), {}, "3M"}}), Exception_);
    ASSERT_THROW(static_cast<void>(SnapshotGSRTermCurves("rates", "OIS", "CSA1", {}, {direct}, {TODAY, END})), Exception_);
}
