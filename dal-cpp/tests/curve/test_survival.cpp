#include <gtest/gtest.h>

#include <cmath>

#include <dal/curve/survival.hpp>

using Dal::Date_;
using Dal::Exception_;
using Dal::HazardPillar_;
using Dal::SurvivalCurve_;
using Dal::Vector_;
using Dal::AAD::Clear;
using Dal::AAD::Number_;
using Dal::AAD::Tape;

TEST(SurvivalCurveTest, TestFlatAndPiecewiseHazardSurvival) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    {
        const auto flat = SurvivalCurve_::Flat(today, 0.03);
        ASSERT_DOUBLE_EQ(flat.Survival(today), 1.0);
        ASSERT_NEAR(flat.Survival(y1), std::exp(-0.03), 1e-15);
        ASSERT_NEAR(flat.Survival(y3), std::exp(-0.09), 1e-15);
        ASSERT_NEAR(flat.DefaultProbability(y1, y3), std::exp(-0.03) - std::exp(-0.09), 1e-15);
        ASSERT_DOUBLE_EQ(flat.HazardRate(y2), 0.03);
    }

    {
        const SurvivalCurve_ curve(today, Vector_<HazardPillar_>{{y1, 0.02}, {y2, 0.05}});
        ASSERT_NEAR(curve.CumulativeHazard(today.AddDays(182)), 0.02 * (182.0 / 365.0), 1e-15);
        ASSERT_NEAR(curve.Survival(y1), std::exp(-0.02), 1e-15);
        ASSERT_NEAR(curve.Survival(y2), std::exp(-0.07), 1e-15);
        // Flat hazard extrapolation beyond the final pillar.
        ASSERT_NEAR(curve.Survival(y3), std::exp(-0.12), 1e-15);
        ASSERT_DOUBLE_EQ(curve.HazardRate(y1), 0.02);
        ASSERT_DOUBLE_EQ(curve.HazardRate(y2), 0.05);
        ASSERT_DOUBLE_EQ(curve.HazardRate(y3), 0.05);
        const auto pillars = curve.Pillars();
        ASSERT_EQ(pillars.size(), 2);
        ASSERT_EQ(pillars[0].through_, y1);
        ASSERT_DOUBLE_EQ(pillars[1].hazard_, 0.05);
    }
}

TEST(SurvivalCurveTest, TestAadAdjoints) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    Clear(*Tape());
    Vector_<Number_> hazards{Number_(0.02), Number_(0.05)};
    Dal::AAD::PutOnTape(hazards.begin(), hazards.end());
    Dal::AAD::NewRecording(*Tape());

    const Dal::Tape::SurvivalCurve_<Number_> curve(today, Vector_<Date_>{y1, y2}, hazards);
    const Number_ dp = curve.DefaultProbability(y1, y3);
    Dal::AAD::Adjoint(dp) = 1.0;
    Dal::AAD::PropagateToStart(*Tape());

    const double s1 = std::exp(-0.02);
    const double s3 = std::exp(-0.12);
    ASSERT_NEAR(Dal::AAD::Value(dp), s1 - s3, 1e-15);
    // d(S(1) - S(3))/dh0 = -1 * S(1) + 1 * S(3); d/dh1 = 0 + 2 * S(3).
    ASSERT_NEAR(Dal::AAD::Adjoint(hazards[0]), -s1 + s3, 1e-14);
    ASSERT_NEAR(Dal::AAD::Adjoint(hazards[1]), 2.0 * s3, 1e-14);
}

TEST(SurvivalCurveTest, TestRejectInvalidInputs) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);

    ASSERT_THROW(SurvivalCurve_(today, Vector_<HazardPillar_>{}), Exception_);
    ASSERT_THROW(SurvivalCurve_(today, Vector_<HazardPillar_>{{today, 0.02}}), Exception_);
    ASSERT_THROW(SurvivalCurve_(today, Vector_<HazardPillar_>{{y1, -0.01}}), Exception_);
    ASSERT_THROW(SurvivalCurve_(today, Vector_<HazardPillar_>{{y1, 0.02}, {y1, 0.03}}), Exception_);

    const auto flat = SurvivalCurve_::Flat(today, 0.03);
    ASSERT_THROW(static_cast<void>(flat.Survival(today.AddDays(-1))), Exception_);
    ASSERT_THROW(static_cast<void>(flat.DefaultProbability(y1, today)), Exception_);
}
