#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/survival.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/initall.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/quoteriskxva.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/snapshot.hpp>

using namespace Dal;
using namespace Dal::Xva;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    GSRModelData_ BuildBenchGsr(const Date_& today, int maxYears, int curveKnots) {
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

    XvaTrade_ BuildSwap(const String_& id, const String_& ns, const Date_& today, int startOffsetDays, int nYears, double notional, double strike,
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

    template <class Fn_> double TimeMs(Fn_&& fn) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    void RunLargeBookBenchmark(const Date_& today, double kAtm) {
        const auto mdlBig = BuildBenchGsr(today, 6, 20);
        Vector_<Date_> obs100;
        for (int k = 0; k <= 100; ++k)
            obs100.push_back(today.AddDays(static_cast<int>(std::llround(k * 5.0 * 365.0 / 100.0))));
        Vector_<XvaTrade_> swaps200;
        swaps200.reserve(200);
        for (int i = 0; i < 200; ++i)
            swaps200.push_back(BuildSwap("S200_" + String_(std::to_string(i)), "NS_" + String_(std::to_string(i % 5)), today, (i % 10) * 14, 5,
                                         1.0e6, kAtm + ((i % 11) - 5) * 0.0004, (i % 2) == 0));

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obs100);
        cfg.simulation_ = {16384, 2048, 0, "mrg32", 42};
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
        cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
        for (int g = 0; g < 5; ++g)
            cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_" + String_(std::to_string(g)), 5000.0, 1000.0, 11));

        PortfolioXvaResult_ bigRes;
        const double msBigCsa = TimeMs([&]() { bigRes = EvaluateGsrPortfolioXva(mdlBig, swaps200, cfg); });

        auto bigAadCfg = cfg;
        bigAadCfg.csaAgreements_.clear();
        bigAadCfg.simulation_.nPaths_ = 4096;
        XvaMarketRiskResult_ bigAad;
        const double msBigAad = TimeMs([&]() { bigAad = EvaluateGsrPortfolioXvaMarketRisk(mdlBig, swaps200, bigAadCfg); });

        // Phase 6: 200-swap x 5-CSA x 101-obs segmented CSA Layer-2 JIT AAD!
        auto bigCsaAadCfg = cfg;
        bigCsaAadCfg.simulation_.nPaths_ = 4096;
        XvaMarketRiskSettings_ csaRs;
        csaRs.csaSmoothEpsilon_ = 50.0;
        XvaMarketRiskResult_ bigCsaAad;
        const double msBigCsaAad = TimeMs([&]() { bigCsaAad = EvaluateGsrPortfolioXvaMarketRisk(mdlBig, swaps200, bigCsaAadCfg, csaRs); });

        // Phase 6: Sub-20ms Pre-Trade Incremental xVA via NettingSetSnapshot on 200-swap x 5-CSA x 101-obs x 16,384p!
        const auto candSwap = BuildSwap("CAND_NEW", "NS_0", today, 0, 5, 2.0e6, kAtm + 0.001, true);
        NettingSetSnapshot_ snap;
        const double msSnapBuild = TimeMs([&]() { snap = BuildGsrNettingSetSnapshot(mdlBig, swaps200, cfg); });
        IncrementalXvaResult_ fastInc;
        const double msFastInc = TimeMs([&]() { fastInc = EvaluateFastIncrementalFromSnapshot(snap, {candSwap}); });

        std::cout << "XVA_BENCH_LARGE_200SWAPS_100OBS csa_16384p_ms=" << msBigCsa << " aad_4096p_ms=" << msBigAad
                  << " jit=" << (bigAad.aadDiagnostics_.usedCompiledJit_ ? 1 : 0) << " segs=" << bigAad.aadDiagnostics_.jitSegments_
                  << " code_kb=" << (static_cast<double>(bigAad.aadDiagnostics_.jitCodeBytes_) / 1024.0) << " csa_cva=" << bigRes.totalCva_
                  << " aad_cva=" << bigAad.cva_ << "\n";
        std::cout << "XVA_BENCH_PHASE6_LARGE_200SWAPS_CSA_AAD_SNAP csa_aad_4096p_ms=" << msBigCsaAad
                  << " jit=" << (bigCsaAad.aadDiagnostics_.usedCompiledJit_ ? 1 : 0) << " segs=" << bigCsaAad.aadDiagnostics_.jitSegments_
                  << " snap_build_16384p_ms=" << msSnapBuild << " fast_inc_16384p_ms=" << msFastInc
                  << " snap_mb=" << (static_cast<double>(snap.MemoryBytes()) / (1024.0 * 1024.0)) << " inc_cva=" << fastInc.incrementalCva_ << "\n";
    }

    void RunPhase6RiskBenchmarks(const Date_& today,
                                 const GSRModelData_& mdl15,
                                 const MultiCcyGsrFxModel_& mcModel,
                                 const Vector_<XvaTrade_>& swaps,
                                 const MultiCcyXvaTrade_& mcTrade,
                                 const XvaEvaluationConfig_& baseCfg,
                                 const XvaEvaluationConfig_& csaCfg) {
        auto aadCsaCfg = csaCfg;
        aadCsaCfg.simulation_.nPaths_ = 4096;
        FundingCapitalConfig_ fc;
        fc.fva_.enabled_ = true;
        fc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01);
        fc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
        XvaMarketRiskSettings_ csaRs;
        csaRs.csaSmoothEpsilon_ = 50.0;
        csaRs.fundingCapital_ = fc;

        XvaMarketRiskResult_ csaAadRes;
        const double msCsaAad = TimeMs([&]() { csaAadRes = EvaluateGsrPortfolioXvaMarketRisk(mdl15, swaps, aadCsaCfg, csaRs); });

        auto mcAadCfg = baseCfg;
        mcAadCfg.simulation_.nPaths_ = 4096;
        XvaMarketRiskResult_ mcAadRes;
        const double msMcAad = TimeMs([&]() { mcAadRes = EvaluateMultiCcyPortfolioXvaMarketRisk(mcModel, {mcTrade}, mcAadCfg); });

        XvaSecondOrderRiskSettings_ so;
        so.smoothEpsilon_ = 200.0;
        XvaSecondOrderRiskResult_ cgRes;
        const double msCrossGamma = TimeMs([&]() { cgRes = EvaluateGsrPortfolioXvaSecondOrderRisk(mdl15, swaps, mcAadCfg, so); });

        PortfolioTradeAllocationResult_ asRes;
        const double msAumann = TimeMs([&]() { asRes = ComputeXvaTradeAllocation(mdl15, swaps, aadCsaCfg); });

        std::cout << "XVA_BENCH_PHASE6_RISK_4096P csa_fva_aad_ms=" << msCsaAad << " csa_jit=" << (csaAadRes.aadDiagnostics_.usedCompiledJit_ ? 1 : 0)
                  << " multiccy_aad_ms=" << msMcAad << " mc_jit=" << (mcAadRes.aadDiagnostics_.usedCompiledJit_ ? 1 : 0)
                  << " cross_gamma_ms=" << msCrossGamma << " cg_jit=" << (cgRes.aadDiagnostics_.usedCompiledJit_ ? 1 : 0)
                  << " aumann_shapley_ms=" << msAumann << " csa_fva=" << csaAadRes.fva_ << " as_cva=" << asRes.totalCva_ << "\n";
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const Date_ today(2026, 1, 5);
    const double kAtm = std::expm1(0.02);

    Vector_<Date_> obsGrid;
    for (int q = 0; q <= 20; ++q)
        obsGrid.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));

    Vector_<XvaTrade_> swaps;
    for (int i = 0; i < 10; ++i)
        swaps.push_back(BuildSwap("SW_" + String_(std::to_string(i)), "NS_10", today, 0, 5, 1.0e6, kAtm + (i - 4.5) * 0.0005, (i % 2) == 0));

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsGrid);
    cfg.simulation_ = {16384, 2048, 0, "mrg32", 42};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    const auto mdl15 = BuildBenchGsr(today, 5, 15);
    // Warm up thread pool and shared forward JIT math kernels outside timed regions.
    {
        auto warmCfg = cfg;
        warmCfg.simulation_.nPaths_ = 512;
        (void)EvaluateGsrPortfolioXva(mdl15, swaps, warmCfg);
    }

    PortfolioXvaResult_ baseRes;
    const double msPassive = TimeMs([&]() { baseRes = EvaluateGsrPortfolioXva(mdl15, swaps, cfg); });

    auto csaCfg = cfg;
    csaCfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_10", 5000.0, 1000.0, 0));
    PortfolioXvaResult_ csaRes;
    const double msCsa = TimeMs([&]() { csaRes = EvaluateGsrPortfolioXva(mdl15, swaps, csaCfg); });

    CreditRiskResult_ credRes;
    const double msCreditAad = TimeMs([&]() { credRes = ComputeCreditCurveRisk(baseRes, cfg); });

    auto aadCfg = cfg;
    aadCfg.simulation_.nPaths_ = 4096;
    const auto mdl4 = BuildBenchGsr(today, 5, 4);
    const auto mdl40 = BuildBenchGsr(today, 5, 40);
    XvaMarketRiskResult_ r4, r15, r40;
    const double msAad4 = TimeMs([&]() { r4 = EvaluateGsrPortfolioXvaMarketRisk(mdl4, swaps, aadCfg); });
    const double msAad15 = TimeMs([&]() { r15 = EvaluateGsrPortfolioXvaMarketRisk(mdl15, swaps, aadCfg); });
    const double msAad40 = TimeMs([&]() { r40 = EvaluateGsrPortfolioXvaMarketRisk(mdl40, swaps, aadCfg); });

    // Multi-currency 2-ccy 16,384 paths throughput.
    MultiCcyGsrFxModel_ mcModel;
    mcModel.name_ = "bench_mc";
    mcModel.domesticModel_ = Handle_<ModelData_>(new GSRModelData_("dom", mdl4.curve_, mdl4.vol_));
    Handle_<GSRCurveData_> usdC(new GSRCurveData_("usdc", today, "USD", {today, today.AddDays(5 * 365)}, {0.0, -0.20}, Vector_<String_>(), Matrix_<>()));
    Handle_<GSRVolData_> usdV(new GSRVolData_("usdv", {today}, {0.011}, {today}, {1.0}));
    mcModel.foreignCurrencies_.push_back({"USD", Handle_<ModelData_>(new GSRModelData_("usd", usdC, usdV)), 0.90, {today}, {0.10}, {}});
    mcModel.jointCorrelation_ = Matrix_<>(3, 3, 0.0);
    mcModel.jointCorrelation_(0, 0) = mcModel.jointCorrelation_(1, 1) = mcModel.jointCorrelation_(2, 2) = 1.0;
    mcModel.jointCorrelation_(0, 1) = mcModel.jointCorrelation_(1, 0) = 0.30;

    MultiCcyXvaTrade_ mcTrade;
    mcTrade.tradeId_ = "FX_5Y";
    mcTrade.nettingSetId_ = "NS_MC";
    mcTrade.fxForwards_.push_back({"USD", today.AddDays(5 * 365), 1.0e6, -0.90e6});
    PortfolioXvaResult_ mcRes;
    const double msMultiCcy = TimeMs([&]() { mcRes = EvaluateMultiCcyPortfolioXva(mcModel, {mcTrade}, cfg); });

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "XVA_BENCH_10SWAPS_16384P_21OBS passive_ms=" << msPassive << " csa_ms=" << msCsa << " layer1_credit_aad_ms=" << msCreditAad
              << " cva=" << baseRes.totalCva_ << " csa_cva=" << csaRes.totalCva_ << " cred_dh=" << credRes.cvaCounterpartyHazardDelta_[0] << "\n";
    std::cout << "XVA_BENCH_LAYER2_AAD_4096P knots4_ms=" << msAad4 << " knots15_ms=" << msAad15 << " knots40_ms=" << msAad40
              << " ratio_40_over_4=" << (msAad40 / std::max(0.01, msAad4)) << " jit=" << (r40.aadDiagnostics_.usedCompiledJit_ ? 1 : 0)
              << " segs=" << r40.aadDiagnostics_.jitSegments_ << " cva=" << r40.cva_ << "\n";
    std::cout << "XVA_BENCH_MULTICCY_2CCY_16384P_21OBS ms=" << msMultiCcy << " cva=" << mcRes.totalCva_ << "\n";
    RunPhase6RiskBenchmarks(today, mdl15, mcModel, swaps, mcTrade, cfg, csaCfg);
    RunLargeBookBenchmark(today, kAtm);
    return 0;
}
