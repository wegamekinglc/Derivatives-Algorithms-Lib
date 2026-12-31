#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/gsr.hpp>
#include <dal-public/src/xvavaluation.hpp>

using namespace Dal;

TEST(XvaFacadeTest, TestCdsBootstrapToGsrXvaPipeline) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    const auto df = DiscountLogDFNew("discount", "EUR", {today, y3}, {0.0, -0.06});
    const CdsSchedule_ cdsSchedule{today, {y1, y2, y3}, 0.4, true, 0};
    const double par1 = PriceCreditDefaultSwap({today, {y1}, 0.4, true, 0}, 1.0, 0.0, {{y1, 0.03}}, *df).fairSpread_;
    const double par2 = PriceCreditDefaultSwap({today, {y1, y2}, 0.4, true, 0}, 1.0, 0.0, {{y1, 0.03}, {y2, 0.03}}, *df).fairSpread_;
    const double par3 = PriceCreditDefaultSwap(cdsSchedule, 1.0, 0.0, {{y1, 0.03}, {y2, 0.03}, {y3, 0.03}}, *df).fairSpread_;

    const auto survival = BuildSurvivalCurveFromCdsQuotes(cdsSchedule, {{y1, par1}, {y2, par2}, {y3, par3}}, *df);
    ASSERT_NEAR(survival.Survival(y3), std::exp(-0.09), 1e-10);

    Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", today, "EUR", {today, y1, y2, y3}, {0.0, -0.02, -0.04, -0.06}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> model(new GSRModelData_("gsr1f", curve, vol));

    XvaTrade_ swap;
    swap.tradeId_ = "EUR_SWAP";
    swap.nettingSetId_ = "NS_MAIN";
    const double kAtm = std::expm1(0.02);
    swap.fixedCoupons_.push_back({y3, -1.0e6 * kAtm});
    swap.floatCoupons_.push_back({y2, y2, y3, y3, 1.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {2048, 512, 0, "mrg32", 99};
    cfg.counterpartyCredit_ = CreditPartyInput_{survival, 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    const auto res = EvaluateGsrPortfolioXva(model, {swap}, cfg);
    ASSERT_EQ(res.nettingSets_.size(), 1);
    ASSERT_LT(res.totalCva_, 0.0);
    ASSERT_GT(res.totalDva_, 0.0);
    ASSERT_GT(res.CvaCharge(), 100.0);
    ASSERT_NEAR(res.nettingSets_[0].tradeCvaAllocation_[0], res.totalCva_, 1e-12);
    ASSERT_THROW(static_cast<void>(EvaluateGsrPortfolioXva(Handle_<ModelData_>(), {swap}, cfg)), Exception_);
}
