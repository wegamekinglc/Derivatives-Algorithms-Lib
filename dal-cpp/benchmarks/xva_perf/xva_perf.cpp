#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/benchmarks/bench.hpp>
#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/survival.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/model/surface/lvmodel.hpp>
#include <dal/platform/initall.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/collateraladvanced.hpp>
#include <dal/risk/xva/creditadvanced.hpp>
#include <dal/risk/xva/crossasset.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/nonlinearxva.hpp>
#include <dal/risk/xva/quoteriskxva.hpp>
#include <dal/risk/xva/regulatorycapital.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/scriptamcxva.hpp>
#include <dal/risk/xva/serialization.hpp>
#include <dal/risk/xva/simmmva.hpp>
#include <dal/risk/xva/slvbasisxva.hpp>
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

    template <class F_> void Measure(const std::string& label, const F_& evaluate, int loops = 1) {
        Bench::Print(Bench::Run(label, [&]() {
            const auto result = evaluate();
            Bench::DoNotOptimize(&result);
        }, 3, 10, loops));
    }

    void CheckIncremental(const IncrementalXvaResult_& actual, const IncrementalXvaResult_& reference, size_t dates) {
        REQUIRE(std::abs(actual.incrementalCva_ - reference.incrementalCva_) <= 1e-10, "Snapshot CVA mismatch");
        REQUIRE(std::abs(actual.incrementalDva_ - reference.incrementalDva_) <= 1e-10, "Snapshot DVA mismatch");
        REQUIRE(actual.incrementalEe_.size() == dates && reference.incrementalEe_.size() == dates &&
                    actual.incrementalPfe_.size() == dates && reference.incrementalPfe_.size() == dates,
                "Incomplete incremental exposure profile");
        for (size_t i = 0; i < dates; ++i) {
            REQUIRE(std::abs(actual.incrementalEe_[i] - reference.incrementalEe_[i]) <= 1e-9, "Snapshot EE mismatch");
            REQUIRE(std::abs(actual.incrementalPfe_[i] - reference.incrementalPfe_[i]) <= 1e-9, "Snapshot PFE mismatch");
        }
    }

    void CheckCompact(const IncrementalXvaResult_& actual, const IncrementalXvaResult_& reference) {
        REQUIRE(std::abs(actual.incrementalCva_ - reference.incrementalCva_) <= 1e-3 * (1.0 + std::abs(reference.incrementalCva_)),
                "Compact snapshot CVA mismatch");
        REQUIRE(std::abs(actual.incrementalDva_ - reference.incrementalDva_) <= 1e-3 * (1.0 + std::abs(reference.incrementalDva_)),
                "Compact snapshot DVA mismatch");
    }

    void SnapshotBenchmarks(const Date_& today, double kAtm, XvaEvaluationConfig_ cfg) {
        const auto model = BuildBenchGsr(today, 5, 5);
        cfg.simulation_ = {4096, 1024, 0, "mrg32", 83};
        for (int g = 0; g < 3; ++g)
            cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_" + String::FromInt(g), 5000.0, 1000.0, 0));
        Vector_<XvaTrade_> base;
        for (int i = 0; i < 20; ++i)
            base.push_back(BuildSwap("BASE_" + String::FromInt(i), "NS_" + String::FromInt(i % 3), today, 0, 5, 1.0e6,
                                     kAtm + ((i % 5) - 2) * 0.0005, (i % 2) == 0));
        const Vector_<XvaTrade_> candidate{BuildSwap("CAND", "NS_0", today, 0, 5, 2.5e6, kAtm + 0.001, true)};
        const auto build = [&]() { return BuildGsrNettingSetSnapshot(model, base, cfg); };
        const auto snap = build();
        const auto restore = [&](BinaryPrecisionMode_ mode) {
            return DeserializeNettingSetSnapshot(SerializeNettingSetSnapshot(snap, mode), snap.model_, cfg, true);
        };
        const auto lossless = restore(BinaryPrecisionMode_::Float64Lossless);
        const auto compact = restore(BinaryPrecisionMode_::Float32Compact);
        const auto reuse = [&]() { return EvaluateFastIncrementalFromSnapshot(snap, candidate); };
        const auto replay64 = [&]() { return EvaluateFastIncrementalFromSnapshot(lossless, candidate); };
        const auto replay32 = [&]() { return EvaluateFastIncrementalFromSnapshot(compact, candidate); };
        const auto full = [&]() { return EvaluateIncrementalGsrPortfolioXva(model, base, candidate, cfg); };
        const auto reference = full();
        const auto fast = reuse();
        const auto dates = cfg.clockGrid_.observationDates_.size();
        CheckIncremental(fast, reference, dates);
        CheckIncremental(replay64(), fast, dates);
        CheckCompact(replay32(), fast);
        Measure("Snapshot build 20 swaps 3 CSAs 4096 paths", build);
        Measure("Incremental reuse", reuse);
        Measure("Incremental replay Float64", replay64);
        Measure("Incremental replay Float32", replay32);
        Measure("Incremental full", full);
    }

    void CheckConvergence(const RecursiveXvaResult_& result, const RecursiveXvaConfig_& cfg) {
        REQUIRE(result.converged_ && result.finalResidual_ <= cfg.convergenceTolerance_, "Recursive xVA did not converge");
    }

    void CheckSaCvaCapital(const SaCvaResult_& capital) {
        REQUIRE(capital.irCapital_ > 0.0 && capital.creditCapital_ > 0.0 &&
                    std::abs(capital.totalCapital_ - (capital.irCapital_ + capital.creditCapital_)) <= 1e-12 &&
                    std::abs(capital.totalCapital_ - (capital.deltaCapital_ + capital.vegaCapital_)) <= 1e-12,
                "SA-CVA capital mismatch");
    }

    void CapitalBenchmarks(const Date_& today, double kAtm, XvaEvaluationConfig_ cfg) {
        const auto model = BuildBenchGsr(today, 6, 6);
        const Vector_<XvaTrade_> trades{BuildSwap("SW4Y", "NS1", today, 0, 4, 1e7, kAtm - 0.005, true)};
        Vector_<Date_> dates;
        for (int i = 0; i <= 16; ++i)
            dates.push_back(today.AddDays(i * 365 / 4));
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, dates);
        cfg.simulation_ = {512, 512, 0, "mrg32", 20270108};
        const auto base = EvaluateGsrPortfolioXva(model, trades, cfg);
        const auto market = EvaluateGsrPortfolioXvaMarketRisk(model, trades, cfg);
        const auto credit = ComputeCreditCurveRisk(base, cfg);
        Vector_<SaCvaSensitivity_> sensitivities;
        for (double delta : market.cvaSensitivities_)
            sensitivities.push_back({"IR", "EUR", delta});
        for (double delta : credit.cvaCounterpartyHazardDelta_)
            sensitivities.push_back({"CounterpartyCredit", "CP1", delta});
        const auto inputs = BuildSaCcrInputsFromXvaTrades(trades, today, "EUR");
        RecursiveXvaConfig_ rec;
        rec.borrowingSpread_ = SpreadCurve_::Flat(today, 0.015);
        rec.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
        const auto saCcr = [&]() { return ComputeSaCcrEad(inputs); };
        const auto saCva = [&]() { return ComputeSaCvaCapital(sensitivities); };
        const auto recursive = [&]() { return EvaluateRegulatoryKvaAndRecursiveXva(base, cfg, rec, inputs); };
        const auto exposure = saCcr();
        REQUIRE(exposure.ead_ > 0.0 && std::abs(exposure.ead_ - 1.4 * (exposure.replacementCost_ + exposure.pfe_)) <= 1e-10, "SA-CCR EAD mismatch");
        CheckSaCvaCapital(saCva());
        const auto coupled = recursive();
        CheckConvergence(coupled, rec);
        REQUIRE(coupled.t0RegulatoryCapital_ > 0.0 && coupled.kva_ < 0.0 && coupled.fundingCapitalRelief_ > 0.0, "Invalid recursive capital");
        std::cout << "SA-CVA market_jit=" << market.aadDiagnostics_.usedCompiledJit_
                  << " credit_jit=" << credit.aadDiagnostics_.usedCompiledJit_ << " recursive_residual=" << coupled.finalResidual_ << '\n';
        Measure("SA-CCR EAD", saCcr, 100);
        Measure("SA-CVA capital from prepared sensitivities", saCva, 100);
        Measure("Recursive IMM + BA-CVA", recursive, 10);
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

        // Phase 8D: Binary Serialization & Deserialization of the 200-swap x 5-CSA x 101-obs x 16,384p snapshot
        const Handle_<ModelData_> bigMdlH(new GSRModelData_("gsr1f_big", mdlBig.curve_, mdlBig.vol_));
        BinarySerializationStats_ st64, st32;
        double msSer64 = 0.0, msDeser64 = 0.0, msSer32 = 0.0, msDeser32 = 0.0;
        {
            std::vector<std::uint8_t> bytes64;
            msSer64 = TimeMs([&]() { bytes64 = SerializeNettingSetSnapshot(snap, BinaryPrecisionMode_::Float64Lossless, &st64); });
            NettingSetSnapshot_ load64;
            msDeser64 = TimeMs([&]() { load64 = DeserializeNettingSetSnapshot(bytes64, bigMdlH, cfg, true); });
            CheckIncremental(EvaluateFastIncrementalFromSnapshot(load64, {candSwap}), fastInc, obs100.size());
        }
        IncrementalXvaResult_ inc32;
        {
            std::vector<std::uint8_t> bytes32;
            msSer32 = TimeMs([&]() { bytes32 = SerializeNettingSetSnapshot(snap, BinaryPrecisionMode_::Float32Compact, &st32); });
            NettingSetSnapshot_ load32;
            msDeser32 = TimeMs([&]() { load32 = DeserializeNettingSetSnapshot(bytes32, bigMdlH, cfg, true); });
            inc32 = EvaluateFastIncrementalFromSnapshot(load32, {candSwap});
            CheckCompact(inc32, fastInc);
        }
        std::cout << "XVA_BENCH_PHASE8_SERIALIZATION ser64_ms=" << msSer64 << " deser64_ms=" << msDeser64
                  << " mb64=" << (static_cast<double>(st64.serializedBytes_) / (1024.0 * 1024.0))
                  << " ser32_ms=" << msSer32 << " deser32_ms=" << msDeser32
                  << " mb32=" << (static_cast<double>(st32.serializedBytes_) / (1024.0 * 1024.0))
                  << " inc32_cva=" << inc32.incrementalCva_ << "\n";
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

    Handle_<MultiFactorGSRModelData_> BuildBenchGsr2F(const Date_& today, int maxYears) {
        Vector_<Date_> nodes, knots;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(today.AddDays(y * 365));
            logDf.push_back(-0.02 * static_cast<double>(y));
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("c2f", today, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));
        Matrix_<> g(2, maxYears), h(2, maxYears);
        const double mr[2] = {0.03, 0.25}, sig[2] = {0.010, 0.008};
        for (int y = 0; y < maxYears; ++y) {
            knots.push_back(today.AddDays(y * 365));
            const double t = static_cast<double>(y);
            for (int f = 0; f < 2; ++f) {
                h(f, y) = std::exp(-mr[f] * t) * ExpM1Ratio(-mr[f]);
                g(f, y) = sig[f] * std::exp(mr[f] * t) * std::sqrt(ExpM1Ratio(2.0 * mr[f]));
            }
        }
        Matrix_<> corr(2, 2, -0.35);
        corr(0, 0) = corr(1, 1) = 1.0;
        Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("v2f", {"f0", "f1"}, knots, g, knots, h, corr));
        return Handle_<MultiFactorGSRModelData_>(new MultiFactorGSRModelData_("gsr2f_b", curve, vol));
    }

    CrossAssetHybridModel_ BuildBenchCrossAssetModel(const Date_& today, const MultiCcyGsrFxModel_& mcModel) {
        CrossAssetHybridModel_ m;
        m.name_ = "bench_cross";
        m.ratesFx_ = mcModel;
        const Vector_<> spots{60.0, 80.0, 100.0, 120.0, 140.0}, times{0.5, 2.0, 5.0};
        Matrix_<> lv(5, 3, 0.20);
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 3; ++j)
                lv(i, j) = 0.20 + 0.04 * (100.0 - spots[static_cast<size_t>(i)]) / 40.0;
        Handle_<LocalVolSurfaceData_> lvSurf(new LocalVolSurfaceData_("lv_b", spots, times, lv));
        m.equities_.push_back({"EQ_LV", "EUR", 100.0, 0.01, EquityVolModel_::DupireLocalVol, {today}, {0.20}, lvSurf, 1.0, 0.01, 3.0});
        m.equities_.push_back({"EQ_CEV", "USD", 100.0, 0.015, EquityVolModel_::Cev, {today}, {0.22}, {}, 0.75, 0.05, 1.5});
        Handle_<GSRCurveData_> rc(new GSRCurveData_("rc", today, "EUR", {today, today.AddDays(5 * 365)}, {0.0, -0.025}, Vector_<String_>(), Matrix_<>()));
        Handle_<GSRVolData_> rv(new GSRVolData_("rv", {today}, {0.006}, {today}, {1.0}));
        m.inflations_.push_back({"EUR_HICP", "EUR", 100.0, Handle_<ModelData_>(new GSRModelData_("real", rc, rv)), {today}, {0.04}});
        Matrix_<> corr(7, 7, 0.0);
        for (int i = 0; i < 7; ++i)
            corr(i, i) = 1.0;
        corr(0, 1) = corr(1, 0) = 0.30;
        corr(2, 4) = corr(4, 2) = -0.25;
        corr(0, 5) = corr(5, 0) = 0.40;
        m.jointCorrelation_ = corr;
        m.maxStepDays_ = 91;
        return m;
    }

    CrossAssetXvaTrade_ BuildBenchCrossTrade(const Date_& today, const Vector_<XvaTrade_>& swaps) {
        CrossAssetXvaTrade_ tr;
        tr.tradeId_ = "CROSS_BOOK";
        tr.nettingSetId_ = "NS_CROSS";
        tr.currencyLegs_.push_back({"EUR", swaps[0]});
        tr.fxForwards_.push_back({"USD", today.AddDays(5 * 365), 1.0e6, -0.90e6});
        tr.capFloorCoupons_.push_back({"EUR", today.AddDays(365), today.AddDays(365), today.AddDays(730), today.AddDays(730), 2.0e6, 0.02, 1.0, 1.0,
                                       true, true, String_(), std::nullopt});
        tr.europeanSwaptions_.push_back({"EUR", today.AddDays(365), {today.AddDays(730), today.AddDays(1095)}, {1.0, 1.0},
                                         {today.AddDays(365), today.AddDays(730)}, {today.AddDays(365), today.AddDays(730)},
                                         {today.AddDays(730), today.AddDays(1095)}, {today.AddDays(730), today.AddDays(1095)}, {1.0, 1.0}, 2.0e6,
                                         0.02, true, true, true, String_()});
        tr.cmsCoupons_.push_back(
            {"EUR", today.AddDays(365), today.AddDays(730), {today.AddDays(730), today.AddDays(1095)}, {1.0, 1.0}, 1.0e6, 1.0, 0.0, 1.0, std::nullopt});
        tr.fxOptions_.push_back({"USD", today.AddDays(365), today.AddDays(365), 1.0e6, 0.90, true, true});
        tr.equityForwards_.push_back({"EQ_LV", today.AddDays(730), 5000.0, 100.0});
        tr.equityOptions_.push_back({"EQ_CEV", today.AddDays(365), today.AddDays(365), 5000.0, 100.0, true, true});
        tr.inflationSwaps_.push_back({"EUR_HICP", false, 1.0e6, 0.015, 100.0, 5.0, today.AddDays(5 * 365), {}, {}, {}, {}, true});
        tr.inflationSwaps_.push_back({"EUR_HICP", true, 1.0e6, 0.015, 100.0, 1.0, today.AddDays(730), {today, today.AddDays(365)},
                                      {today.AddDays(365), today.AddDays(730)}, {today.AddDays(365), today.AddDays(730)}, {1.0, 1.0}, true});
        tr.cdsTrades_.push_back({"EUR", SurvivalCurve_::Flat(today, 0.025), 0.4, 1.0e6, 0.01, {today, today.AddDays(365)},
                                 {today.AddDays(365), today.AddDays(730)}, {1.0, 1.0}, true, true});
        return tr;
    }

    void RunPhase7Benchmarks(const Date_& today,
                             const GSRModelData_& mdl4,
                             const MultiCcyGsrFxModel_& mcModel,
                             const Vector_<XvaTrade_>& swaps,
                             const XvaEvaluationConfig_& cfg) {
        // 1. 2F GSR-SLV (per-factor leverage + AndersenQE) 10 swaps x 21 obs x 4,096p
        const auto gsr2f = BuildBenchGsr2F(today, 5);
        Vector_<Matrix_<>> pf(2, Matrix_<>(3, 1, 1.0));
        pf[0](0, 0) = pf[0](2, 0) = 1.35;
        pf[1](0, 0) = pf[1](2, 0) = 1.20;
        const GSRSLVEnhancedModelData_ slv{"slv_b", gsr2f, {true, true, {-0.02, 0.0, 0.02}, {0.0}, pf}, 0.8, 0.55, {-0.3, -0.15}, 0.25,
                                           GSRSLVVarianceScheme_::Value_::AndersenQE};
        auto cfg4k = cfg;
        cfg4k.simulation_.nPaths_ = 4096;
        PortfolioXvaResult_ slvRes;
        const double msSlv = TimeMs([&]() { slvRes = EvaluateGsrSlvPortfolioXva(slv, swaps, cfg4k); });

        // 2. Stochastic Basis GSR (2F OIS + 6M) 10 swaps x 21 obs x 16,384p
        Matrix_<> proj(1, 2, 0.0);
        proj(0, 1) = -0.115;
        Handle_<GSRCurveData_> bc(new GSRCurveData_("bc", today, "EUR", {today, today.AddDays(5 * 365)}, {0.0, -0.10}, {"6M"}, proj));
        Matrix_<> bg(2, 1, 0.01), bh(2, 1, 1.0), bcorr(2, 2, 0.35);
        bg(1, 0) = 0.008;
        bh(1, 0) = 0.0;
        bcorr(0, 0) = bcorr(1, 1) = 1.0;
        Handle_<MultiFactorGSRModelData_> bgm(
            new MultiFactorGSRModelData_("bgm", bc, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("bv", {"ois", "b6"}, {today}, bg, {today}, bh, bcorr))));
        const GSRBasisModelData_ basisMdl("basis_b", bgm, {"6M"}, {"b6"});
        auto basisSwaps = swaps;
        for (auto& tr : basisSwaps)
            for (auto& fl : tr.floatCoupons_)
                fl.projectionTenor_ = "6M";
        PortfolioXvaResult_ basisRes;
        const double msBasis = TimeMs([&]() { basisRes = EvaluateGsrBasisPortfolioXva(basisMdl, basisSwaps, cfg); });

        // 3. Cross-Asset Hybrid (EUR+USD+FX+Dupire+CEV+JY Inflation + 11 product types) 16,384p
        const auto crossMdl = BuildBenchCrossAssetModel(today, mcModel);
        const auto crossTr = BuildBenchCrossTrade(today, swaps);
        PortfolioXvaResult_ crossRes;
        const double msCross = TimeMs([&]() { crossRes = EvaluateCrossAssetPortfolioXva(crossMdl, {crossTr}, cfg); });

        // 4. Generic Script-AMC Exotic (equity autocallable, 4,096 train + 4,096 price)
        const Handle_<ModelData_> bs(new BSModelData_("bs_b", 100.0, 0.22, 0.03, 0.01));
        const Handle_<Script::ScriptProductData_> prod(new Script::ScriptProductData_(
            "ac_b", {Cell_(today), Cell_(today.AddDays(365)), Cell_(today.AddDays(730))},
            {"alive = 1.0", "IF spot() >= 105.0 THEN\n n PAYS 106.0\n alive = 0.0\nEND", "IF alive > 0.5 THEN\n n PAYS max(spot() - 95.0, 0.0)\nEND"}));
        ScriptExoticSpec_ scSp{"AC_1", "NS_AC", prod, {}, {}, {}, {"alive"}, true, 2, 4096, 13579, "rqmc"};
        auto scCfg = cfg4k;
        Vector_<Date_> obs9;
        for (int q = 0; q <= 8; ++q)
            obs9.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));
        scCfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obs9);
        ScriptExoticExposureResult_ scRes;
        const double msScript = TimeMs([&]() { scRes = EvaluateScriptExoticExposure(bs, scSp, scCfg); });

        // 5. CIR++ WWR Exposure + Compiled SIMD JIT AAD Credit Risk (10 swaps x 21 obs x 4,096p)
        CirPlusPlusCreditSpec_ cirSp;
        cirSp.targetSurvival_ = SurvivalCurve_::Flat(today, 0.03);
        cirSp.y0_ = 0.015;
        cirSp.kappa_ = 0.5;
        cirSp.theta_ = 0.015;
        cirSp.xi_ = 0.10;
        cirSp.marketCorrelations_ = {0.60};
        PortfolioXvaResult_ cirRes;
        const double msCirWwr = TimeMs([&]() { cirRes = EvaluateGsrPortfolioCirWwrXva(mdl4, swaps, cfg4k, cirSp, std::nullopt); });
        auto cubeCfg = cfg4k;
        cubeCfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
        const auto baseCube = EvaluateGsrPortfolioXva(mdl4, swaps, cubeCfg);
        const GsrPathEngine_ eng4(mdl4, CollectRequiredSimulationDates(swaps, cubeCfg.clockGrid_.observationDates_, today), cubeCfg.simulation_,
                                  cubeCfg.paymentBoundary_);
        CirPlusPlusRiskResult_ cirRisk;
        const double msCirJit = TimeMs([&]() { cirRisk = EvaluateCirPlusPlusWwrCreditRisk(eng4, baseCube, cubeCfg, cirSp, std::nullopt); });

        std::cout << "XVA_BENCH_PHASE7_SLV_BASIS slv2f_4096p_ms=" << msSlv << " basis_16384p_ms=" << msBasis << " slv_cva=" << slvRes.totalCva_
                  << " basis_cva=" << basisRes.totalCva_ << "\n";
        std::cout << "XVA_BENCH_PHASE7_CROSS_SCRIPT cross_16384p_ms=" << msCross << " script_amc_4096p_ms=" << msScript
                  << " cross_cva=" << crossRes.totalCva_ << " script_pv=" << scRes.diagnostics_.t0Pv_ << " script_cva=" << scRes.xva_.totalCva_ << "\n";
        std::cout << "XVA_BENCH_PHASE7_CIR_WWR cir_wwr_4096p_ms=" << msCirWwr << " cir_jit_aad_4096p_ms=" << msCirJit
                  << " jit=" << (cirRisk.aadDiagnostics_.usedCompiledJit_ ? 1 : 0) << " n_params=" << cirRisk.parameterLabels_.size()
                  << " cir_cva=" << cirRes.totalCva_ << " risk_cva=" << cirRisk.cva_ << "\n";
    }

    void RunPhase8Benchmarks(const Date_& today,
                             const GSRModelData_& mdl15,
                             const Vector_<XvaTrade_>& swaps,
                             const XvaEvaluationConfig_& cfg,
                             const PortfolioXvaResult_& baseRes) {
        // 8A: Dynamic ISDA SIMM v2.6 MVA (AnalyticForwardDelta on 10 swaps x 21 obs x 16,384p + Compiled SIMD JIT AAD)
        DynamicSimmMvaConfig_ simmCfg;
        simmCfg.mode_ = DynamicSimmMode_::AnalyticForwardDelta;
        simmCfg.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
        simmCfg.retainPathwiseIm_ = true;
        DynamicSimmMvaResult_ mvaRes;
        const double msSimmMva = TimeMs([&]() { mvaRes = EvaluateDynamicSimmMva(mdl15, swaps, cfg, simmCfg); });
        DynamicSimmMvaRiskResult_ mvaRisk;
        const double msSimmJit = TimeMs([&]() { mvaRisk = ComputeDynamicSimmMvaRisk(mvaRes, cfg, simmCfg); });

        // 8B: SA-CCR and coupled IMM + BA-CVA.
        Vector_<XvaTrade_> dirSwaps(swaps.begin(), swaps.begin() + 7);
        const auto saInputs = BuildSaCcrInputsFromXvaTrades(dirSwaps, today, "EUR");
        RecursiveXvaConfig_ recCfg;
        recCfg.capitalMode_ = RegulatoryCapitalMode_::CombinedImmPlusBaCva;
        recCfg.postedImProfile_ = mvaRes.expectedPostedImProfile_;
        recCfg.capitalFundingOffsetFraction_ = 1.0;
        RecursiveXvaResult_ recRes;
        SaCcrResult_ saRes;
        const double msRegRec = TimeMs([&]() {
            saRes = ComputeSaCcrEad(saInputs);
            recRes = EvaluateRegulatoryKvaAndRecursiveXva(baseRes, cfg, recCfg, saInputs);
        });
        CheckConvergence(recRes, recCfg);

        // 8C: Advanced Collateral (CTD Basket + Non-Cash/FX Haircuts + Segregated IM + Dispute Lag) on 16,384p
        auto cubeCfg = cfg;
        cubeCfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
        const auto cubeRes = EvaluateGsrPortfolioXva(mdl15, swaps, cubeCfg);
        AdvancedCsaSpec_ advCsa;
        advCsa.baseVmCsa_ = CsaTerms_::Symmetric("NS_10", 5000.0, 1000.0, 14);
        advCsa.eligibleAssets_.push_back({"EUR_CASH", "EUR", CollateralAssetType_::Cash, 0.0, 0.0, SpreadCurve_::Flat(today, 0.002)});
        advCsa.eligibleAssets_.push_back(
            {"USD_BOND", "USD", CollateralAssetType_::SovereignBond, 0.02, 0.08, SpreadCurve_::Flat(today, 0.004)});
        advCsa.postedImProfileOrCube_ = mvaRes.pathwisePostedIm_;
        advCsa.receivedImProfileOrCube_ = mvaRes.pathwisePostedIm_;
        advCsa.disputePolicy_.enabled_ = true;
        advCsa.disputePolicy_.disputeThresholdAmount_ = 5000.0;
        advCsa.disputePolicy_.disputeLagDays_ = 14;
        advCsa.disputePolicy_.undisputedDeliveryFraction_ = 0.5;
        AdvancedCollateralXvaResult_ advRes;
        const double msAdvColl = TimeMs([&]() { advRes = EvaluateAdvancedCollateralXva(cubeRes, cubeCfg, advCsa); });

        std::cout << "XVA_BENCH_PHASE8_SIMM_MVA simm_mva_16384p_ms=" << msSimmMva << " simm_jit_aad_ms=" << msSimmJit
                  << " jit=" << (mvaRisk.aadDiagnostics_.usedCompiledJit_ ? 1 : 0) << " t0_im=" << mvaRes.t0Im_ << " mva=" << mvaRes.mva_ << "\n";
        std::cout << "XVA_BENCH_PHASE8_CAPITAL_COLLAT reg_recursive_ms=" << msRegRec << " iters=" << recRes.iterations_
                  << " adv_collat_16384p_ms=" << msAdvColl << " sa_ccr_ead=" << saRes.ead_ << " kva=" << recRes.kva_
                  << " relief=" << recRes.fundingCapitalRelief_ << " adv_cva=" << advRes.cva_
                  << " im_benefit=" << advRes.cvaImBenefit_ << " hc_cost=" << advRes.cvaHaircutCost_ << "\n";
    }
} // namespace

int main(int argc, char* argv[]) {
    if (argc > 2 || (argc == 2 && std::string(argv[1]) != "--focused")) {
        std::cerr << "Usage: xva_perf [--focused]\n";
        return 1;
    }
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

    if (argc == 2) {
        Bench::PrintHeader();
        SnapshotBenchmarks(today, kAtm, cfg);
        CapitalBenchmarks(today, kAtm, cfg);
        return 0;
    }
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
    RunPhase7Benchmarks(today, mdl4, mcModel, swaps, cfg);
    RunPhase8Benchmarks(today, mdl15, swaps, cfg, baseRes);
    RunLargeBookBenchmark(today, kAtm);
    return 0;
}
