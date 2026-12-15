#include <gtest/gtest.h>

#include <dal/curve/jointcalibration.hpp>

#include "jointquoteriskfixtures.hpp"

using namespace Dal;
using namespace JointQuoteRiskFixtures;

namespace {
    JointMultiCurveCalibrationSpec_ BasisSpec(int target, bool layered = false) {
        auto spec = Spec(3, 3, CurveParameterization_::Value_::LOG_DISCOUNT, layered);
        const Date_ maturity = Date::AddMonths(spec.today_, 12);
        spec.curves_[target].instruments_[0].reset(new BasisSwap_(spec.today_, spec.today_, maturity, .0012, Index(1), Leg(3), Index(2), Leg(6)));
        return spec;
    }
} // namespace

TEST(JointBasisTest, TestBothLegsConstrainTheJointFitAndQuoteResponse) {
    for (const bool layered : {false, true})
        for (const int target : {1, 2}) {
            SCOPED_TRACE(target);
            SCOPED_TRACE(layered);
            const auto spec = BasisSpec(target, layered);
            JointMultiCurveCalibrationOptions_ options;
            options.computeEffJacobianInverse_ = true;
            const auto fit = CalibrateJointMultiCurve(spec, options);
            ASSERT_EQ(fit.jacobianModeUsed_, "ANALYTIC");
            ASSERT_LT(fit.jointMaxAbsResidual_, spec.tolerance_);
            ASSERT_EQ(fit.jacobianAtSolution_.Rows(), 3);
            ASSERT_EQ(fit.jacobianAtSolution_.Cols(), 3);
            ASSERT_GT(fit.jacobianAtSolution_(target, 1), 0.);
            ASSERT_LT(fit.jacobianAtSolution_(target, 2), 0.);
            ASSERT_EQ(fit.effJacobianInverse_.Rows(), 3);
            ASSERT_EQ(fit.effJacobianInverse_.Cols(), 3);
            options.jacobianMode_ = CurveJacobianMode_::Value_::BUMPED;
            const auto bumped = CalibrateJointMultiCurve(spec, options);
            ASSERT_EQ(bumped.jacobianModeUsed_, "BUMPED");
            ASSERT_LT(bumped.jointMaxAbsResidual_, spec.tolerance_);
            ASSERT_EQ(bumped.effJacobianInverse_.Rows(), 3);
            ASSERT_EQ(bumped.effJacobianInverse_.Cols(), 3);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    ASSERT_NEAR(fit.effJacobianInverse_(i, j) / spec.tolerance_, bumped.effJacobianInverse_(i, j) / spec.tolerance_, 1e-7);
        }
}

TEST(JointBasisTest, TestMissingUnrelatedOrInactiveProjectionIsRejectedBeforeSolve) {
    for (const auto mode : {CurveJacobianMode_::Value_::ANALYTIC, CurveJacobianMode_::Value_::BUMPED}) {
        JointMultiCurveCalibrationOptions_ options;
        options.jacobianMode_ = mode;
        auto spec = BasisSpec(1);
        spec.curves_.Resize(2);
        ASSERT_THROW(static_cast<void>(CalibrateJointMultiCurve(spec, options)), Exception_);
        spec = BasisSpec(1);
        spec.curves_[1].targetTenor_ = PeriodLength_("1M");
        ASSERT_THROW(static_cast<void>(CalibrateJointMultiCurve(spec, options)), Exception_);
        spec = BasisSpec(1);
        const Date_ maturity = Date::AddMonths(spec.today_, 12);
        for (auto reference : {Index(1), Index(2)}) {
            if (reference.forecastTenor_ == PeriodLength_("6M"))
                reference.useProjectionCurve_ = false;
            spec.curves_[1].instruments_[0].reset(new BasisSwap_(spec.today_, spec.today_, maturity, .0012, Index(1), Leg(3), reference, Leg(6)));
            ASSERT_THROW(static_cast<void>(CalibrateJointMultiCurve(spec, options)), Exception_);
        }
    }
}

TEST(JointBasisTest, TestRejectUnsetBasisLegAndDeclarationKeys) {
    for (const auto mode : {CurveJacobianMode_::Value_::ANALYTIC, CurveJacobianMode_::Value_::BUMPED}) {
        JointMultiCurveCalibrationOptions_ options;
        options.jacobianMode_ = mode;
        auto spec = BasisSpec(1);
        const auto maturity = Date::AddMonths(spec.today_, 12);
        auto reference = Index(2);
        reference.forecastTenor_ = PeriodLength_();
        spec.curves_[1].instruments_[0].reset(new BasisSwap_(spec.today_, spec.today_, maturity, .0012, Index(1), Leg(3), reference, Leg(6)));
        ASSERT_THROW(static_cast<void>(CalibrateJointMultiCurve(spec, options)), Exception_);
        spec.curves_[2].targetTenor_ = PeriodLength_();
        ASSERT_THROW(static_cast<void>(CalibrateJointMultiCurve(spec, options)), Exception_);
        spec = BasisSpec(1);
        spec.curves_[1].targetCollateral_ = CollateralType_();
        ASSERT_THROW(static_cast<void>(CalibrateJointMultiCurve(spec, options)), Exception_);
    }
}
