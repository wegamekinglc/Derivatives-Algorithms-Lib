#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>

#include <dal/curve/survival.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/collateraladvanced.hpp>
#include <dal/risk/xva/regulatorycapital.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/serialization.hpp>
#include <dal/risk/xva/simmmva.hpp>
#include <dal/risk/xva/snapshot.hpp>

using namespace Dal;
using namespace Dal::Xva;

namespace {
    double ExpM1RatioP8(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    Handle_<GSRCurveData_> BuildFlatCurveP8(const Date_& today, int maxYears, double flatRate, const String_& ccy = "EUR") {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(today.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        return Handle_<GSRCurveData_>(
            new GSRCurveData_("curve_" + ccy, today, ccy, nodes, logDf, Vector_<String_>{}, Matrix_<>(0, static_cast<int>(nodes.size()))));
    }

    Handle_<GSRModelData_> BuildGsr1FP8(const Date_& today, int maxYears, double flatRate, double vol, double mr) {
        const auto curve = BuildFlatCurveP8(today, maxYears, flatRate);
        Vector_<Date_> knots;
        Vector_<> gV, hV;
        for (int y = 0; y < maxYears; ++y) {
            knots.push_back(today.AddDays(y * 365));
            const double t = static_cast<double>(y);
            hV.push_back(std::exp(-mr * t) * ExpM1RatioP8(-mr));
            gV.push_back(vol * std::exp(mr * t) * std::sqrt(ExpM1RatioP8(2.0 * mr)));
        }
        Handle_<GSRVolData_> v(new GSRVolData_("vol1f", knots, gV, knots, hV));
        return Handle_<GSRModelData_>(new GSRModelData_("gsr1f", curve, v));
    }

    Handle_<MultiFactorGSRModelData_> BuildGsr2FP8(const Date_& today, int maxYears, double flatRate) {
        const auto curve = BuildFlatCurveP8(today, maxYears, flatRate);
        Vector_<Date_> knots;
        Matrix_<> g(2, maxYears), h(2, maxYears);
        const double mr[2] = {0.03, 0.25};
        const double sig[2] = {0.010, 0.008};
        for (int y = 0; y < maxYears; ++y) {
            knots.push_back(today.AddDays(y * 365));
            const double t = static_cast<double>(y);
            for (int f = 0; f < 2; ++f) {
                h(f, y) = std::exp(-mr[f] * t) * ExpM1RatioP8(-mr[f]);
                g(f, y) = sig[f] * std::exp(mr[f] * t) * std::sqrt(ExpM1RatioP8(2.0 * mr[f]));
            }
        }
        Matrix_<> corr(2, 2, -0.35);
        corr(0, 0) = corr(1, 1) = 1.0;
        Handle_<MultiFactorGSRVolData_> v(new MultiFactorGSRVolData_("vol2f", {"f0", "f1"}, knots, g, knots, h, corr));
        return Handle_<MultiFactorGSRModelData_>(new MultiFactorGSRModelData_("gsr2f", curve, v));
    }

    XvaTrade_ MakeAnnualSwapP8(const String_& id,
                               const String_& nsId,
                               const Date_& today,
                               int startYear,
                               int tenorYears,
                               double notional,
                               double fixedRate) {
        XvaTrade_ tr;
        tr.tradeId_ = id;
        tr.nettingSetId_ = nsId;
        for (int y = startYear; y < startYear + tenorYears; ++y) {
            const Date_ s = today.AddDays(y * 365);
            const Date_ e = today.AddDays((y + 1) * 365);
            tr.fixedCoupons_.push_back(FixedCouponSpec_{e, -notional * fixedRate});
            tr.floatCoupons_.push_back(FloatCouponSpec_{s, s, e, e, notional, 1.0, 1.0, 0.0, String_(), std::nullopt});
        }
        return tr;
    }

    XvaEvaluationConfig_ MakeBaseConfigP8(const Date_& today,
                                          int horizonYears,
                                          int stepsPerYear,
                                          size_t nPaths,
                                          CubeRetentionPolicy_ retention = CubeRetentionPolicy_::Value_::None) {
        Vector_<Date_> obs;
        const int totalSteps = horizonYears * stepsPerYear;
        for (int i = 0; i <= totalSteps; ++i)
            obs.push_back(today.AddDays((i * 365) / stepsPerYear));
        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obs);
        cfg.simulation_.nPaths_ = nPaths;
        cfg.simulation_.chunkSize_ = 512;
        cfg.simulation_.seed_ = 20270108;
        cfg.cubeRetention_ = retention;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.40};
        cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.40};
        return cfg;
    }
} // namespace

TEST(XvaPhase8EnterpriseTest, StaticSimmExactFormulaAndConcentration) {
    const auto params = SimmParams_::IsdaV26();
    const auto zeroRes = ComputeStaticSimmIm({}, params);
    EXPECT_DOUBLE_EQ(zeroRes.totalIm_, 0.0);

    // Single IR 5Y sensitivity below concentration threshold: IM = RW(5Y) * |S|
    SimmSensitivityEntry_ ir5y{SimmRiskClass_::InterestRate, "EUR", 5.0, 10000.0};
    const auto singleRes = ComputeStaticSimmIm({ir5y}, params);
    const double expected5y = params.irRiskWeights_[7] * 10000.0;
    EXPECT_NEAR(singleRes.irIm_, expected5y, 1e-8);
    EXPECT_NEAR(singleRes.totalIm_, expected5y, 1e-8);

    // Concentration factor strictly > 1 when |S| > irConcentrationThreshold_
    SimmSensitivityEntry_ hugeIr{SimmRiskClass_::InterestRate, "EUR", 5.0, 4.0 * params.irConcentrationThreshold_};
    const auto concRes = ComputeStaticSimmIm({hugeIr}, params);
    EXPECT_NEAR(concRes.irIm_, 2.0 * params.irRiskWeights_[7] * hugeIr.amount_, 1e-4);

    // Cross-class diversification: IR + FX total < IR + FX sum
    SimmSensitivityEntry_ fxUsd{SimmRiskClass_::Fx, "USD", 0.0, 50000.0};
    const auto multiRes = ComputeStaticSimmIm({ir5y, fxUsd}, params);
    EXPECT_GT(multiRes.fxIm_, 0.0);
    EXPECT_LT(multiRes.totalIm_, multiRes.irIm_ + multiRes.fxIm_);
    EXPECT_GT(multiRes.totalIm_, std::max(multiRes.irIm_, multiRes.fxIm_));
}

TEST(XvaPhase8EnterpriseTest, DynamicSimmAnalyticAndAmcParityAndThreshold) {
    const Date_ today(2026, 1, 5);
    const auto model1f = BuildGsr1FP8(today, 7, 0.02, 0.01, 0.03);
    const auto model2f = BuildGsr2FP8(today, 7, 0.02);
    const double parRate = std::exp(0.02) - 1.0;
    Vector_<XvaTrade_> trades{MakeAnnualSwapP8("SW5Y", "NS1", today, 0, 5, 1.0e7, parRate)};
    const auto cfg = MakeBaseConfigP8(today, 5, 4, 512);

    DynamicSimmMvaConfig_ simmAnalytic;
    simmAnalytic.mode_ = DynamicSimmMode_::AnalyticForwardDelta;
    simmAnalytic.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
    simmAnalytic.retainPathwiseIm_ = true;
    const auto res1f = EvaluateDynamicSimmMva(*model1f, trades, cfg, simmAnalytic);
    const auto res2f = EvaluateDynamicSimmMva(*model2f, trades, cfg, simmAnalytic);

    EXPECT_GT(res1f.t0Im_, 50000.0);
    EXPECT_LT(res1f.mva_, 0.0);
    EXPECT_LT(res2f.mva_, 0.0);
    EXPECT_NEAR(res1f.expectedPostedImProfile_.back(), 0.0, 1e-6);
    EXPECT_GT(res1f.expectedPostedImProfile_.front(), res1f.expectedPostedImProfile_[10]);
    EXPECT_EQ(res1f.pathwisePostedIm_.size(), 512U * cfg.clockGrid_.observationDates_.size());

    // AMC regression derivative mode runs cleanly and yields same-order MVA
    DynamicSimmMvaConfig_ simmAmc = simmAnalytic;
    simmAmc.mode_ = DynamicSimmMode_::AmcRegressionForwardDelta;
    simmAmc.retainPathwiseIm_ = false;
    const auto resAmc = EvaluateDynamicSimmMva(*model1f, trades, cfg, simmAmc);
    EXPECT_LT(resAmc.mva_, 0.0);
    EXPECT_GT(resAmc.peakExpectedIm_, 0.0);
    EXPECT_NEAR(resAmc.mva_, res1f.mva_, 0.45 * std::abs(res1f.mva_));

    // Positive regulatory threshold reduces |MVA|; zero spread yields zero MVA
    DynamicSimmMvaConfig_ simmThresh = simmAnalytic;
    simmThresh.imThreshold_ = 0.5 * res1f.t0Im_;
    const auto resThresh = EvaluateDynamicSimmMva(*model1f, trades, cfg, simmThresh);
    EXPECT_LT(std::abs(resThresh.mva_), std::abs(res1f.mva_));

    DynamicSimmMvaConfig_ simmZeroSp = simmAnalytic;
    simmZeroSp.imFundingSpread_ = SpreadCurve_::Flat(today, 0.0);
    EXPECT_NEAR(EvaluateDynamicSimmMva(*model1f, trades, cfg, simmZeroSp).mva_, 0.0, 1e-12);
}

TEST(XvaPhase8EnterpriseTest, DynamicSimmMvaCompiledJitAadMatchesAadetAndFd) {
    const Date_ today(2026, 1, 5);
    const auto model = BuildGsr1FP8(today, 7, 0.02, 0.01, 0.03);
    const double parRate = std::exp(0.02) - 1.0;
    Vector_<XvaTrade_> trades{MakeAnnualSwapP8("SW5Y", "NS1", today, 0, 5, 1.0e7, parRate)};
    auto cfg = MakeBaseConfigP8(today, 5, 4, 256);
    cfg.counterpartyCredit_ = CreditPartyInput_{
        SurvivalCurve_(today, {today.AddDays(365), today.AddDays(5 * 365)}, {0.025, 0.035}), 0.40};
    cfg.ownCredit_ = CreditPartyInput_{
        SurvivalCurve_(today, {today.AddDays(365), today.AddDays(5 * 365)}, {0.015, 0.022}), 0.40};

    DynamicSimmMvaConfig_ simmCfg;
    simmCfg.imFundingSpread_ = SpreadCurve_{today, {today.AddDays(2 * 365), today.AddDays(5 * 365)}, {0.007, 0.011}};
    const auto mvaRes = EvaluateDynamicSimmMva(*model, trades, cfg, simmCfg);

    DynamicSimmMvaRiskResult_ jitRisk;
    {
        AAD::EngineScope_ forceJit("jit");
        jitRisk = ComputeDynamicSimmMvaRisk(mvaRes, cfg, simmCfg);
    }
    DynamicSimmMvaRiskResult_ tapeRisk;
    {
        AAD::EngineScope_ forceTape("aadet");
        tapeRisk = ComputeDynamicSimmMvaRisk(mvaRes, cfg, simmCfg);
    }

    if (AAD::JitAvailable()) {
        EXPECT_TRUE(jitRisk.aadDiagnostics_.usedCompiledJit_);
    }
    EXPECT_FALSE(tapeRisk.aadDiagnostics_.usedCompiledJit_);
    EXPECT_NEAR(jitRisk.mva_, mvaRes.mva_, 1e-9);
    ASSERT_EQ(jitRisk.mvaSensitivities_.size(), tapeRisk.mvaSensitivities_.size());
    for (size_t i = 0; i < jitRisk.mvaSensitivities_.size(); ++i)
        EXPECT_NEAR(jitRisk.mvaSensitivities_[i], tapeRisk.mvaSensitivities_[i], 1e-9);

    // Central FD check on first IM funding spread knot and riskWeightScale_
    const double eps = 1e-5;
    auto up = simmCfg, dn = simmCfg;
    up.imFundingSpread_.rates_[0] += eps;
    dn.imFundingSpread_.rates_[0] -= eps;
    const double fdSp0 = (ComputeDynamicSimmMvaRisk(mvaRes, cfg, up).mva_ -
                          ComputeDynamicSimmMvaRisk(mvaRes, cfg, dn).mva_) /
                         (2.0 * eps);
    EXPECT_NEAR(jitRisk.mvaSensitivities_[0], fdSp0, 1e-4 * (1.0 + std::abs(fdSp0)));

    // Risk weight scale is the last parameter: linear in scale -> exact MVA / scale
    const double rwSens = jitRisk.mvaSensitivities_.back();
    EXPECT_NEAR(rwSens, mvaRes.mva_ / simmCfg.simmParams_.riskWeightScale_, 1e-8);
}

TEST(XvaPhase8EnterpriseTest, SaCcrExactBcbs279UnmarginedAndMarginedAndForward) {
    // 10Y EUR payer swap 10M + 5Y EUR receiver swap 4M + 1Y EURUSD FX forward 2M
    SaCcrTradeInput_ sw10{"T1", "NS1", SaCcrAssetClass_::InterestRate, "EUR", 1.0e7, +1.0, 0.0, 10.0, 1.0, 0.0, 50000.0};
    SaCcrTradeInput_ sw5{"T2", "NS1", SaCcrAssetClass_::InterestRate, "EUR", 4.0e6, -1.0, 0.0, 5.0, 1.0, 0.0, -10000.0};
    SaCcrTradeInput_ fx1{"T3", "NS1", SaCcrAssetClass_::Fx, "EURUSD", 2.0e6, +1.0, 0.0, 1.0, 1.0, 0.0, 5000.0};
    Vector_<SaCcrTradeInput_> trades{sw10, sw5, fx1};

    const auto unm = ComputeSaCcrEad(trades);
    const double sd10 = (1.0 - std::exp(-0.5)) / 0.05;
    const double sd5 = (1.0 - std::exp(-0.25)) / 0.05;
    const double d3 = 1.0e7 * sd10;
    const double d2 = -4.0e6 * sd5;
    const double expectedIr = 0.005 * std::sqrt(d2 * d2 + d3 * d3 + 1.4 * d2 * d3);
    const double expectedFx = 0.04 * 2.0e6;
    EXPECT_NEAR(unm.replacementCost_, 45000.0, 1e-8);
    EXPECT_NEAR(unm.irAddOn_, expectedIr, 1e-6);
    EXPECT_NEAR(unm.fxAddOn_, expectedFx, 1e-6);
    EXPECT_DOUBLE_EQ(unm.multiplier_, 1.0);
    EXPECT_NEAR(unm.ead_, 1.4 * (45000.0 + expectedIr + expectedFx), 1e-5);

    // Over-collateralized margined netting set drives multiplier < 1 and lower EAD
    SaCcrMarginTerms_ marg;
    marg.isMargined_ = true;
    marg.currentCollateral_ = 400000.0;
    marg.threshold_ = 0.0;
    marg.mta_ = 0.0;
    marg.mporBusinessDays_ = 10;
    const auto mRes = ComputeSaCcrEad(trades, marg);
    EXPECT_DOUBLE_EQ(mRes.replacementCost_, 0.0);
    EXPECT_LT(mRes.multiplier_, 1.0);
    EXPECT_GT(mRes.multiplier_, 0.05);
    EXPECT_LT(mRes.ead_, unm.ead_);

    // Forward EAD profile decays to 0 after max maturity (10Y)
    const Date_ today(2026, 1, 5);
    Vector_<Date_> obs{today, today.AddDays(5 * 365), today.AddDays(11 * 365)};
    Vector_<> ee{45000.0, 20000.0, 0.0};
    const auto fwdEad = ComputeForwardSaCcrEadProfile(trades, obs, ee);
    EXPECT_GT(fwdEad[0], fwdEad[1]);
    EXPECT_DOUBLE_EQ(fwdEad[2], 0.0);
}

TEST(XvaPhase8EnterpriseTest, BaCvaAndSaCvaFromAadSensitivities) {
    BaCvaCounterpartyInput_ cpA{"CP_A", 0.05, 1.0e6, 5.0, 0.0, 5.0, 1.0};
    BaCvaCounterpartyInput_ cpB{"CP_B", 0.03, 2.0e6, 4.0, 0.0, 4.0, 1.0};
    const auto unhedged = ComputeBaCvaCapital({cpA, cpB});
    EXPECT_GT(unhedged.kReduced_, 0.0);
    EXPECT_NEAR(unhedged.kFull_, unhedged.kReduced_, 1e-10);

    // Adding single-name CDS hedge + index hedge strictly lowers kFull
    cpA.singleNameHedgeNotional_ = 5.0e5;
    BaCvaIndexHedgeInput_ idxHedge{0.015, 5.0e5, 5.0};
    const auto hedged = ComputeBaCvaCapital({cpA, cpB}, {idxHedge});
    EXPECT_LT(hedged.kHedged_, unhedged.kReduced_);
    EXPECT_LT(hedged.kFull_, unhedged.kFull_);

    // Feed real DAL AAD sensitivities directly into SA-CVA
    const Date_ today(2026, 1, 5);
    const auto model = BuildGsr1FP8(today, 6, 0.02, 0.01, 0.03);
    const double parRate = std::exp(0.02) - 1.0;
    Vector_<XvaTrade_> trades{MakeAnnualSwapP8("SW4Y", "NS1", today, 0, 4, 1.0e7, parRate)};
    const auto cfg = MakeBaseConfigP8(today, 4, 4, 256);
    const auto baseXva = EvaluateGsrPortfolioXva(*model, trades, cfg);
    const auto mktRisk = EvaluateGsrPortfolioXvaMarketRisk(*model, trades, cfg);
    const auto credRisk = ComputeCreditCurveRisk(baseXva, cfg);
    Vector_<SaCvaSensitivity_> saSens;
    for (size_t i = 0; i < mktRisk.cvaSensitivities_.size(); ++i)
        saSens.push_back(SaCvaSensitivity_{"IR", "EUR", mktRisk.cvaSensitivities_[i], 0.0, 0.0});
    for (size_t i = 0; i < credRisk.cvaCounterpartyHazardDelta_.size(); ++i)
        saSens.push_back(SaCvaSensitivity_{"CounterpartyCredit", "CP1", credRisk.cvaCounterpartyHazardDelta_[i], 0.0, 0.0});
    const auto saRes = ComputeSaCvaCapital(saSens);
    EXPECT_GT(saRes.irCapital_, 0.0);
    EXPECT_GT(saRes.creditCapital_, 0.0);
    EXPECT_NEAR(saRes.totalCapital_, saRes.deltaCapital_ + saRes.vegaCapital_, 1e-12);
}

TEST(XvaPhase8EnterpriseTest, ImmCcrEffectiveEeAndBaselIrbMonotonicity) {
    const Date_ today(2026, 1, 5);
    Vector_<Date_> dates{today, today.AddDays(91), today.AddDays(182), today.AddDays(365), today.AddDays(3 * 365)};
    // Dip at 182d must be flattened by non-decreasing EEE over [0, 1Y]
    Vector_<> ee{0.0, 100000.0, 60000.0, 80000.0, 40000.0};
    ImmCapitalConfig_ cfg;
    cfg.pd_ = 0.01;
    cfg.lgd_ = 0.45;
    const auto base = ComputeImmCcrCapital(dates, ee, cfg);
    EXPECT_DOUBLE_EQ(base.effectiveEeProfile_[1], 100000.0);
    EXPECT_DOUBLE_EQ(base.effectiveEeProfile_[2], 100000.0);
    EXPECT_DOUBLE_EQ(base.effectiveEeProfile_[3], 100000.0);
    EXPECT_NEAR(base.ead_, 1.4 * base.effectiveEpe_, 1e-10);
    EXPECT_GT(base.effectiveMaturity_, 1.0);
    EXPECT_GT(base.ccrCapital_, 0.0);

    auto highPd = cfg;
    highPd.pd_ = 0.05;
    EXPECT_GT(ComputeImmCcrCapital(dates, ee, highPd).ccrCapital_, base.ccrCapital_);

    auto largeFi = cfg;
    largeFi.isLargeFinancialInstitution_ = true;
    EXPECT_GT(ComputeImmCcrCapital(dates, ee, largeFi).ccrCapital_, base.ccrCapital_);
}

TEST(XvaPhase8EnterpriseTest, ForwardKvaAndRecursiveCoupledFvaPicardConvergence) {
    const Date_ today(2026, 1, 5);
    const auto model = BuildGsr1FP8(today, 6, 0.02, 0.01, 0.03);
    const double parRate = std::exp(0.02) - 1.0;
    Vector_<XvaTrade_> trades{MakeAnnualSwapP8("SW4Y", "NS1", today, 0, 4, 1.0e7, parRate - 0.005)};
    const auto cfg = MakeBaseConfigP8(today, 4, 4, 512);
    const auto baseXva = EvaluateGsrPortfolioXva(*model, trades, cfg);
    const auto saInputs = BuildSaCcrInputsFromXvaTrades(trades, today, "EUR");

    RecursiveXvaConfig_ recCfg;
    recCfg.capitalMode_ = RegulatoryCapitalMode_::CombinedImmPlusBaCva;
    recCfg.capitalHurdleRate_ = 0.10;
    recCfg.borrowingSpread_ = SpreadCurve_::Flat(today, 0.015);
    recCfg.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
    recCfg.capitalFundingOffsetFraction_ = 1.0;
    const auto coupled = EvaluateRegulatoryKvaAndRecursiveXva(baseXva, cfg, recCfg, saInputs);

    EXPECT_TRUE(coupled.converged_);
    EXPECT_LT(coupled.finalResidual_, 1e-8);
    EXPECT_GT(coupled.t0RegulatoryCapital_, 0.0);
    EXPECT_LT(coupled.kva_, 0.0);
    // Capital funding relief phi_K = 1 reduces borrowing cost -> coupledFva > uncoupledFva in ValueImpact
    EXPECT_GT(coupled.fundingCapitalRelief_, 0.0);
    EXPECT_GT(coupled.coupledFva_, coupled.uncoupledFva_);

    // SA-CCR + IRB mode also converges cleanly
    recCfg.capitalMode_ = RegulatoryCapitalMode_::SaCcrIrb;
    const auto saMode = EvaluateRegulatoryKvaAndRecursiveXva(baseXva, cfg, recCfg, saInputs);
    EXPECT_TRUE(saMode.converged_);
    EXPECT_GT(saMode.t0RegulatoryCapital_, 0.0);
}

TEST(XvaPhase8EnterpriseTest, CheapestToDeliverCollateralSelection) {
    const Date_ today(2026, 1, 5);
    CollateralAssetSpec_ eurCash{"EUR_CASH", "EUR", CollateralAssetType_::Cash, 0.0, 0.0, SpreadCurve_::Flat(today, 0.0020)};
    CollateralAssetSpec_ usdCash{"USD_CASH", "USD", CollateralAssetType_::Cash, 0.0, 0.08, SpreadCurve_::Flat(today, 0.0005)};
    CollateralAssetSpec_ sovBond{
        "BUND_5Y", "EUR", CollateralAssetType_::SovereignBond, 0.02, 0.0, SpreadCurve_::Flat(today, 0.0040)};
    const auto sel = SelectCheapestToDeliverCollateral({eurCash, usdCash, sovBond}, today);
    EXPECT_EQ(sel.postedAssetId_, "USD_CASH");
    EXPECT_EQ(sel.receivedAssetId_, "BUND_5Y");
    EXPECT_GT(sel.ctdOptionalitySpread_, 0.0);
}

TEST(XvaPhase8EnterpriseTest, AdvancedCollateralSegregatedImHaircutsAndDisputes) {
    const Date_ today(2026, 1, 5);
    const auto model = BuildGsr1FP8(today, 6, 0.02, 0.01, 0.03);
    const double parRate = std::exp(0.02) - 1.0;
    Vector_<XvaTrade_> trades{MakeAnnualSwapP8("SW4Y", "NS1", today, 0, 4, 1.0e7, parRate - 0.004)};
    auto cfg = MakeBaseConfigP8(today, 4, 4, 512, CubeRetentionPolicy_::Value_::NettingSetOnly);
    auto baseVm = CsaTerms_::Symmetric("NS1", 10000.0, 2000.0, 14);
    baseVm.marginCallBoundary_ = cfg.paymentBoundary_;
    baseVm.finalMaturityDate_ = today.AddDays(4 * 365);
    cfg.csaAgreements_.push_back(baseVm);
    const auto baseRes = EvaluateGsrPortfolioXva(*model, trades, cfg);

    // 1. Degenerate cash-only zero-haircut zero-IM no-dispute matches standard CSA CVA to machine precision
    AdvancedCsaSpec_ cashOnly;
    cashOnly.baseVmCsa_ = baseVm;
    cashOnly.borrowingSpread_ = SpreadCurve_::Flat(today, 0.012);
    cashOnly.lendingSpread_ = SpreadCurve_::Flat(today, 0.006);
    cashOnly.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
    const auto resCash = EvaluateAdvancedCollateralXva(baseRes, cfg, cashOnly);
    EXPECT_NEAR(resCash.cva_, baseRes.totalCva_, 1e-10);
    EXPECT_DOUBLE_EQ(resCash.cvaImBenefit_, 0.0);
    EXPECT_DOUBLE_EQ(resCash.cvaHaircutCost_, 0.0);

    // 2. Segregated received IM reduces |CVA| without changing FVA!
    AdvancedCsaSpec_ withIm = cashOnly;
    withIm.imSegregated_ = true;
    withIm.vmRehypothecable_ = true;
    withIm.receivedImProfileOrCube_ = Vector_<>(baseRes.observationDates_.size(), 150000.0);
    withIm.postedImProfileOrCube_ = Vector_<>(baseRes.observationDates_.size(), 150000.0);
    const auto resIm = EvaluateAdvancedCollateralXva(baseRes, cfg, withIm);
    EXPECT_GT(resIm.cvaImBenefit_, 0.0);
    EXPECT_LT(std::abs(resIm.cva_), std::abs(resCash.cva_));
    EXPECT_NEAR(resIm.fva_, resCash.fva_, 1e-10);
    EXPECT_LT(resIm.mva_, 0.0);

    // 3. Non-cash & FX haircuts increase |CVA|; margin disputes increase |CVA| and count events
    AdvancedCsaSpec_ hcDisp = withIm;
    hcDisp.eligibleAssets_.push_back(CollateralAssetSpec_{
        "CORP_USD", "USD", CollateralAssetType_::CorporateBond, 0.10, 0.08, SpreadCurve_::Flat(today, 0.003)});
    hcDisp.disputePolicy_.enabled_ = true;
    hcDisp.disputePolicy_.disputeThresholdAmount_ = 5000.0;
    hcDisp.disputePolicy_.disputeLagDays_ = 120;
    hcDisp.disputePolicy_.undisputedDeliveryFraction_ = 0.25;
    const auto resHcDisp = EvaluateAdvancedCollateralXva(baseRes, cfg, hcDisp);
    EXPECT_GT(resHcDisp.cvaHaircutCost_, 0.0);
    EXPECT_GT(resHcDisp.disputeEventCount_, 0U);
    EXPECT_GT(std::abs(resHcDisp.cva_), std::abs(resIm.cva_));

    // 4. Non-rehypothecable VM changes FVA
    AdvancedCsaSpec_ segVm = cashOnly;
    segVm.vmRehypothecable_ = false;
    EXPECT_NE(EvaluateAdvancedCollateralXva(baseRes, cfg, segVm).fva_, resCash.fva_);
}

TEST(XvaPhase8EnterpriseTest, TradeExposureChunkBinarySerializationFloat64AndFloat32) {
    const Date_ today(2026, 1, 5);
    TradeExposureChunk_ chunk;
    chunk.identity_.modelDigest_ = "GSR1F_TEST_DIGEST";
    chunk.identity_.numeraireCcy_ = "EUR";
    chunk.identity_.simGrid_ = {today, today.AddDays(365)};
    chunk.identity_.rngSignature_ = "MT19937_SEED_42";
    chunk.identity_.pathOffset_ = 0;
    chunk.identity_.pathCount_ = 4;
    chunk.tradeIds_ = {"T1", "T2"};
    chunk.nettingSetIds_ = {"NS1", "NS1"};
    chunk.observationDates_ = {today, today.AddDays(365)};
    chunk.mtm_ = Vector_<>(16, 0.0);
    chunk.discountFactors_ = Vector_<>(8, 0.98);
    for (size_t i = 0; i < 16; ++i)
        chunk.mtm_[i] = 1234.5678 * static_cast<double>(i + 1);

    BinarySerializationStats_ st64, st32;
    auto bytes64 = SerializeTradeExposureChunk(chunk, BinaryPrecisionMode_::Float64Lossless, &st64);
    auto bytes32 = SerializeTradeExposureChunk(chunk, BinaryPrecisionMode_::Float32Compact, &st32);
    EXPECT_LT(st32.serializedBytes_, st64.serializedBytes_);

    const auto dec64 = DeserializeTradeExposureChunk(bytes64, &chunk.identity_);
    const auto dec32 = DeserializeTradeExposureChunk(bytes32, &chunk.identity_);
    for (size_t i = 0; i < chunk.mtm_.size(); ++i) {
        EXPECT_DOUBLE_EQ(dec64.mtm_[i], chunk.mtm_[i]);
        EXPECT_NEAR(dec32.mtm_[i], chunk.mtm_[i], 1e-5 * std::abs(chunk.mtm_[i]) + 1e-6);
    }

    // Checksum corruption and ScenarioIdentity mismatch must throw
    bytes64[bytes64.size() / 2] ^= 0xFF;
    EXPECT_THROW((void)DeserializeTradeExposureChunk(bytes64), Exception_);
    ScenarioIdentity_ wrongId = chunk.identity_;
    wrongId.modelDigest_ = "WRONG_DIGEST";
    EXPECT_THROW((void)DeserializeTradeExposureChunk(bytes32, &wrongId), Exception_);
}

TEST(XvaPhase8EnterpriseTest, NettingSetSnapshotBinarySerializationAndFastIncremental) {
    const Date_ today(2026, 1, 5);
    const auto model = BuildGsr1FP8(today, 6, 0.02, 0.01, 0.03);
    const auto wrongModel = BuildGsr1FP8(today, 6, 0.025, 0.01, 0.03);
    const double parRate = std::exp(0.02) - 1.0;
    Vector_<XvaTrade_> baseTrades{
        MakeAnnualSwapP8("B1", "NS1", today, 0, 4, 5.0e6, parRate),
        MakeAnnualSwapP8("B2", "NS2", today, 0, 4, -3.0e6, parRate)};
    Vector_<XvaTrade_> candTrades{MakeAnnualSwapP8("NEW1", "NS1", today, 0, 4, 2.0e6, parRate - 0.002)};
    auto cfg = MakeBaseConfigP8(today, 4, 4, 256);
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS1", 25000.0, 5000.0, 14));

    const auto snap = BuildGsrNettingSetSnapshot(*model, baseTrades, cfg);
    const auto incOrig = EvaluateFastIncrementalFromSnapshot(snap, candTrades);

    BinarySerializationStats_ st64, st32;
    const auto tmpPath = (std::filesystem::temp_directory_path() / "dal_xva_p8_snap_test.bin").string();
    SaveNettingSetSnapshotToFile(snap, String_(tmpPath), BinaryPrecisionMode_::Float64Lossless, &st64);
    const auto loaded64 = LoadNettingSetSnapshotFromFile(String_(tmpPath), Handle_<ModelData_>(model), cfg, true);
    std::remove(tmpPath.c_str());

    const auto bytes32 = SerializeNettingSetSnapshot(snap, BinaryPrecisionMode_::Float32Compact, &st32);
    EXPECT_LT(st32.serializedBytes_, static_cast<size_t>(0.65 * static_cast<double>(st64.serializedBytes_)));
    const auto loaded32 = DeserializeNettingSetSnapshot(bytes32, Handle_<ModelData_>(model), cfg, true);

    const auto inc64 = EvaluateFastIncrementalFromSnapshot(loaded64, candTrades);
    const auto inc32 = EvaluateFastIncrementalFromSnapshot(loaded32, candTrades);
    EXPECT_NEAR(inc64.incrementalCva_, incOrig.incrementalCva_, 1e-10);
    EXPECT_NEAR(inc64.incrementalDva_, incOrig.incrementalDva_, 1e-10);
    EXPECT_NEAR(inc32.incrementalCva_, incOrig.incrementalCva_, 1e-3 * (1.0 + std::abs(incOrig.incrementalCva_)));

    // Wrong model digest must be rejected when verifyModelDigest = true
    EXPECT_THROW((void)DeserializeNettingSetSnapshot(bytes32, Handle_<ModelData_>(wrongModel), cfg, true), Exception_);
}
