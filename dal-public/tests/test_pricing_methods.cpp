#include <gtest/gtest.h>

#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/pricingmethods.hpp>
#include <dal/model/gsrdata.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28);
    const Date_ EXERCISE(2027, 9, 28);
    const Date_ MATURITY(2028, 9, 28);

    PricingRequest_ Put(const Vector_<Date_>& dates) {
        PricingRequest_ request;
        request.evaluationDate_ = TODAY;
        request.model_ = NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0);
        request.contract_ = EquityVanilla_{OptionType_("PUT"), 100.0, dates};
        return request;
    }
} // namespace

TEST(PricingMethodsTest, TestEuropeanSelectionAndRepricing) {
    auto request = Put({EXERCISE});
    request.riskOrder_ = 1;
    const auto analytic = ValueByPricingMethod(request);
    ASSERT_EQ(analytic.method_, "Analytic");
    ASSERT_EQ(analytic.riskOrder_, 1);
    ASSERT_NEAR(analytic.price_, 5.573526, 1e-5);
    ASSERT_NEAR(analytic.risks_.at("Delta"), -0.363169, 1e-5);
    request.method_ = "MonteCarlo";
    const auto mc = ValueByPricingMethod(request);
    ASSERT_EQ(mc.engine_, "BlackScholesMC");
    ASSERT_NEAR(mc.price_, analytic.price_, 0.01);
    ASSERT_NEAR(mc.risks_.at("Delta"), analytic.risks_.at("Delta"), 0.002);
}

TEST(PricingMethodsTest, TestTwoDatePutDeclinesAnalyticAndHonorsRequestedOrder) {
    auto request = Put({EXERCISE, MATURITY});
    const auto methods = InspectPricingMethods(request);
    ASSERT_EQ(methods.size(), 3u);
    ASSERT_FALSE(methods[0].reason_.empty());
    ASSERT_TRUE(methods[1].reason_.empty());
    ASSERT_TRUE(methods[2].reason_.empty());
    const auto pde = ValueByPricingMethod(request);
    ASSERT_EQ(pde.method_, "PDE");
    request.method_ = "MonteCarlo";
    const auto mc = ValueByPricingMethod(request);
    ASSERT_EQ(mc.engine_, "LSMC");
    ASSERT_NEAR(mc.price_, pde.price_, 0.05);
    request.riskOrder_ = 1;
    const auto aad = ValueByPricingMethod(request);
    ASSERT_LT(aad.risks_.at("Delta"), 0.0);
    ASSERT_GT(aad.risks_.at("Delta"), -1.0);
    request.riskOrder_ = 2;
    ASSERT_THROW((void)ValueByPricingMethod(request), Exception_);
    request.method_ = "Analytic";
    ASSERT_THROW((void)ValueByPricingMethod(request), Exception_);
}

TEST(PricingMethodsTest, TestSecondOrderSpotRisks) {
    auto request = Put({EXERCISE});
    request.riskOrder_ = 2;
    const auto black = ValueByPricingMethod(request);
    ASSERT_NEAR(black.risks_.at("Gamma"), 0.018762, 1e-6);
    request.method_ = "PDE";
    request.pde_.upper_ = 300.0;
    request.pde_.gridPoints_ = 601;
    const auto pde = ValueByPricingMethod(request);
    ASSERT_EQ(pde.riskOrder_, 2);
    ASSERT_NEAR(pde.risks_.at("Gamma"), black.risks_.at("Gamma"), 1e-3);
    ASSERT_NEAR(pde.risks_.at("Delta"), black.risks_.at("Delta"), 1e-3);
}

TEST(PricingMethodsTest, TestPhysicalSwaptionRequiresStandaloneGsr) {
    InitGlobalData();
    auto request = Put({EXERCISE});
    request.contract_ = Handle_<Script::ScriptProductData_>(new Script::ScriptProductData_(
        "physical", {Cell_("STREAM Swap2Y"), Cell_(EXERCISE)}, {"SWAP USD 2027-09-28 2029-09-28 PAYER 1 0.02", "EXERCISE INTO Swap2Y"}));
    ASSERT_FALSE(InspectPricingMethods(request)[2].reason_.empty());
    ASSERT_THROW((void)ValueByPricingMethod(request), Exception_);
    const Date_ end(2030, 9, 28);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", TODAY, "USD", {TODAY, end}, {0.0, -0.12}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {TODAY}, {0.0}, {TODAY}, {1.0}));
    request.model_ = Handle_<ModelData_>(new GSRModelData_("gsr", curve, vol));
    request.paths_ = 256;
    const auto result = ValueByPricingMethod(request);
    ASSERT_EQ(result.engine_, "PhysicalAMC");
    ASSERT_GT(result.price_, 0.0);
    ASSERT_TRUE(result.risks_.empty());
    request.riskOrder_ = 1;
    const auto aad = ValueByPricingMethod(request);
    ASSERT_FALSE(aad.risks_.empty());
    ASSERT_NEAR(aad.price_, result.price_, 1e-9);
    request.evaluationDate_ = TODAY.AddDays(1);
    ASSERT_FALSE(InspectPricingMethods(request)[2].reason_.empty());
}

TEST(PricingMethodsTest, TestInvalidCalendarAndExecutionFailureDoNotFallThrough) {
    ASSERT_THROW((void)InspectPricingMethods(Put({EXERCISE, EXERCISE})), Exception_);
    auto request = Put({EXERCISE, MATURITY});
    request.pde_.maxWorkUnits_ = 1;
    ASSERT_THROW((void)ValueByPricingMethod(request), Exception_);
}
