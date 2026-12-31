#include <gtest/gtest.h>

#include <chrono>
#include <cmath>

#include <dal/curve/survival.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/provenance.hpp>

using Dal::CollateralRoundingMode_;
using Dal::CubeRetentionPolicy_;
using Dal::Date_;
using Dal::Exception_;
using Dal::GSRCurveData_;
using Dal::GSRModelData_;
using Dal::GSRVolData_;
using Dal::Handle_;
using Dal::InsideThresholdPolicy_;
using Dal::Matrix_;
using Dal::PaymentBoundary_;
using Dal::String_;
using Dal::SurvivalCurve_;
using Dal::Vector_;
using Dal::XvaSignConvention_;
using Dal::Xva::AdvanceCollateralBalance;
using Dal::Xva::AggregatePrecomputedExposures;
using Dal::Xva::CollateralFxSpec_;
using Dal::Xva::CreditPartyInput_;
using Dal::Xva::CsaTerms_;
using Dal::Xva::EvaluateGsrPortfolioXva;
using Dal::Xva::EvaluateIncrementalGsrPortfolioXva;
using Dal::Xva::ExposureClockGrid_;
using Dal::Xva::TargetCollateralBalance;
using Dal::Xva::TradeExposureChunk_;
using Dal::Xva::XvaEvaluationConfig_;
using Dal::Xva::XvaTrade_;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    GSRModelData_ BuildAlignedOneFactorGsr(const Date_& valDate, int maxYears, double flatRate, double meanReversion, double sigma) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(valDate.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", valDate, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));

        Vector_<Date_> knotDates;
        Vector_<> gVals;
        Vector_<> hVals;
        for (int k = 0; k < maxYears; ++k) {
            knotDates.push_back(valDate.AddDays(k * 365));
            const double t = static_cast<double>(k);
            hVals.push_back(std::exp(-meanReversion * t) * ExpM1Ratio(-meanReversion));
            gVals.push_back(sigma * std::exp(meanReversion * t) * std::sqrt(ExpM1Ratio(2.0 * meanReversion)));
        }
        Handle_<GSRVolData_> vol(new GSRVolData_("vol", knotDates, gVals, knotDates, hVals));
        return GSRModelData_("gsr1f", curve, vol);
    }

    XvaTrade_ BuildForwardStartSwap(const String_& tradeId,
                                    const String_& nettingSetId,
                                    const Date_& fixingDate,
                                    const Date_& startDate,
                                    const Date_& endDate,
                                    const Date_& payDate,
                                    double notional,
                                    double fixedRate,
                                    bool receiveFloat) {
        const double fltSign = receiveFloat ? 1.0 : -1.0;
        const double fixSign = -fltSign;
        XvaTrade_ trade;
        trade.tradeId_ = tradeId;
        trade.nettingSetId_ = nettingSetId;
        trade.fixedCoupons_.push_back({payDate, fixSign * notional * fixedRate});
        trade.floatCoupons_.push_back({fixingDate, startDate, endDate, payDate, fltSign * notional, 1.0, 1.0, 0.0, String_(), std::nullopt});
        return trade;
    }
} // namespace

TEST(XvaPhase2CsaTest, TestBilateralReturnCallRecurrenceAsymmetryRoundingAndPolicies) {
    // 1. Immunity to the DiffFusion Collateral.jl dropped same-side return-call bug (TA=10, MTA=0).
    {
        const auto csa = CsaTerms_::Symmetric("NS1", 10.0, 0.0, 0);
        // Received side: V drops from 30 -> 12 while X0 = 20 -> must return 18 down to 2.0 (not stay at 20.0).
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(30.0, 20.0, csa), 20.0);
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(12.0, 20.0, csa), 2.0);
        // Posted side: V recovers from -30 -> -12 while X0 = -20 -> must recall 18 back to -2.0 (not stay at -20.0).
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(-30.0, -20.0, csa), -20.0);
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(-12.0, -20.0, csa), -2.0);
    }

    // 2. Inside-threshold policy: RespectMta (default) vs ZeroInsideThreshold vs post-maturity release waiver.
    {
        auto csa = CsaTerms_::Symmetric("NS1", 10.0, 5.0, 0);
        // V = 9 is inside threshold (target = 0), X = 4 -> |delta| = 4 < MTA = 5.
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(9.0, 4.0, csa, false), 4.0);
        // Post-maturity release waives MTA by default so residual dust returns to 0.
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(0.0, 4.0, csa, true), 0.0);
        // Explicit ZeroInsideThreshold waives MTA whenever exposure falls inside thresholds.
        csa.insideThresholdPolicy_ = InsideThresholdPolicy_::Value_::ZeroInsideThreshold;
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(9.0, 4.0, csa, false), 0.0);
    }

    // 3. Asymmetric thresholds, asymmetric MTAs, independent amount, and transfer rounding.
    {
        CsaTerms_ csa;
        csa.nettingSetId_ = "NS_ASYM";
        csa.counterpartyThreshold_ = 100.0;
        csa.ownThreshold_ = 50.0;
        csa.counterpartyMta_ = 20.0;
        csa.ownMta_ = 10.0;
        csa.independentAmount_ = 15.0;
        csa.roundingIncrement_ = 5.0;
        csa.roundingMode_ = CollateralRoundingMode_::Value_::Up;
        csa.Validate();

        ASSERT_DOUBLE_EQ(TargetCollateralBalance(150.0, csa), 65.0);
        ASSERT_DOUBLE_EQ(TargetCollateralBalance(-80.0, csa), -15.0);
        // Positive delta = +18 < counterpartyMta(20) -> no transfer.
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(150.0, 47.0, csa), 47.0);
        // Positive delta = +21 >= counterpartyMta(20), rounded Up to multiple of 5 -> +25.
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(150.0, 44.0, csa), 69.0);
        // Negative delta = -12 <= -ownMta(-10), rounded Up (toward +inf) to multiple of 5 -> -10.
        ASSERT_DOUBLE_EQ(AdvanceCollateralBalance(150.0, 77.0, csa), 67.0);
    }

    ASSERT_EQ(InsideThresholdPolicy_("RespectMta"), InsideThresholdPolicy_::Value_::RespectMta);
    ASSERT_EQ(InsideThresholdPolicy_("ZeroInsideThreshold"), InsideThresholdPolicy_::Value_::ZeroInsideThreshold);
    ASSERT_EQ(Dal::InsideThresholdPolicyListAll().size(), 2);
    ASSERT_EQ(Dal::CollateralRoundingModeListAll().size(), 4);
}

TEST(XvaPhase2CsaTest, TestZeroMporZeroThresholdEliminatesExposure) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
    const double kA = std::expm1(0.02);

    const auto tradeA = BuildForwardStartSwap("A", "NS_ZERO", y2, y2, y3, y3, 10.0e6, kA, true);
    const auto tradeB = BuildForwardStartSwap("B", "NS_ZERO", y2, y2, y3, y3, 8.0e6, kA - 0.001, false);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {2048, 512, 0, "mrg32", 77};
    cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_ZERO", 0.0, 0.0, 0));

    const auto res = EvaluateGsrPortfolioXva(model, {tradeA, tradeB}, cfg);
    ASSERT_EQ(res.nettingSets_.size(), 1);
    ASSERT_TRUE(res.nettingSets_[0].hasCsa_);
    for (double ee : res.portfolioEe_)
        ASSERT_NEAR(ee, 0.0, 1e-10);
    for (double pfe : res.portfolioPfe_)
        ASSERT_NEAR(pfe, 0.0, 1e-10);
    ASSERT_NEAR(res.totalCva_, 0.0, 1e-10);
    ASSERT_NEAR(res.totalDva_, 0.0, 1e-10);
}

TEST(XvaPhase2CsaTest, TestSection7CorrectedBilateralCsaTailReleaseDualClockAndIncremental) {
    // Section 7 portfolio A+B on 32-step/yr grid covering [0, 3 + 1/32], H = 5000, MTA = 1000, MPOR = 1 step (11d).
    // Standard bilateral CSA corrected benchmark (fixing DiffFusion Collateral.jl return-call bug):
    //   CVA ≈ 84.88 EUR (NOT buggy 92.90 EUR), EE(t=2) ≈ 1,978.62 EUR, EE(t=3) ≈ 12,103.87 EUR, EE(t=3+1/32) == 0.
    const Date_ today(2026, 1, 5);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
    const double kA = std::expm1(0.02);
    const double kB = kA - 0.001;

    Vector_<Date_> obsDates;
    for (int k = 0; k <= 97; ++k)
        obsDates.push_back(today.AddDays(static_cast<int>(std::llround(365.0 * k / 32.0))));
    obsDates[64] = y2;
    obsDates[96] = y3;

    const auto tradeA = BuildForwardStartSwap("A", "NS_AB", y2, y2, y3, y3, 10.0e6, kA, true);
    const auto tradeB = BuildForwardStartSwap("B", "NS_AB", y2, y2, y3, y3, 8.0e6, kB, false);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsDates);
    cfg.simulation_ = {16384, 2048, 0, "mrg32", 271828};
    cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
    cfg.signConvention_ = XvaSignConvention_::Value_::ValueImpact;
    cfg.pfeQuantile_ = 0.95;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    auto csa = CsaTerms_::Symmetric("NS_AB", 5000.0, 1000.0, 11);
    csa.marginCallBoundary_ = PaymentBoundary_::Value_::PostPayment;
    cfg.csaAgreements_.push_back(csa);

    const auto t0 = std::chrono::steady_clock::now();
    const auto standaloneCombined = EvaluateGsrPortfolioXva(model, {tradeA, tradeB}, cfg);
    const auto t1 = std::chrono::steady_clock::now();
    const auto incr = EvaluateIncrementalGsrPortfolioXva(model, {tradeA}, {tradeB}, cfg);
    const auto t2 = std::chrono::steady_clock::now();

    // 1. Corrected bilateral CSA benchmark (strictly distinguishing 84.88 from DiffFusion's buggy 92.90).
    const auto& ns = standaloneCombined.nettingSets_[0];
    ASSERT_NEAR(standaloneCombined.CvaCharge(), 84.88, std::max(2.0, 3.0 * standaloneCombined.totalCvaStdError_));
    ASSERT_LT(standaloneCombined.CvaCharge(), 89.0);
    ASSERT_NEAR(ns.ee_[64], 1978.62, 120.0);
    ASSERT_NEAR(ns.ee_[96], 12103.87, 450.0);
    // Tail step t = 3 + 1/32 releases frozen collateral completely -> EE == 0.
    ASSERT_NEAR(ns.ee_[97], 0.0, 1e-10);

    // 2. Three-way Euler attribution (Trade A + Trade B + Collateral leg == NettingSet CVA / DVA).
    ASSERT_EQ(ns.tradeCvaAllocation_.size(), 2);
    ASSERT_NEAR(ns.tradeCvaAllocation_[0] + ns.tradeCvaAllocation_[1] + ns.collateralCvaAllocation_, ns.cva_, 1e-9);
    ASSERT_NEAR(ns.tradeDvaAllocation_[0] + ns.tradeDvaAllocation_[1] + ns.collateralDvaAllocation_, ns.dva_, 1e-9);

    // 3. True single-pass incremental xVA matches standalone combined bit-for-bit and satisfies exact difference identity.
    const auto standaloneBase = EvaluateGsrPortfolioXva(model, {tradeA}, cfg);
    ASSERT_DOUBLE_EQ(incr.combined_.totalCva_, standaloneCombined.totalCva_);
    ASSERT_DOUBLE_EQ(incr.base_.totalCva_, standaloneBase.totalCva_);
    ASSERT_NEAR(incr.incrementalCva_, standaloneCombined.totalCva_ - standaloneBase.totalCva_, 1e-12);
    ASSERT_NEAR(incr.IncrementalCvaCharge(), standaloneCombined.CvaCharge() - standaloneBase.CvaCharge(), 1e-12);
    // Adding offsetting B under CSA reduces CVA charge (negative incremental charge / positive value impact).
    ASSERT_LT(incr.IncrementalCvaCharge(), -150.0);
    ASSERT_GT(incr.IncrementalValueImpact(), 0.0);
    ASSERT_EQ(incr.nettingSets_.size(), 1);
    ASSERT_NEAR(incr.nettingSets_[0].incrementalCva_, incr.incrementalCva_, 1e-12);
    // Single-pass incremental cost stays well below 2x standalone (typically ~1.05x-1.2x).
    const double standaloneMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double incrementalMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    ASSERT_LT(incrementalMs, 1.8 * standaloneMs + 50.0);

    // 4. Dual-clock MPOR alignment: default dates in [0, 3Y] mapped to close-out dates tau + 11d.
    Vector_<Date_> defaultGrid(obsDates.begin(), obsDates.begin() + 97);
    auto cfgDual = cfg;
    cfgDual.clockGrid_ = ExposureClockGrid_::WithMpor(today, defaultGrid, 11);
    cfgDual.simulation_.nPaths_ = 4096;
    const auto dualRes = EvaluateGsrPortfolioXva(model, {tradeA, tradeB}, cfgDual);
    ASSERT_EQ(dualRes.defaultGrid_.size(), 97);
    ASSERT_GT(dualRes.observationDates_.size(), 97);
    ASSERT_NEAR(dualRes.CvaCharge(), 84.9, std::max(4.0, 3.5 * dualRes.totalCvaStdError_));
}

TEST(XvaPhase2CsaTest, TestForeignCurrencyCashCsaFxMporRisk) {
    const Date_ today(2026, 1, 5);
    const Date_ m3 = today.AddDays(91);
    const Date_ m6 = today.AddDays(182);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const auto model = BuildAlignedOneFactorGsr(today, 3, 0.02, 0.03, 0.01);

    // Simple positive-value fixed cashflow trade (always positive MTM so counterparty posts USD collateral).
    XvaTrade_ trade;
    trade.tradeId_ = "EUR_REC";
    trade.nettingSetId_ = "NS_USD_CSA";
    trade.fixedCoupons_.push_back({y2, 1.0e6});

    // Zero threshold, zero MTA, zero MPOR with stochastic FX -> synced collateral converts back at same FX => EE == 0.
    {
        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, m3, m6, y1, y2});
        cfg.simulation_ = {2048, 512, 0, "mrg32", 31415};
        cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        auto csaZeroMpor = CsaTerms_::Symmetric("NS_USD_CSA", 0.0, 0.0, 0);
        csaZeroMpor.collateralCcy_ = "USD";
        csaZeroMpor.fxSpec_ = CollateralFxSpec_{0.90, 0.04, 0.15, {0.25}, 100003};
        cfg.csaAgreements_.push_back(csaZeroMpor);

        const auto resSync = EvaluateGsrPortfolioXva(model, {trade}, cfg);
        for (double ee : resSync.portfolioEe_)
            ASSERT_NEAR(ee, 0.0, 1e-8);
        ASSERT_NEAR(resSync.totalCva_, 0.0, 1e-8);
    }

    // With 14-day MPOR and 15% FX volatility (even at H = 0, MTA = 0), frozen USD collateral incurs FX revaluation mismatch -> strictly positive EE/CVA.
    {
        const Vector_<Date_> defaultGrid{today, m3, m6, y1, y2};
        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::WithMpor(today, defaultGrid, 14);
        cfg.simulation_ = {2048, 512, 0, "mrg32", 31415};
        cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        auto csaFxMpor = CsaTerms_::Symmetric("NS_USD_CSA", 0.0, 0.0, 14);
        csaFxMpor.collateralCcy_ = "USD";
        csaFxMpor.fxSpec_ = CollateralFxSpec_{0.90, 0.04, 0.15, {0.25}, 100003};
        cfg.csaAgreements_.push_back(csaFxMpor);

        const auto resFx = EvaluateGsrPortfolioXva(model, {trade}, cfg);
        ASSERT_GT(resFx.CvaCharge(), 100.0);

        // Zero FX vol + zero rate vol removes FX MPOR drift mismatch for constant MTM.
        auto modelZeroVol = BuildAlignedOneFactorGsr(today, 3, 0.0, 0.03, 0.0);
        cfg.csaAgreements_[0].fxSpec_ = CollateralFxSpec_{0.90, 0.0, 0.0, {}, 100003};
        const auto resZeroVol = EvaluateGsrPortfolioXva(modelZeroVol, {trade}, cfg);
        // Before maturity (m3+14d), frozen collateral equals MTM so EE == 0; on maturity+14d it has already released.
        ASSERT_NEAR(resZeroVol.nettingSets_[0].ee_[cfg.clockGrid_.closeoutDateIndex_[1]], 0.0, 1e-8);
    }
}
