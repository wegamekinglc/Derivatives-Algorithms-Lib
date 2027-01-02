//
// Created by dal-tester on 2026/8/15.
//

#include <gtest/gtest.h>

#include <limits>

#include <dal-public/src/interp.hpp>
#include <dal/math/buffercapacity.hpp>

using Dal::String_;
using Dal::Vector_;

TEST(InterpTest, TestNewLinearExactAtKnots) {
    const Vector_<> x = {1., 2., 3., 4., 5.};
    const Vector_<> y = {2.5, 3.5, 1.7, 2.8, 3.6};

    const auto f = Dal::Interp1NewLinear(String_("dal_public_interp_knots"), x, y);

    for (size_t i = 0; i < x.size(); ++i)
        ASSERT_DOUBLE_EQ((*f)(x[i]), y[i]);
}

TEST(InterpTest, TestNewLinearInterpolatesBetweenKnots) {
    const Vector_<> x = {1., 2., 3., 4., 5.};
    const Vector_<> y = {2.5, 3.5, 1.7, 2.8, 3.6};

    const auto f = Dal::Interp1NewLinear(String_("dal_public_interp_mid"), x, y);

    // midpoint between knots is the average of the bracketing values
    for (size_t i = 0; i + 1 < x.size(); ++i)
        ASSERT_NEAR((*f)(0.5 * (x[i] + x[i + 1])), 0.5 * (y[i] + y[i + 1]), 1e-10);
}

TEST(InterpTest, TestNewLinearFlatExtrapolation) {
    const Vector_<> x = {1., 2., 3., 4., 5.};
    const Vector_<> y = {2.5, 3.5, 1.7, 2.8, 3.6};

    const auto f = Dal::Interp1NewLinear(String_("dal_public_interp_flat"), x, y);

    ASSERT_DOUBLE_EQ((*f)(0.0), y.front());
    ASSERT_DOUBLE_EQ((*f)(100.0), y.back());
}

TEST(InterpTest, TestFactoriesAndBatchedEvaluation) {
    const Dal::Vector_<> x{0.0, 1.0, 2.0};
    const Dal::Vector_<> y{1.0, 3.0, 5.0};
    const Dal::Vector_<> points{0.0, 0.5, 2.0};
    const Dal::Vector_<Dal::Handle_<Dal::Interp1_>> interpolators{
        Dal::Interp1NewLinear("linear", x, y), Dal::Interp1NewLinearSmoothed("smoothed", x, y, 0.0), Dal::Interp1NewCubic("cubic", x, y, {1}, {2.0})};
    for (const auto& interpolator : interpolators) {
        const auto values = Dal::Interp1Get(interpolator, points);
        ASSERT_EQ(3U, values.size());
        for (int index = 0; index < 3; ++index)
            ASSERT_NEAR(1.0 + 2.0 * points[index], values[index], 1e-10);
    }
}

TEST(InterpTest, TestPositiveSmoothingUsesLegacyFirstDifferencePenalty) {
    const auto interpolator = Dal::Interp1NewLinearSmoothed("smoothed", {0.0, 1.0, 2.0}, {1.0, 3.0, 5.0}, 1.0);
    const auto values = Dal::Interp1Get(interpolator, {0.0, 1.0, 2.0});
    ASSERT_DOUBLE_EQ(1.0, values[0]);
    ASSERT_NEAR(11.0 / 3.0, values[1], 1e-10);
    ASSERT_NEAR(13.0 / 3.0, values[2], 1e-10);
}

TEST(InterpTest, TestSmoothedCurveRejectsSingularAndNonfiniteFits) {
    const Vector_<> x{0.0, 1.0, 2.0};
    const Vector_<> y{1.0, 3.0, 5.0};
    const double inf = std::numeric_limits<double>::infinity();
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, y, 1.0, {0., 1., 1.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, y, 1.0, {1., 0., 0.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, y, 0.0, {1., 0., 1.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, y, 1.0, {1., -1., 1.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, y, 1.0, {1., inf, 1.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, y, inf), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", {0., 1., inf}, y, 1.0), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", x, {1., inf, 5.}, 1.0), Dal::Exception_);
    const auto valid = Dal::Interp1NewLinearSmoothed("valid", x, y, 1.0, {1., 0., 1.});
    ASSERT_DOUBLE_EQ((*valid)(1.0), 5.0);
}

TEST(InterpTest, TestAdjacentSmoothingUsesBothIntervalsAndActualWidths) {
    const Vector_<> x{0.0, 1.0, 3.0};
    const Vector_<> y{1.0, 3.0, 5.0};
    const auto fit = Dal::Interp1NewLinearSmoothedAdjacent("irregular", x, y, 1.0);
    ASSERT_NEAR((*fit)(0.), 21.0 / 11.0, 1.e-13);
    ASSERT_NEAR((*fit)(1.), 31.0 / 11.0, 1.e-13);
    ASSERT_NEAR((*fit)(3.), 47.0 / 11.0, 1.e-13);
    const auto tiny = Dal::Interp1NewLinearSmoothedAdjacent("tiny", {0., 1.e-12}, {0., 1.}, 1.e-12);
    ASSERT_NEAR((*tiny)(0.), 1.0 / 3.0, 1.e-13);
    ASSERT_NEAR((*tiny)(1.e-12), 2.0 / 3.0, 1.e-13);
}

TEST(InterpTest, TestAdjacentSmoothingAcceptsConstrainedZeroWeights) {
    const Vector_<> x{0., 1., 2.};
    const Vector_<> y{1., 3., 5.};
    const auto fit = Dal::Interp1NewLinearSmoothedAdjacent("partial", x, y, 1.0, {0., 1., 1.});
    ASSERT_NEAR((*fit)(0.), 11.0 / 3.0, 1.e-13);
    ASSERT_NEAR((*fit)(1.), 11.0 / 3.0, 1.e-13);
    ASSERT_NEAR((*fit)(2.), 13.0 / 3.0, 1.e-13);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothedAdjacent("bad", x, y, 1.0, {0., 0., 0.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothedAdjacent("bad", x, y, 0.0, {0., 1., 1.}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothedAdjacent("bad", {0., 1., 1.}, y, 1.0), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothedAdjacent("bad", x, y, 1.0, {0., 1.}), Dal::Exception_);
}

TEST(InterpTest, TestBilinearCartesianEvaluation) {
    Dal::Matrix_<> values(2, 2);
    values(0, 0) = 1.0;
    values(0, 1) = 4.0;
    values(1, 0) = 3.0;
    values(1, 1) = 6.0;
    const auto interpolator = Dal::Interp2NewLinear("plane", {0.0, 1.0}, {0.0, 1.0}, values);
    const auto result = Dal::Interp2Get(interpolator, {0.25, 0.75}, {0.0, 0.5, 1.0});
    ASSERT_EQ(2, result.Rows());
    ASSERT_EQ(3, result.Cols());
    ASSERT_DOUBLE_EQ(1.5, result(0, 0));
    ASSERT_DOUBLE_EQ(3.0, result(0, 1));
    ASSERT_DOUBLE_EQ(5.5, result(1, 2));
}

TEST(InterpTest, TestBilinearCartesianEvaluationReusesOutputWithoutScratch) {
    Dal::Matrix_<> values(2, 3);
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 3; ++j)
            values(i, j) = 2.0 * i + j;
    const auto interpolator = Dal::Interp2NewLinear("plane", {0., 1.}, {0., 1., 2.}, values);
    const Vector_<> x{-1., 0.25, 2.};
    const Vector_<> y{0.5, 1., 1.5, 3.};
    Dal::Matrix_<> result(3, 4);
    Dal::BufferCapacityBudget_ budget(0);
    const Dal::BufferCapacityScope_ scope(&budget);
    Dal::Interp2Get(interpolator, x, y, &result);
    ASSERT_DOUBLE_EQ(0.5, result(0, 0));
    ASSERT_DOUBLE_EQ(1.5, result(1, 1));
    ASSERT_DOUBLE_EQ(2.0, result(1, 2));
    ASSERT_DOUBLE_EQ(4.0, result(2, 3));
    ASSERT_EQ(budget.PeakCapacityBytes(), 0);
}

TEST(InterpTest, TestRejectsInvalidHandlesAndSplineSettings) {
    ASSERT_THROW(Dal::Interp1Get({}, {0.0}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp2Get({}, {0.0}, {0.0}), Dal::Exception_);
    ASSERT_THROW(Dal::Interp1NewLinearSmoothed("bad", {0.0, 1.0}, {0.0, 1.0}, -1.0), Dal::Exception_);

    const auto rejectBoundary = [](const Vector_<int>& orders, const Vector_<>& values, const char* reason) {
        try {
            Dal::Interp1NewCubic("bad", {0., 1., 2.}, {0., 1., 0.}, orders, values);
            FAIL() << "Accepted invalid spline boundary";
        } catch (const Dal::Exception_& error) {
            ASSERT_NE(String_(error.what()).find(reason), String_::npos) << error.what();
        }
    };
    ASSERT_NO_FATAL_FAILURE(rejectBoundary({0}, {}, "Boundary order must be in the range"));
    ASSERT_NO_FATAL_FAILURE(rejectBoundary({2, 4}, {}, "Boundary order must be in the range"));
    ASSERT_NO_FATAL_FAILURE(rejectBoundary({}, {1.0}, "without specifying order"));
    ASSERT_NO_FATAL_FAILURE(rejectBoundary({1, 2, 3}, {}, "two boundary conditions"));
    ASSERT_NO_FATAL_FAILURE(rejectBoundary({2}, {0., 1., 2.}, "two boundary conditions"));
}
