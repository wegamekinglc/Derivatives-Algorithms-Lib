#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/gsr.hpp>
#include <dal-public/src/xvavaluation.hpp>
#include <dal/model/blackscholes.hpp>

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

TEST(XvaFacadeTest, TestBilateralCsaAndIncrementalPipeline) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const Date_ tail = y3.AddDays(14);

    Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", today, "EUR", {today, y1, y2, y3, tail}, {0.0, -0.02, -0.04, -0.06, -0.06 * (1109.0 / 1095.0)},
                          Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> model(new GSRModelData_("gsr1f", curve, vol));

    const double kAtm = std::expm1(0.02);
    XvaTrade_ swapA;
    swapA.tradeId_ = "A";
    swapA.nettingSetId_ = "NS_CSA";
    swapA.fixedCoupons_.push_back({y3, -10.0e6 * kAtm});
    swapA.floatCoupons_.push_back({y2, y2, y3, y3, 10.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    XvaTrade_ swapB;
    swapB.tradeId_ = "B";
    swapB.nettingSetId_ = "NS_CSA";
    swapB.fixedCoupons_.push_back({y3, 8.0e6 * (kAtm - 0.001)});
    swapB.floatCoupons_.push_back({y2, y2, y3, y3, -8.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::WithMpor(today, {today, y1, y2, y3}, 14);
    cfg.simulation_ = {2048, 512, 0, "mrg32", 101};
    cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_CSA", 5000.0, 1000.0, 14));

    const auto incr = EvaluateIncrementalGsrPortfolioXva(model, {swapA}, {swapB}, cfg);
    ASSERT_TRUE(incr.combined_.nettingSets_[0].hasCsa_);
    ASSERT_NEAR(incr.incrementalCva_, incr.combined_.totalCva_ - incr.base_.totalCva_, 1e-12);
    const auto& ns = incr.combined_.nettingSets_[0];
    ASSERT_NEAR(ns.tradeCvaAllocation_[0] + ns.tradeCvaAllocation_[1] + ns.collateralCvaAllocation_, ns.cva_, 1e-10);
}

TEST(XvaFacadeTest, TestPhase3CreditMarketRiskFtdAndBermudanPipeline) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", today, "EUR", {today, y1, y2, y3}, {0.0, -0.02, -0.04, -0.06}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> model(new GSRModelData_("gsr1f", curve, vol));

    const double kAtm = std::expm1(0.02);
    XvaTrade_ swap;
    swap.tradeId_ = "EUR_SWAP";
    swap.nettingSetId_ = "NS_P3";
    // Slightly off-ATM at t=0 so M(0) does not sit identically on the non-differentiable max(0,0) kink during hard-max FD verification.
    swap.fixedCoupons_.push_back({y3, -1.0e6 * (kAtm + 0.001)});
    swap.floatCoupons_.push_back({y2, y2, y3, y3, 1.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    const auto df = DiscountLogDFNew("disc", "EUR", {today, y3}, {0.0, -0.06});
    const CdsSchedule_ cdsSched{today, {y1, y2, y3}, 0.4, true, 0};
    const Vector_<CdsQuote_> cQuotes{{y1, 0.015}, {y2, 0.018}, {y3, 0.022}};
    const auto cSurv = BuildSurvivalCurveFromCdsQuotes(cdsSched, cQuotes, *df);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {1024, 512, 0, "mrg32", 123};
    cfg.defaultWeightMode_ = DefaultWeightMode_::Value_::BilateralFirstToDefault;
    cfg.counterpartyCredit_ = CreditPartyInput_{cSurv, 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    const auto base = EvaluateGsrPortfolioXva(model, {swap}, cfg);
    const CdsQuoteRiskContext_ cdsCtx{cdsSched, cQuotes, df};
    const auto creditRisk = ComputeCreditCurveRisk(base, cfg, cdsCtx);
    ASSERT_NEAR(creditRisk.cva_, base.totalCva_, 1e-11);
    ASSERT_EQ(creditRisk.cvaCounterpartyCs01_.size(), 3);

    XvaMarketRiskSettings_ rs;
    rs.verifyWithFiniteDiff_ = true;
    rs.maxFdChecks_ = 10;
    const auto mktRisk = EvaluateGsrPortfolioXvaMarketRisk(model, {swap}, cfg, rs);
    ASSERT_NEAR(mktRisk.cva_, base.totalCva_, 1e-11 * std::max(1.0, std::abs(base.totalCva_)));
    ASSERT_LT(mktRisk.maxFdCvaRelError_, 1e-5);

    BermudanSwaptionSpec_ berm;
    berm.tradeId_ = "BERM_3NC1";
    berm.nettingSetId_ = "NS_P3";
    berm.trainingPaths_ = 2048;
    for (int exY = 1; exY <= 2; ++exY) {
        berm.exerciseDates_.push_back(today.AddDays(exY * 365));
        XvaTrade_ u;
        u.tradeId_ = "U_" + String_(std::to_string(exY));
        u.nettingSetId_ = "NS_P3";
        for (int y = exY; y < 3; ++y) {
            const Date_ s = today.AddDays(y * 365);
            const Date_ e = today.AddDays((y + 1) * 365);
            u.fixedCoupons_.push_back({e, -1.0e6 * kAtm});
            u.floatCoupons_.push_back({s, s, e, e, 1.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});
        }
        berm.underlyingSwaps_.push_back(std::move(u));
    }

    const auto portRes = EvaluateGsrPortfolioWithBermudansXva(model, {swap}, {berm}, cfg);
    ASSERT_EQ(portRes.bermudanDiagnostics_.size(), 1);
    ASSERT_GT(portRes.bermudanDiagnostics_[0].pv_, 0.0);
    ASSERT_EQ(portRes.xva_.tradeIds_.size(), 2);
}

TEST(XvaFacadeTest, TestPhase4MultiCcyAndFullFundingCapitalPipeline) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);

    Handle_<GSRCurveData_> eurC(new GSRCurveData_("eurc", today, "EUR", {today, y1, y2}, {0.0, -0.02, -0.04}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> eurV(new GSRVolData_("eurv", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> eurM(new GSRModelData_("eur", eurC, eurV));

    Handle_<GSRCurveData_> usdC(new GSRCurveData_("usdc", today, "USD", {today, y1, y2}, {0.0, -0.04, -0.08}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> usdV(new GSRVolData_("usdv", {today}, {0.011}, {today}, {1.0}));
    Handle_<ModelData_> usdM(new GSRModelData_("usd", usdC, usdV));

    MultiCcyGsrFxModel_ mcModel;
    mcModel.name_ = "eur_usd";
    mcModel.domesticModel_ = eurM;
    mcModel.foreignCurrencies_.push_back({"USD", usdM, 0.90, {today}, {0.10}, {}});
    mcModel.jointCorrelation_ = Matrix_<>(3, 3, 0.0);
    mcModel.jointCorrelation_(0, 0) = mcModel.jointCorrelation_(1, 1) = mcModel.jointCorrelation_(2, 2) = 1.0;
    mcModel.jointCorrelation_(0, 1) = mcModel.jointCorrelation_(1, 0) = 0.30;

    MultiCcyXvaTrade_ fwd;
    fwd.tradeId_ = "FX_2Y";
    fwd.nettingSetId_ = "NS_MC";
    fwd.fxForwards_.push_back({"USD", y2, 1.0e6, -0.90e6});

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2});
    cfg.simulation_ = {1024, 512, 0, "mrg32", 42};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    MultiCcyDiagnostics_ diag;
    const auto mcRes = EvaluateMultiCcyPortfolioXva(mcModel, {fwd}, cfg, &diag);
    ASSERT_EQ(diag.foreignCurrencies_.size(), 1);
    ASSERT_LT(mcRes.totalCva_, 0.0);

    FundingCapitalConfig_ fc;
    fc.fva_.enabled_ = true;
    fc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01);
    fc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
    fc.mva_.enabled_ = true;
    fc.mva_.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
    fc.mva_.imScaleFactor_ = 0.25;
    fc.kva_.enabled_ = true;
    fc.kva_.hurdleRate_ = SpreadCurve_::Flat(today, 0.10);

    const auto full = EvaluateFundingAndCapitalXva(mcRes, cfg, fc, 0.0);
    ASSERT_LT(full.fca_, 0.0);
    ASSERT_LT(full.mva_, 0.0);
    ASSERT_LT(full.kva_, 0.0);
    ASSERT_NEAR(full.AdjustedPortfolioValue(), full.TotalXvaValueImpact(), 1e-12);
}

TEST(XvaFacadeTest, TestPhase6SnapshotSecondOrderAllocationAndFullProfileRisk) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", today, "EUR", {today, y1, y2, y3}, {0.0, -0.02, -0.04, -0.06}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> model(new GSRModelData_("gsr1f", curve, vol));

    const double kAtm = std::expm1(0.02);
    XvaTrade_ swapA, swapB;
    swapA.tradeId_ = "A";
    swapA.nettingSetId_ = "NS1";
    swapA.fixedCoupons_.push_back({y3, -2.0e6 * (kAtm + 0.001)});
    swapA.floatCoupons_.push_back({y2, y2, y3, y3, 2.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});
    swapB.tradeId_ = "B";
    swapB.nettingSetId_ = "NS1";
    swapB.fixedCoupons_.push_back({y3, 1.0e6 * (kAtm - 0.001)});
    swapB.floatCoupons_.push_back({y2, y2, y3, y3, -1.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {1024, 512, 0, "mrg32", 55};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS1", 3000.0, 500.0, 0));

    const auto snap = BuildGsrNettingSetSnapshot(model, {swapA}, cfg);
    const auto fastInc = EvaluateFastIncrementalFromSnapshot(snap, {swapB});
    const auto refInc = EvaluateIncrementalGsrPortfolioXva(model, {swapA}, {swapB}, cfg);
    ASSERT_NEAR(fastInc.incrementalCva_, refInc.incrementalCva_, 1e-10);

    XvaSecondOrderRiskSettings_ so;
    so.smoothEpsilon_ = 50.0;
    const auto cg = EvaluateGsrPortfolioXvaSecondOrderRisk(model, {swapA, swapB}, cfg, so);
    ASSERT_GT(cg.crossGamma_.Rows(), 0);
    ASSERT_GT(cg.crossGamma_.Cols(), 0);

    const auto alloc = ComputeXvaTradeAllocation(model, {swapA, swapB}, cfg);
    ASSERT_EQ(alloc.nettingSets_.size(), 1);
    const auto& ns = alloc.nettingSets_[0];
    ASSERT_NEAR(ns.tradeCvaAllocation_[0] + ns.tradeCvaAllocation_[1] + ns.baselineCollateralCva_, ns.nettingSetCva_, 1e-9);

    FundingCapitalConfig_ fc;
    fc.fva_.enabled_ = true;
    fc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01);
    fc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
    const auto profRisk = ComputeFullXvaProfileRisk(refInc.combined_, cfg, fc);
    ASSERT_FALSE(profRisk.parameterLabels_.empty());
    ASSERT_EQ(profRisk.totalXvaSensitivities_.size(), profRisk.parameterLabels_.size());
}

TEST(XvaFacadeTest, TestPhase7CrossAssetScriptAndAdvancedCreditPipeline) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);

    Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve_p7", today, "EUR", {today, y1, y2}, {0.0, -0.02, -0.04}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> vol(new GSRVolData_("vol_p7", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> gsr1f(new GSRModelData_("gsr1f_p7", curve, vol));

    XvaTrade_ swap;
    swap.tradeId_ = "S_P7";
    swap.nettingSetId_ = "NS_P7";
    swap.fixedCoupons_.push_back({y2, -2.0e6 * std::expm1(0.02)});
    swap.floatCoupons_.push_back({y1, y1, y2, y2, 2.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2});
    cfg.simulation_ = {512, 256, 0, "mrg32", 73};
    cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    // 1. CIR++ WWR, Correlated Bilateral, and Replacement Closeout via DAL::public.
    CirPlusPlusCreditSpec_ cirSpec;
    cirSpec.targetSurvival_ = SurvivalCurve_::Flat(today, 0.03);
    cirSpec.marketCorrelations_ = {0.5};
    CirPlusPlusWwrResult_ cirDiag;
    const auto cirRes = EvaluateGsrPortfolioCirWwrXva(gsr1f, {swap}, cfg, cirSpec, std::nullopt, &cirDiag);
    ASSERT_LT(cirDiag.maxCounterpartySurvivalError_, 1e-6);
    ASSERT_LT(cirRes.totalCva_, 0.0);

    const auto baseRes = EvaluateGsrPortfolioXva(gsr1f, {swap}, cfg);
    const auto corrRes = EvaluateCorrelatedBilateralXva(baseRes, cfg, {0.0, 0.4, SimultaneousDefaultConvention_::Proportional});
    ASSERT_LT(corrRes.cva_, 0.0);
    const auto replRes = EvaluateReplacementCloseoutXva(baseRes, cfg, CloseoutValuationMode_::ReplacementCloseout);
    ASSERT_TRUE(std::isfinite(replRes.replacementCva_));

    // 2. Cross-Asset Hybrid (EUR rates + EUR Equity BS) & Generic Script AMC.
    CrossAssetHybridModel_ crossModel;
    crossModel.name_ = "facade_cross";
    crossModel.ratesFx_.name_ = "facade_eur";
    crossModel.ratesFx_.domesticModel_ = gsr1f;
    crossModel.equities_.push_back({"EQ1", "EUR", 100.0, 0.01, EquityVolModel_::BlackScholes, {today}, {0.20}, {}, 1.0, 0.01, 3.0});
    crossModel.jointCorrelation_ = Matrix_<>(2, 2, 0.0);
    crossModel.jointCorrelation_(0, 0) = crossModel.jointCorrelation_(1, 1) = 1.0;
    CrossAssetXvaTrade_ eqTr;
    eqTr.tradeId_ = "EQ_OPT";
    eqTr.nettingSetId_ = "NS_EQ";
    eqTr.equityOptions_.push_back({"EQ1", y1, y1, 1000.0, 100.0, true, true});
    const auto crossRes = EvaluateCrossAssetPortfolioXva(crossModel, {eqTr}, cfg);
    ASSERT_GT(crossRes.portfolioEe_[0], 0.0);

    const Handle_<ModelData_> bs(new BSModelData_("bs_facade", 100.0, 0.20, 0.03, 0.01));
    const Handle_<Script::ScriptProductData_> prod(new Script::ScriptProductData_("call_facade", {Cell_(y1)}, {"n PAYS max(spot() - 100.0, 0.0)"}));
    ScriptExoticSpec_ sp;
    sp.tradeId_ = "SCRIPT_CALL";
    sp.nettingSetId_ = "NS_SC";
    sp.product_ = prod;
    sp.trainingPaths_ = 512;
    const auto scRes = EvaluateScriptExoticExposure(bs, sp, cfg);
    ASSERT_GT(scRes.diagnostics_.t0Pv_, 5.0);
}

TEST(XvaFacadeTest, TestPhase8SimmCapitalCollateralAndSerializationPipeline) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve_p8", today, "EUR", {today, y1, y2, y3}, {0.0, -0.02, -0.04, -0.06}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> vol(new GSRVolData_("vol_p8", {today}, {0.01}, {today}, {1.0}));
    Handle_<ModelData_> gsr1f(new GSRModelData_("gsr1f_p8", curve, vol));

    XvaTrade_ swap;
    swap.tradeId_ = "S_P8";
    swap.nettingSetId_ = "NS_P8";
    const double kPar = std::expm1(0.02);
    for (int y = 0; y < 3; ++y) {
        const Date_ s = today.AddDays(y * 365);
        const Date_ e = today.AddDays((y + 1) * 365);
        swap.fixedCoupons_.push_back({e, -5.0e6 * (kPar - 0.003)});
        swap.floatCoupons_.push_back({s, s, e, e, 5.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});
    }

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {256, 256, 0, "mrg32", 88};
    cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    // 1. Dynamic SIMM MVA + JIT AAD
    DynamicSimmMvaConfig_ simmCfg;
    simmCfg.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
    const auto mvaRes = EvaluateDynamicSimmMva(gsr1f, {swap}, cfg, simmCfg);
    ASSERT_GT(mvaRes.t0Im_, 0.0);
    ASSERT_LT(mvaRes.mva_, 0.0);
    const auto mvaRisk = ComputeDynamicSimmMvaRisk(mvaRes, cfg, simmCfg);
    ASSERT_FALSE(mvaRisk.mvaSensitivities_.empty());

    // 2. SA-CCR + IMM + BA-CVA + Coupled Recursive FVA/KVA/MVA
    const auto baseXva = EvaluateGsrPortfolioXva(gsr1f, {swap}, cfg);
    const auto saInputs = BuildSaCcrInputsFromXvaTrades({swap}, today, "EUR");
    const auto saRes = ComputeSaCcrEad(saInputs);
    ASSERT_GT(saRes.ead_, 0.0);
    RecursiveXvaConfig_ recCfg;
    recCfg.postedImProfile_ = mvaRes.expectedPostedImProfile_;
    const auto recRes = EvaluateRegulatoryKvaAndRecursiveXva(baseXva, cfg, recCfg, saInputs);
    ASSERT_TRUE(recRes.converged_);
    ASSERT_LT(recRes.kva_, 0.0);
    ASSERT_GT(recRes.fundingCapitalRelief_, 0.0);

    // 3. Advanced Collateral (CTD + Haircut + Segregated IM + Disputes)
    AdvancedCsaSpec_ advCsa;
    advCsa.baseVmCsa_ = CsaTerms_::Symmetric("NS_P8", 5000.0, 1000.0, 14);
    advCsa.receivedImProfileOrCube_ = mvaRes.expectedReceivedImProfile_;
    advCsa.postedImProfileOrCube_ = mvaRes.expectedPostedImProfile_;
    advCsa.eligibleAssets_.push_back({"BOND", "USD", CollateralAssetType_::SovereignBond, 0.02, 0.08, SpreadCurve_::Flat(today, 0.003)});
    const auto advRes = EvaluateAdvancedCollateralXva(baseXva, cfg, advCsa);
    ASSERT_GT(advRes.cvaImBenefit_, 0.0);
    ASSERT_GT(advRes.cvaHaircutCost_, 0.0);

    // 4. Snapshot Binary Persistence + Reload-to-Incremental
    const auto snap = BuildGsrNettingSetSnapshot(gsr1f, {swap}, cfg);
    const auto bytes = SerializeNettingSetSnapshot(snap, BinaryPrecisionMode_::Float64Lossless);
    const auto reloaded = DeserializeNettingSetSnapshot(bytes, gsr1f, cfg, true);
    const auto incOrig = EvaluateFastIncrementalFromSnapshot(snap, {swap});
    const auto incLoad = EvaluateFastIncrementalFromSnapshot(reloaded, {swap});
    ASSERT_NEAR(incLoad.incrementalCva_, incOrig.incrementalCva_, 1e-10);
}
