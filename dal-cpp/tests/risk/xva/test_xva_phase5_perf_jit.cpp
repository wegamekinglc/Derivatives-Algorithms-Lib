#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/survival.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/simdaccel.hpp>

namespace {
    using namespace Dal;
    using namespace Dal::Xva;

    struct ThreadPoolCountGuard_ {
        size_t original_ = 1;
        explicit ThreadPoolCountGuard_(size_t target) : original_(ThreadPool_::GetInstance()->NumThreads()) {
            ThreadPool_::GetInstance()->Start(target, true);
        }
        ~ThreadPoolCountGuard_() { ThreadPool_::GetInstance()->Start(original_, true); }
    };

    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    GSRModelData_ BuildGsr1F(const Date_& today, int maxYears, int curveKnots) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        const int totalDays = maxYears * 365;
        for (int k = 0; k <= curveKnots; ++k) {
            const int d = static_cast<int>(std::llround(static_cast<double>(k) * totalDays / static_cast<double>(curveKnots)));
            if (nodes.empty() || today.AddDays(d) > nodes.back()) {
                nodes.push_back(today.AddDays(d));
                logDf.push_back(-0.02 * static_cast<double>(d) / 365.0);
            }
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));
        Vector_<Date_> knots;
        Vector_<> gVals, hVals;
        for (int k = 0; k < maxYears; ++k) {
            knots.push_back(today.AddDays(k * 365));
            const double t = static_cast<double>(k);
            hVals.push_back(std::exp(-0.03 * t) * ExpM1Ratio(-0.03));
            gVals.push_back(0.01 * std::exp(0.03 * t) * std::sqrt(ExpM1Ratio(0.06)));
        }
        Handle_<GSRVolData_> vol(new GSRVolData_("vol", knots, gVals, knots, hVals));
        return GSRModelData_("gsr1f", curve, vol);
    }

    XvaTrade_ BuildAnnualSwap(const String_& id, const String_& ns, const Date_& today, int startOffsetDays, int nYears, double notional, double strike,
                              bool payFix) {
        const double fltSign = payFix ? 1.0 : -1.0;
        XvaTrade_ tr;
        tr.tradeId_ = id;
        tr.nettingSetId_ = ns;
        for (int y = 0; y < nYears; ++y) {
            const Date_ s = today.AddDays(startOffsetDays + y * 365);
            const Date_ e = today.AddDays(startOffsetDays + (y + 1) * 365);
            tr.fixedCoupons_.push_back({e, -fltSign * notional * strike});
            tr.floatCoupons_.push_back({s, s, e, e, fltSign * notional, 1.0, 1.0, 0.0, String_(), std::nullopt});
        }
        return tr;
    }

    double ReferenceLinearQuantile(std::vector<double> vals, double q) {
        std::sort(vals.begin(), vals.end());
        const double pos = q * static_cast<double>(vals.size() - 1);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = static_cast<size_t>(std::ceil(pos));
        return vals[lo] + (pos - static_cast<double>(lo)) * (vals[hi] - vals[lo]);
    }
} // namespace

TEST(XvaPhase5PerfJitTest, TestForwardSimdBatchExpAndNegExpParity) {
    const std::vector<size_t> lengths{0, 1, 2, 3, 4, 7, 8, 9, 17, 127, 2048};
    for (const size_t n : lengths) {
        std::vector<double> src(n + 3, 0.0);
        std::vector<double> dstExp(n + 3, 0.0);
        std::vector<double> dstNeg(n + 3, 0.0);
        for (size_t i = 0; i < n; ++i)
            src[i + 1] = -2.5 + 5.0 * static_cast<double>(i) / static_cast<double>(std::max<size_t>(1, n));
        BatchExp(src.data() + 1, dstExp.data() + 1, n);
        BatchNegExp(src.data() + 1, dstNeg.data() + 1, n);
        for (size_t i = 0; i < n; ++i) {
            EXPECT_NEAR(dstExp[i + 1], std::exp(src[i + 1]), 1e-12 * std::max(1.0, std::exp(src[i + 1])));
            EXPECT_NEAR(dstNeg[i + 1], std::exp(-src[i + 1]), 1e-12 * std::max(1.0, std::exp(-src[i + 1])));
        }
        // In-place check.
        std::vector<double> inPlace(src.begin() + 1, src.begin() + 1 + static_cast<ptrdiff_t>(n));
        BatchExp(inPlace.data(), inPlace.data(), n);
        for (size_t i = 0; i < n; ++i)
            EXPECT_NEAR(inPlace[i], dstExp[i + 1], 1e-15);
    }
}

TEST(XvaPhase5PerfJitTest, TestExactQuantileTrackerBitExactAndParallelMerge) {
    const size_t n = 4097;
    std::vector<double> vals(n);
    for (size_t i = 0; i < n; ++i)
        vals[i] = (i % 13 == 0) ? 0.0 : std::sin(static_cast<double>(i) * 0.37) * 1000.0 + static_cast<double>(i % 97);

    for (const double q : {0.05, 0.25, 0.50, 0.90, 0.95, 0.99}) {
        const double ref = ReferenceLinearQuantile(vals, q);
        ExactQuantileTracker_ single;
        single.Configure(n, q);
        for (const double v : vals)
            single.Add(v);
        EXPECT_NEAR(single.Quantile(), ref, 1e-12);
        if (q >= 0.95)
            EXPECT_LE(single.Capacity(), n / 15 + 4);

        // Parallel chunked merge parity.
        ExactQuantileTracker_ merged;
        merged.Configure(n, q);
        const size_t chunk = 512;
        for (size_t off = 0; off < n; off += chunk) {
            ExactQuantileTracker_ part;
            part.Configure(n, q);
            const size_t end = std::min(n, off + chunk);
            for (size_t i = off; i < end; ++i)
                part.Add(vals[i]);
            merged.MergeFrom(part);
        }
        EXPECT_NEAR(merged.Quantile(), ref, 1e-12);
    }
}

TEST(XvaPhase5PerfJitTest, TestDualBoundaryLinearRevaluatorMatchesSeparatePasses) {
    const Date_ today(2026, 1, 5);
    const double kAtm = std::expm1(0.02);
    const auto mdl = BuildGsr1F(today, 5, 10);
    Vector_<XvaTrade_> swaps;
    for (int i = 0; i < 6; ++i)
        swaps.push_back(BuildAnnualSwap("SW_" + String_(std::to_string(i)), "NS_1", today, 0, 5, 1.0e6, kAtm + (i - 2.5) * 0.001, (i % 2) == 0));

    Vector_<Date_> obsGrid;
    for (int q = 0; q <= 20; ++q)
        obsGrid.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));

    const auto reqDates = CollectRequiredSimulationDates(swaps, obsGrid, today);
    const XvaSimulationSettings_ sim{512, 256, 0, "mrg32", 77};
    const GsrPathEngine_ engine(mdl, reqDates, sim, PaymentBoundary_::Value_::PrePayment);
    const LinearRevaluator_ preRev(engine, swaps, obsGrid, PaymentBoundary_::Value_::PrePayment);
    const LinearRevaluator_ postRev(engine, swaps, obsGrid, PaymentBoundary_::Value_::PostPayment);

    GsrPathChunk_ chunk;
    engine.GenerateChunk(0, 256, &chunk);
    Vector_<> preSep, postSep, preDual, postDual;
    preRev.EvaluateChunk(chunk, &preSep);
    postRev.EvaluateChunk(chunk, &postSep);
    preRev.EvaluateChunkDualBoundary(chunk, &preDual, &postDual);

    ASSERT_EQ(preSep.size(), preDual.size());
    ASSERT_EQ(postSep.size(), postDual.size());
    for (size_t i = 0; i < preSep.size(); ++i) {
        EXPECT_NEAR(preDual[i], preSep[i], 1e-9);
        EXPECT_NEAR(postDual[i], postSep[i], 1e-9);
    }
}

TEST(XvaPhase5PerfJitTest, TestSingleVsMultiThreadParityAcrossAllXvaEngines) {
    const Date_ today(2026, 1, 5);
    const double kAtm = std::expm1(0.02);
    const auto mdl = BuildGsr1F(today, 5, 12);

    Vector_<Date_> obsGrid;
    for (int q = 0; q <= 12; ++q)
        obsGrid.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));

    Vector_<XvaTrade_> swaps;
    for (int i = 0; i < 6; ++i)
        swaps.push_back(BuildAnnualSwap("SW_" + String_(std::to_string(i)), "NS_P", today, 0, 3, 1.0e6, kAtm + (i - 2.5) * 0.0007, (i % 2) == 0));

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsGrid);
    cfg.simulation_ = {2048, 512, 0, "mrg32", 123};
    cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::FullTradeCube;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_P", 5000.0, 1000.0, 11));

    XvaEvaluationConfig_ aadCfg = cfg;
    aadCfg.csaAgreements_.clear();
    aadCfg.cubeRetention_ = CubeRetentionPolicy_::Value_::None;
    aadCfg.simulation_.nPaths_ = 1024;

    MultiCcyGsrFxModel_ mcModel;
    mcModel.name_ = "mc_par";
    mcModel.domesticModel_ = Handle_<ModelData_>(new GSRModelData_("dom", mdl.curve_, mdl.vol_));
    Handle_<GSRCurveData_> usdC(new GSRCurveData_("usdc", today, "USD", {today, today.AddDays(5 * 365)}, {0.0, -0.20}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> usdV(new GSRVolData_("usdv", {today}, {0.011}, {today}, {1.0}));
    mcModel.foreignCurrencies_.push_back({"USD", Handle_<ModelData_>(new GSRModelData_("usd", usdC, usdV)), 0.90, {today}, {0.10}, {}});
    mcModel.jointCorrelation_ = Matrix_<>(3, 3, 0.0);
    mcModel.jointCorrelation_(0, 0) = mcModel.jointCorrelation_(1, 1) = mcModel.jointCorrelation_(2, 2) = 1.0;
    mcModel.jointCorrelation_(0, 1) = mcModel.jointCorrelation_(1, 0) = 0.25;
    MultiCcyXvaTrade_ mcTr;
    mcTr.tradeId_ = "FX_3Y";
    mcTr.nettingSetId_ = "NS_MC";
    mcTr.fxForwards_.push_back({"USD", today.AddDays(3 * 365), 1.0e6, -0.90e6});
    XvaEvaluationConfig_ mcCfg = aadCfg;
    mcCfg.simulation_.nPaths_ = 2048;

    PortfolioXvaResult_ r1, r4;
    IncrementalXvaResult_ inc1, inc4;
    XvaMarketRiskResult_ aad1, aad4;
    PortfolioXvaResult_ mc1, mc4;
    {
        ThreadPoolCountGuard_ g1(1);
        r1 = EvaluateGsrPortfolioXva(mdl, swaps, cfg);
        inc1 = EvaluateIncrementalGsrPortfolioXva(mdl, {swaps[0], swaps[1]}, {swaps[2], swaps[3]}, cfg);
        aad1 = EvaluateGsrPortfolioXvaMarketRisk(mdl, swaps, aadCfg);
        mc1 = EvaluateMultiCcyPortfolioXva(mcModel, {mcTr}, mcCfg);
    }
    {
        ThreadPoolCountGuard_ g4(4);
        r4 = EvaluateGsrPortfolioXva(mdl, swaps, cfg);
        inc4 = EvaluateIncrementalGsrPortfolioXva(mdl, {swaps[0], swaps[1]}, {swaps[2], swaps[3]}, cfg);
        aad4 = EvaluateGsrPortfolioXvaMarketRisk(mdl, swaps, aadCfg);
        mc4 = EvaluateMultiCcyPortfolioXva(mcModel, {mcTr}, mcCfg);
    }

    EXPECT_NEAR(r1.totalCva_, r4.totalCva_, 1e-10);
    EXPECT_NEAR(r1.totalDva_, r4.totalDva_, 1e-10);
    EXPECT_NEAR(r1.totalCvaStdError_, r4.totalCvaStdError_, 1e-10);
    for (size_t o = 0; o < obsGrid.size(); ++o)
        EXPECT_NEAR(r1.portfolioPfe_[o], r4.portfolioPfe_[o], 1e-10);
    ASSERT_EQ(r1.retainedTradeCube_.size(), r4.retainedTradeCube_.size());
    for (size_t i = 0; i < r1.retainedTradeCube_.size(); i += 17)
        EXPECT_NEAR(r1.retainedTradeCube_[i], r4.retainedTradeCube_[i], 1e-10);

    EXPECT_NEAR(inc1.incrementalCva_, inc4.incrementalCva_, 1e-10);
    EXPECT_NEAR(inc1.incrementalCvaStdError_, inc4.incrementalCvaStdError_, 1e-10);

    EXPECT_NEAR(aad1.cva_, aad4.cva_, 1e-10);
    EXPECT_NEAR(aad1.dva_, aad4.dva_, 1e-10);
    ASSERT_EQ(aad1.cvaSensitivities_.size(), aad4.cvaSensitivities_.size());
    for (size_t i = 0; i < aad1.cvaSensitivities_.size(); ++i) {
        EXPECT_NEAR(aad1.cvaSensitivities_[i], aad4.cvaSensitivities_[i], 1e-8);
        EXPECT_NEAR(aad1.dvaSensitivities_[i], aad4.dvaSensitivities_[i], 1e-8);
    }

    EXPECT_NEAR(mc1.totalCva_, mc4.totalCva_, 1e-10);
    EXPECT_NEAR(mc1.totalDva_, mc4.totalDva_, 1e-10);
}

TEST(XvaPhase5PerfJitTest, TestSegmentedCheckpointedJitMatchesSingleSegment) {
    const Date_ today(2026, 1, 5);
    const double kAtm = std::expm1(0.02);
    const auto mdl = BuildGsr1F(today, 6, 12);

    Vector_<Date_> obsGrid;
    for (int q = 0; q <= 20; ++q)
        obsGrid.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));

    Vector_<XvaTrade_> swaps;
    for (int i = 0; i < 6; ++i)
        swaps.push_back(BuildAnnualSwap("SW_" + String_(std::to_string(i)), i < 3 ? "NS_A" : "NS_B", today, 30 * (i % 3), 4, 1.0e6,
                                        kAtm + (i - 2.5) * 0.0008, (i % 2) == 0));

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsGrid);
    cfg.simulation_ = {512, 256, 0, "mrg32", 314};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    XvaMarketRiskSettings_ singleSet;
    singleSet.smoothEpsilon_ = 100.0;
    XvaMarketRiskSettings_ segSet = singleSet;
    segSet.maxObsPerSegment_ = 5;
    segSet.verifyWithFiniteDiff_ = true;
    segSet.maxFdChecks_ = 6;

    const auto rSingle = EvaluateGsrPortfolioXvaMarketRisk(mdl, swaps, cfg, singleSet);
    const auto rSeg = EvaluateGsrPortfolioXvaMarketRisk(mdl, swaps, cfg, segSet);

    if (AAD::Jit::Available() && AAD::CurrentEngine() == "JIT") {
        EXPECT_TRUE(rSingle.aadDiagnostics_.usedCompiledJit_);
        EXPECT_EQ(rSingle.aadDiagnostics_.jitSegments_, 1U);
        EXPECT_TRUE(rSeg.aadDiagnostics_.usedCompiledJit_);
        EXPECT_GT(rSeg.aadDiagnostics_.jitSegments_, 1U);
    }
    EXPECT_NEAR(rSingle.cva_, rSeg.cva_, 1e-9);
    EXPECT_NEAR(rSingle.dva_, rSeg.dva_, 1e-9);
    ASSERT_EQ(rSingle.cvaSensitivities_.size(), rSeg.cvaSensitivities_.size());
    for (size_t i = 0; i < rSingle.cvaSensitivities_.size(); ++i) {
        EXPECT_NEAR(rSingle.cvaSensitivities_[i], rSeg.cvaSensitivities_[i], 1e-7 * std::max(1.0, std::abs(rSingle.cvaSensitivities_[i])));
        EXPECT_NEAR(rSingle.dvaSensitivities_[i], rSeg.dvaSensitivities_[i], 1e-7 * std::max(1.0, std::abs(rSingle.dvaSensitivities_[i])));
    }
    EXPECT_LT(rSeg.maxFdCvaRelError_, 1e-5);
}

TEST(XvaPhase5PerfJitTest, TestLargeBookStaysOnCompiledJitAndMatchesFd) {
    const Date_ today(2026, 1, 5);
    const double kAtm = std::expm1(0.02);
    const auto mdl = BuildGsr1F(today, 6, 12);

    Vector_<Date_> bigObs;
    for (int m = 0; m <= 60; ++m)
        bigObs.push_back(today.AddDays(static_cast<int>(std::llround(m * 365.0 / 12.0))));
    Vector_<XvaTrade_> bigBook;
    bigBook.reserve(200);
    for (int i = 0; i < 200; ++i)
        bigBook.push_back(BuildAnnualSwap("BIG_" + String_(std::to_string(i)), "NS_" + String_(std::to_string(i % 5)), today, (i % 25) * 7, 5,
                                          1.0e6, kAtm + ((i % 11) - 5) * 0.0004, (i % 2) == 0));

    XvaEvaluationConfig_ bigCfg;
    bigCfg.clockGrid_ = ExposureClockGrid_::Uniform(today, bigObs);
    bigCfg.simulation_ = {256, 256, 0, "mrg32", 99};
    bigCfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    bigCfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    XvaMarketRiskSettings_ bigSet;
    bigSet.smoothEpsilon_ = 500.0;
    bigSet.verifyWithFiniteDiff_ = true;
    bigSet.maxFdChecks_ = 3;
    const auto rBig = EvaluateGsrPortfolioXvaMarketRisk(mdl, bigBook, bigCfg, bigSet);
    if (AAD::Jit::Available() && AAD::CurrentEngine() == "JIT") {
        EXPECT_TRUE(rBig.aadDiagnostics_.usedCompiledJit_) << "Fallback reason: " << rBig.aadDiagnostics_.fallbackReason_;
        EXPECT_GE(rBig.aadDiagnostics_.jitSegments_, 1U);
    }
    EXPECT_LT(rBig.maxFdCvaRelError_, 1e-5);
}
