#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <future>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/model/hybrid.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/portfoliobatch.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "jitcases.hpp"

using Dal::BSModelData_;
using Dal::Cell_;
using Dal::Date_;
using Dal::Handle_;
using Dal::ModelData_;
using Dal::String_;
using Dal::AAD::Number_;
namespace Script = Dal::Script;
namespace Cases = Dal::JitCases;

namespace {
    const Date_ TODAY(2024, 1, 2);

    Script::SimResults_ Call(const Script::MonteCarloSettings_& settings, size_t paths = 2051, double spot = 100.0) {
        const Script::ScriptProductData_ product("call", {Cell_("K"), Cell_(TODAY.AddDays(365))}, {"99", "pay PAYS MAX(SPOT() - K, 0)"});
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        const Handle_<ModelData_> model(new BSModelData_("bs", spot, 0.2, 0.03, 0.01));
        return Script::MCSimulation<Number_>(product, model, paths, valuation, settings);
    }
} // namespace

TEST(ScriptJitTest, TestDefaultAndExplicitAadet) {
    Script::MonteCarloSettings_ settings;
    const char* configured = std::getenv("DAL_AAD_ENGINE");
    ASSERT_EQ(settings.aadEngine_, configured && *configured ? configured : "JIT");
    const auto result = Call(settings);
    ASSERT_EQ(result.aad_.engine_, Script::JitAvailable() && settings.aadEngine_ == "JIT" ? "JIT" : "AADET") << result.aad_.fallback_.c_str();
    settings.aadEngine_ = "AADET";
    const auto reference = Call(settings);
    ASSERT_EQ(reference.aad_.engine_, "AADET");
    ASSERT_TRUE(reference.aad_.fallback_.empty());
    ASSERT_EQ(result.names_, reference.names_);
    ASSERT_EQ(result.risks_.size(), 5U);
    ASSERT_NEAR(result.aggregated_, reference.aggregated_, 1e-8);
    for (size_t i = 0; i < result.risks_.size(); ++i)
        ASSERT_NEAR(result.risks_[i], reference.risks_[i], 1e-10);
}

namespace {
    Script::SimResults_ Price(std::string_view name, const String_& engine, size_t paths, double spot = 100.0, double rho = 0.35) {
        return Script::MCSimulation<Number_>(Cases::Product(name), Cases::Model(name, spot, rho), paths, Cases::Valuation(),
                                             Cases::Settings(engine, name));
    }

    void Check(const Script::SimResults_& result, const Script::SimResults_& reference, size_t paths) {
        ASSERT_EQ(reference.aad_.engine_, "AADET");
        ASSERT_EQ(result.aad_.engine_, Script::JitAvailable() ? "JIT" : "AADET") << result.aad_.fallback_.c_str();
        if (Script::JitAvailable()) {
            ASSERT_TRUE(result.aad_.fallback_.empty());
            ASSERT_GT(result.aad_.codeBytes_, 0U);
            ASSERT_GT(result.aad_.workspaceBytesPerWorker_, 0U);
        } else
            ASSERT_FALSE(result.aad_.fallback_.empty());
        ASSERT_EQ(result.names_, reference.names_);
        ASSERT_EQ(result.results_, reference.results_);
        ASSERT_NEAR(result.aggregated_ / paths, reference.aggregated_ / paths, 1e-9);
        ASSERT_EQ(result.risks_.size(), reference.risks_.size());
        for (size_t i = 0; i < result.risks_.size(); ++i)
            ASSERT_NEAR(result.risks_[i], reference.risks_[i], 1e-8) << result.names_[i].c_str();
    }

    void CheckRecordedReplay(const Script::SimResults_& replay, const Script::SimResults_& reference) {
        ASSERT_EQ(reference.aad_.engine_, "AADET");
        ASSERT_EQ(replay.aad_.engine_, Script::JitAvailable() ? "JIT" : "AADET");
        ASSERT_FALSE(replay.aad_.fallback_.empty());
        ASSERT_EQ(replay.aad_.codeBytes_, 0U);
        ASSERT_EQ(replay.aggregated_, reference.aggregated_);
        ASSERT_EQ(replay.names_, reference.names_);
        ASSERT_EQ(replay.risks_.size(), reference.risks_.size());
        // The recorded path can still use distinct reverse kernels with different multiply-add rounding.
        const double relative = replay.aad_.engine_ == reference.aad_.engine_ ? 0.0 : 1e-13;
        for (size_t i = 0; i < reference.risks_.size(); ++i)
            ASSERT_NEAR(replay.risks_[i], reference.risks_[i], relative * std::abs(reference.risks_[i])) << reference.names_[i].c_str();
    }
} // namespace

TEST(ScriptJitTest, TestAllProductPricesAndAllNamedGreeks) {
    for (const auto name : Cases::NAMES) {
        SCOPED_TRACE(std::string(name));
        const size_t paths = 4099;
        const auto reference = Price(name, "AADET", paths);
        const auto result = Price(name, "JIT", paths);
        ASSERT_GT(reference.aggregated_, 0);
        Check(result, reference, paths);
    }
}

TEST(ScriptJitTest, TestLongBarrierReusesTemporaryValuesAndAdjoints) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto result = Price("upout", "JIT", 259);
    Check(result, Price("upout", "AADET", 259), 259);
    const size_t maxBytes = Dal::AAD::Jit::ActiveIsa() == Dal::AAD::Jit::Isa_::AVX512 ? 48U * 1024U : 24U * 1024U;
    ASSERT_LE(result.aad_.workspaceBytesPerWorker_, maxBytes);
}

TEST(ScriptJitTest, TestTailAndChunkBoundaries) {
    for (size_t paths : {1, 2, 3, 4, 5, 63, 64, 65, 129, 16385}) {
        SCOPED_TRACE(paths);
        Check(Price("call", "JIT", paths), Price("call", "AADET", paths), paths);
    }
}

TEST(ScriptJitTest, TestCacheRebindsMarketAndInvalidatesStructureAndPolicy) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto first = Price("basket", "JIT", 257);
    const auto moved = Price("basket", "JIT", 257, 108.0);
    ASSERT_TRUE(moved.aad_.cacheHit_);
    ASSERT_NE(first.aggregated_, moved.aggregated_);
    Check(moved, Price("basket", "AADET", 257, 108.0), 257);
    const auto changed = Price("basket", "JIT", 257, 108.0, -0.45);
    ASSERT_FALSE(changed.aad_.cacheHit_);
    Check(changed, Price("basket", "AADET", 257, 108.0, -0.45), 257);
    Price("bermput", "JIT", 257);
    const auto refit = Price("bermput", "JIT", 257, 90.0);
    ASSERT_FALSE(refit.aad_.cacheHit_);
    Check(refit, Price("bermput", "AADET", 257, 90.0), 257);
}

TEST(ScriptJitTest, TestFallbackAndInvalidSettings) {
    auto settings = Cases::Settings("unknown");
    ASSERT_THROW(Call(settings), Dal::ScriptError_);
    settings.aadEngine_ = "JIT";
    settings.compiled_ = false;
    const auto tree = Call(settings);
    ASSERT_EQ(tree.aad_.engine_, Script::JitAvailable() ? "JIT" : "AADET");
    ASSERT_FALSE(tree.aad_.fallback_.empty());
    ASSERT_EQ(tree.aad_.codeBytes_, 0U);
    settings.compiled_ = true;
    const Script::ScriptProductData_ fuzzyOr("fuzzy_or", {Cell_(TODAY.AddDays(365))}, {"IF SPOT() > 110 OR SPOT() < 90 THEN pay PAYS 1 END"});
    const auto jitOr = Script::MCSimulation<Number_>(fuzzyOr, Cases::Model("call"), 129, Cases::Valuation(), settings);
    auto aadetSettings = settings;
    aadetSettings.aadEngine_ = "AADET";
    Check(jitOr, Script::MCSimulation<Number_>(fuzzyOr, Cases::Model("call"), 129, Cases::Valuation(), aadetSettings), 129);
    const Script::ScriptProductData_ product("unsupported", {Cell_(TODAY.AddDays(365))}, {"IF SPOT() > 110 THEN APPEND(v, 1) END pay PAYS SUM(v)"});
    const auto fallback = Script::MCSimulation<Number_>(product, Cases::Model("call"), 129, Cases::Valuation(), settings);
    const auto native = Script::MCSimulation<Number_>(product, Cases::Model("call"), 129, Cases::Valuation(), aadetSettings);
    CheckRecordedReplay(fallback, native);
    ASSERT_THROW(Call(Cases::Settings("JIT"), 0), Dal::ScriptError_);
    ASSERT_THROW(Call(Cases::Settings("JIT"), 100, -1.0), Dal::Exception_);
}

TEST(ScriptJitTest, TestRawPreparedAndPassiveCalls) {
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    const auto product = Cases::Product("call");
    const auto model = Cases::Model("call");
    Script::ScriptProduct_ raw(product.Dates(), product.EventTexts());
    raw.PreProcess(true, false);
    const auto settings = Cases::Settings("JIT");
    const auto reference = Script::MCSimulation<Number_>(raw, model, 259, Cases::Settings("AADET"));
    const auto recorded = Script::MCSimulation<Number_>(raw, model, 259, settings);
    CheckRecordedReplay(recorded, reference);
    auto metadata = Dal::CreateModel<double>(model);
    const auto prepared = Script::PrepareScript(product, metadata.get(), Cases::Valuation(), settings);
    Check(Script::MCSimulation<Number_>(prepared, model, 259, settings.rsg_, false, true, -1, settings.smooth_), reference, 259);
    const auto passive = Script::MCSimulation<double>(product, model, 259, Cases::Valuation());
    ASSERT_TRUE(passive.aad_.engine_.empty());
    auto forwardSettings = settings;
    forwardSettings.enableAad_ = false;
    const auto forward = Script::MCSimulation<double>(product, model, 259, Cases::Valuation(), forwardSettings);
    if (Script::JitAvailable()) {
        ASSERT_GT(forward.aad_.codeBytes_, 0U);
        ASSERT_GT(forward.aad_.workspaceBytesPerWorker_, 0U);
    }
    ASSERT_NEAR(forward.aggregated_, passive.aggregated_, 1e-8);
    ASSERT_NEAR(passive.aggregated_, reference.aggregated_, 1e-8);
    const Dal::AAD::EngineScope_ outer("JIT");
    forwardSettings.aadEngine_ = "AADET";
    const auto interpreted = Script::MCSimulation<double>(raw, model, 259, forwardSettings);
    ASSERT_EQ(interpreted.aad_.Backend(), "DOUBLE");
    ASSERT_TRUE(interpreted.aad_.fallback_.empty());
    ASSERT_EQ(Dal::AAD::CurrentEngine(), "JIT");
}

TEST(ScriptJitTest, TestJitDiagnosticsSeparateTrainingReplayAndFallback) {
    Script::JitDiagnostics_ trace;
    const Script::ScopedJitDiagnostics_ observe(&trace);
    auto settings = Cases::Settings("JIT", "bermput");
    settings.enableAad_ = false;
    const Dal::AAD::EngineScope_ selected("AADET");
    const auto hard = Script::MCSimulation<double>(Cases::Product("bermput"), Cases::Model("bermput"), 513, Cases::Valuation(), settings);
    ASSERT_GE(trace.size(), 2U);
    ASSERT_EQ(trace.front().phase_, "LSMC.Training");
    ASSERT_EQ(trace.back().phase_, "LSMC.HardReplay");
    ASSERT_EQ(trace.back().execution_.Backend(), hard.aad_.Backend());
    if (Script::JitAvailable()) {
        ASSERT_TRUE(trace.front().execution_.WholePath()) << trace.front().execution_.fallback_.c_str();
        ASSERT_TRUE(hard.aad_.WholePath()) << hard.aad_.fallback_.c_str();
        ASSERT_TRUE(hard.aad_.engine_.empty());
    }

    Script::JitDiagnostics_ nested;
    const auto count = trace.size();
    {
        const Script::ScopedJitDiagnostics_ inner(&nested);
        settings.compiled_ = false;
        const auto tree = Script::MCSimulation<double>(Cases::Product("call"), Cases::Model("call"), 513, Cases::Valuation(), settings);
        ASSERT_EQ(tree.aad_.Backend(), "DOUBLE");
        ASSERT_FALSE(tree.aad_.fallback_.empty());
        ASSERT_EQ(tree.aad_.codeBytes_, 0U);
        ASSERT_EQ(nested.size(), 1U);
        ASSERT_EQ(nested.front().execution_.fallback_, tree.aad_.fallback_);
    }
    ASSERT_EQ(trace.size(), count);
    const auto native = Price("call", "AADET", 513);
    ASSERT_EQ(native.aad_.Backend(), "AADET");
    ASSERT_EQ(trace.size(), count + 1);
    ASSERT_TRUE(trace.back().execution_.fallback_.empty());
    const auto fuzzy = Price("bermput", "JIT", 513);
    ASSERT_EQ(trace.back().phase_, "LSMC.AAD");
    ASSERT_EQ(trace.back().execution_.codeBytes_, fuzzy.aad_.codeBytes_);
    const auto foreign = std::async(std::launch::async, [] {
                             Script::JitDiagnostics_ local;
                             const Script::ScopedJitDiagnostics_ record(&local);
                             Price("call", "AADET", 257);
                             return local;
                         }).get();
    ASSERT_EQ(foreign.size(), 1U);
    ASSERT_EQ(foreign.front().phase_, "ScriptMC.AAD");
    ASSERT_EQ(trace.back().phase_, "LSMC.AAD");
}

TEST(ScriptJitTest, TestModelAndStrikeCentralDifferences) {
    const auto price = [](const std::array<double, 5>& x, bool risk) {
        const Script::ScriptProductData_ data("call", {Cell_("K"), Cell_(TODAY.AddDays(365))},
                                              {String_(std::to_string(x[4])), "pay PAYS MAX(SPOT() - K, 0)"});
        const Handle_<ModelData_> model(new BSModelData_("model", x[0], x[1], x[2], x[3]));
        if (risk)
            return Script::MCSimulation<Number_>(data, model, 257, Cases::Valuation(), Cases::Settings("JIT"));
        return Script::MCSimulation<double>(data, model, 257, Cases::Valuation());
    };
    const std::array<double, 5> x{102.31, 0.22, 0.031, 0.012, 99.1};
    const auto result = price(x, true);
    ASSERT_EQ(result.risks_.size(), x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        auto up = x, down = x;
        const double h = x[i] > 1.0 ? 1e-4 : 1e-6;
        up[i] += h;
        down[i] -= h;
        const auto fd = (price(up, false).aggregated_ - price(down, false).aggregated_) / (514.0 * h);
        ASSERT_NEAR(result.risks_[i], fd, 2e-7);
    }
}

TEST(ScriptJitTest, TestMixedEnginesConcurrentRequests) {
    const auto reference = Price("asian", "AADET", 2049);
    auto future = std::async(std::launch::async, [] { return Price("asian", "JIT", 2049); });
    const auto simultaneous = Price("asian", "AADET", 2049);
    ASSERT_EQ(reference.risks_, simultaneous.risks_);
    Check(future.get(), reference, 2049);
}

TEST(ScriptJitTest, TestDeterministicAndTiedPayoffs) {
    const auto model = Cases::Model("call");
    const Script::ScriptProductData_ data("today", {Cell_(TODAY)}, {"pay PAYS MAX(SPOT() - 100, 0)"});
    const auto run = [&](const String_& engine) {
        return Script::MCSimulation<Number_>(data, model, 7, Cases::Valuation(), Cases::Settings(engine));
    };
    const auto value = run("JIT");
    Check(value, run("AADET"), 7);
    ASSERT_EQ(value.aggregated_, 0.0);
    ASSERT_EQ(value.risks_[0], 1.0);
    ASSERT_EQ(value.risks_[1], 0.0);
}

TEST(ScriptJitTest, TestMultiFactorGsrCompilesAllModelSensitivities) {
    for (auto name : Cases::RATE_NAMES) {
        SCOPED_TRACE(std::string(name));
        const auto expected = Price(name, "AADET", 4099);
        ASSERT_GT(expected.aggregated_, 0.0);
        ASSERT_EQ(expected.names_.size(), name == "gsr3" ? 12U : 8U);
        Check(Price(name, "JIT", 4099), expected, 4099);
        auto rebound = Price(name, "JIT", 4099, 100.0, -0.22);
        Check(rebound, Price(name, "AADET", 4099, 100.0, -0.22), 4099);
        if (Script::JitAvailable())
            ASSERT_TRUE(rebound.aad_.cacheHit_);
    }
}

TEST(ScriptJitTest, TestConcurrentRatesAndNativeRecordingKeepTheirOwnTapes) {
    const auto expected = Price("cap", "AADET", 8193);
    for (int i = 0; i < 8; ++i) {
        auto compiled = std::async(std::launch::async, [] { return Price("cap", "JIT", 8193); });
        const auto native = Price("cap", "AADET", 8193);
        ASSERT_EQ(expected.risks_, native.risks_);
        Check(compiled.get(), expected, 8193);
    }
}

TEST(ScriptJitTest, TestGsrUnsupportedOperationPreservesRiskAndNextRecording) {
    const Script::ScriptProductData_ data("fallback", {Cell_(TODAY.AddDays(365))},
                                          {"IF FIX(IR[USD,DF,2028-01-03]) > 0.9 THEN APPEND(v, 1) END pay PAYS SUM(v)"});
    const auto run = [&](const String_& engine) {
        return Script::MCSimulation<Number_>(data, Cases::Model("gsr"), 257, Cases::Valuation(), Cases::Settings(engine));
    };
    const auto reference = run("AADET");
    const auto replay = run("JIT");
    CheckRecordedReplay(replay, reference);
    Check(Price("cap", "JIT", 257), Price("cap", "AADET", 257), 257);
}

TEST(ScriptJitTest, TestSingleFactorGsrDelayedPaymentsWithBridgeAndCentralDifferences) {
    const Script::ScriptProductData_ product(
        "rates", {Cell_("N"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"100", "pay PAYS N * FIX(IR[USD,LIBOR_3M_LCH]) ON 2025-01-03", "pay PAYS N * FIX(IR[USD,SWAP,2Y]) ON 2026-03-05 pay PAYS 1 ON 2026-03-05"});
    const auto price = [&](const std::array<double, 4>& x, const String_& engine) {
        const Handle_<Dal::GSRCurveData_> curve(new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(1825)},
                                                                       {0.0, x[0], x[1]}, {}, Dal::Matrix_<>(0, 0)));
        const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("vol", {TODAY}, {x[2]}, {TODAY}, {x[3]}));
        const Handle_<ModelData_> model(new Dal::GSRModelData_("rates", curve, vol));
        auto settings = Cases::Settings(engine);
        settings.useBb_ = true;
        if (engine.empty()) {
            settings.enableAad_ = false;
            settings.aadEngine_ = "AADET";
            return Script::MCSimulation<double>(product, model, 257, Cases::Valuation(), settings);
        }
        return Script::MCSimulation<Number_>(product, model, 257, Cases::Valuation(), settings);
    };
    const std::array<double, 4> x{-0.035, -0.175, 0.01, 1.0};
    const auto result = price(x, "JIT");
    Check(result, price(x, "AADET"), 257);
    ASSERT_EQ(result.risks_.size(), x.size() + 1);
    for (size_t i = 0; i < x.size(); ++i) {
        auto up = x, down = x;
        up[i] += 1e-6;
        down[i] -= 1e-6;
        const auto fd = (price(up, "").aggregated_ - price(down, "").aggregated_) / (514.0 * 1e-6);
        ASSERT_NEAR(result.risks_[i], fd, 3e-7) << result.names_[i].c_str();
    }
}

TEST(ScriptJitTest, TestGuardedOutDivisionReplaysWithoutDuplicatingContributions) {
    const Script::ScriptProductData_ data("guard", {Cell_(TODAY.AddDays(365))},
                                          {"IF SPOT() >= 100:1 THEN pay PAYS 1 / MAX(SPOT() - 90, 0) ELSE pay PAYS 0 END"});
    const auto run = [&](const String_& engine) {
        return Script::MCSimulation<Number_>(data, Cases::Model("call"), 8193, Cases::Valuation(), Cases::Settings(engine));
    };
    const auto reference = run("AADET");
    const auto actual = run("JIT");
    ASSERT_GT(reference.aggregated_, 0);
    CheckRecordedReplay(actual, reference);
}

TEST(ScriptJitTest, TestBrownianBridgePreservesPreparedDraws) {
    const auto run = [](const String_& engine) {
        auto settings = Cases::Settings(engine);
        settings.useBb_ = true;
        return Script::MCSimulation<Number_>(Cases::Product("asian"), Cases::Model("asian"), 2051, Cases::Valuation(), settings);
    };
    Check(run("JIT"), run("AADET"), 2051);
}

TEST(ScriptJitTest, TestPortfolioRoundRobinReusesCachedKernels) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const std::array<std::string_view, 4> names{"call", "asian", "upout", "gsr"};
    for (auto name : names) {
        const auto cold = Price(name, "JIT", 257);
        ASSERT_TRUE(cold.aad_.fallback_.empty());
    }
    for (auto name : names) {
        const auto warm = Price(name, "JIT", 257);
        ASSERT_TRUE(warm.aad_.fallback_.empty());
        ASSERT_TRUE(warm.aad_.cacheHit_) << std::string(name);
    }
}

TEST(ScriptJitTest, TestBatchedJitIsBitwiseStableAcrossWorkerCounts) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    auto* pool = Dal::ThreadPool_::GetInstance();
    const size_t saved = pool->NumThreads();
    struct RestoreThreads_ {
        Dal::ThreadPool_* pool_;
        size_t count_;
        ~RestoreThreads_() { pool_->Start(count_, true); }
    } restore{pool, saved};
    for (auto name : {"call", "upout", "gsr3"}) {
        SCOPED_TRACE(std::string(name));
        pool->Start(1, true);
        const auto single = Price(name, "JIT", 2051);
        pool->Start(4, true);
        const auto multi = Price(name, "JIT", 2051);
        ASSERT_EQ(single.aggregated_, multi.aggregated_);
        ASSERT_EQ(single.risks_, multi.risks_);
        Check(multi, Price(name, "AADET", 2051), 2051);
    }
}

TEST(ScriptJitTest, TestMultiAssetCorrelatedBsAndVectorExtremaCompileToJit) {
    Dal::Matrix_<> corr(5, 5, 0.3);
    for (int i = 0; i < 5; ++i) {
        corr(i, i) = 1.0;
        if (i + 1 < 5)
            corr(i, i + 1) = corr(i + 1, i) = 0.55;
    }
    const Handle_<ModelData_> model(new Dal::CorrelatedBSModelData_("basket5", {"EQ[A]", "EQ[B]", "EQ[C]", "EQ[D]", "EQ[E]"},
                                                                    {100.0, 96.0, 104.0, 92.0, 108.0}, {0.20, 0.24, 0.18, 0.27, 0.22},
                                                                    {0.01, 0.015, 0.005, 0.02, 0.01}, 0.035, corr));
    const Script::ScriptProductData_ product("rainbow5", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
                                             {"mid = 0.5 * (FIX(EQ[A]) + FIX(EQ[E]))",
                                              "APPEND(perf, FIX(EQ[A]) / 100) APPEND(perf, FIX(EQ[B]) / 96) APPEND(perf, FIX(EQ[C]) / 104) "
                                              "APPEND(perf, FIX(EQ[D]) / 92) APPEND(perf, FIX(EQ[E]) / 108) "
                                              "pay PAYS 100 * MAX(MIN(perf) - 0.85, 0) + 50 * MAX(MAX(perf) - 1.05, 0) + 0.1 * MAX(mid - 100, 0)"});
    const auto reference = Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), Cases::Settings("AADET"));
    const auto actual = Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_GT(reference.aggregated_, 0.0);
    ASSERT_EQ(reference.risks_.size(), 16U);
    Check(actual, reference, 2051);
}

TEST(ScriptJitTest, TestMathOpcodesSqrtLogExpPowAndConstDivCompileToJit) {
    const Script::ScriptProductData_ product(
        "mathops", {Cell_("K"), Cell_(TODAY.AddDays(365))},
        {"100",
         "s = SPOT() "
         "pay PAYS SQRT(s) + LOG(s / K + 1.5) + EXP(0.005 * (s - K)) + (s / K) ^ 1.35 + 1.05 ^ (s / K) + (s / K) ^ (1.0 + 0.002 * s) + 100 / s"});
    const auto run = [&](const String_& engine) {
        return Script::MCSimulation<Number_>(product, Cases::Model("call"), 2051, Cases::Valuation(), Cases::Settings(engine));
    };
    const auto reference = run("AADET");
    const auto actual = run("JIT");
    ASSERT_GT(reference.aggregated_, 0.0);
    Check(actual, reference, 2051);
}

TEST(ScriptJitTest, TestPreparedIrnUsesPathKernelAcrossChunksAndTail) {
    constexpr size_t paths = 8195;
    for (bool bridge : {false, true}) {
        const auto run = [&](const String_& engine, bool aad) {
            auto settings = Cases::Settings(engine);
            settings.enableAad_ = aad;
            settings.rsg_ = "irn";
            settings.normalPrecision_ = bridge ? "Fast" : "Precise";
            settings.useBb_ = bridge;
            const auto product = Cases::Product("call");
            const auto model = Cases::Model("call");
            return aad ? Script::MCSimulation<Number_>(product, model, paths, Cases::Valuation(), settings)
                       : Script::MCSimulation<double>(product, model, paths, Cases::Valuation(), settings);
        };
        Check(run("JIT", true), run("AADET", true), paths);
        const auto forward = run("JIT", false);
        ASSERT_EQ(forward.aad_.WholePath(), Script::JitAvailable()) << forward.aad_.fallback_.c_str();
        ASSERT_NEAR(forward.aggregated_ / paths, run("AADET", false).aggregated_ / paths, 1e-10);
    }
}

TEST(ScriptJitTest, TestRandomizedLsmcUsesShiftedTrainingAndReplayKernels) {
    constexpr size_t paths = 519;
    for (bool aad : {false, true}) {
        const auto run = [&](const String_& engine) {
            auto settings = Cases::Settings(engine, "bermput");
            settings.enableAad_ = aad;
            settings.lsmcTrainingPaths_ = 1027;
            settings.lsmcValidationPaths_ = 257;
            settings.lsmcRqmcReplicates_ = 3;
            settings.lsmcTrainingSeed_ = 17;
            settings.lsmcPricingSeed_ = 29;
            settings.lsmcPolicyRiskMode_ = aad ? "RetrainedBump" : "Frozen";
            const auto product = Cases::Product("bermput");
            const auto model = Cases::Model("bermput");
            return aad ? Script::MCSimulation<Number_>(product, model, paths, Cases::Valuation(), settings)
                       : Script::MCSimulation<double>(product, model, paths, Cases::Valuation(), settings);
        };
        const auto reference = run("AADET");
        Script::JitDiagnostics_ trace;
        const Script::ScopedJitDiagnostics_ record(&trace);
        const auto result = run("JIT");
        ASSERT_FALSE(trace.empty());
        for (const auto& event : trace)
            ASSERT_EQ(event.execution_.WholePath(), Script::JitAvailable()) << event.phase_.c_str() << " " << event.execution_.fallback_.c_str();
        ASSERT_NEAR(result.aggregated_ / paths, reference.aggregated_ / paths, 1e-10);
        ASSERT_EQ(result.names_, reference.names_);
        ASSERT_EQ(result.risks_.size(), reference.risks_.size());
        for (size_t i = 0; i < result.risks_.size(); ++i)
            ASSERT_NEAR(result.risks_[i], reference.risks_[i], 1e-7) << result.names_[i].c_str();
    }
}

TEST(ScriptJitTest, TestLsmcTrainingJitMatchesAadetForRetrainedBumpAndValidation) {
    auto run = [&](const String_& engine) {
        auto settings = Cases::Settings(engine, "bermput");
        settings.lsmcTrainingPaths_ = 2048;
        settings.lsmcValidationPaths_ = 512;
        settings.lsmcPolicyRiskMode_ = "RetrainedBump";
        return Script::MCSimulation<Number_>(Cases::Product("bermput"), Cases::Model("bermput"), 2051, Cases::Valuation(), settings);
    };
    const auto reference = run("AADET");
    const auto actual = run("JIT");
    ASSERT_GT(reference.aggregated_, 0.0);
    ASSERT_EQ(actual.aad_.engine_, Script::JitAvailable() ? "JIT" : "AADET") << actual.aad_.fallback_.c_str();
    ASSERT_EQ(actual.names_, reference.names_);
    ASSERT_NEAR(actual.aggregated_ / 2051.0, reference.aggregated_ / 2051.0, 1e-9);
    ASSERT_EQ(actual.risks_.size(), reference.risks_.size());
    for (size_t i = 0; i < actual.risks_.size(); ++i)
        ASSERT_NEAR(actual.risks_[i], reference.risks_[i], 1e-7) << actual.names_[i].c_str();
}

TEST(ScriptJitTest, TestCorrelatedBsBermudanTrainingMatchesAadet) {
    Dal::Matrix_<> corr(3, 3, 0.35);
    for (int i = 0; i < 3; ++i)
        corr(i, i) = 1.0;
    const Handle_<ModelData_> model(new Dal::CorrelatedBSModelData_("tri", {"EQ[A]", "EQ[B]", "EQ[C]"}, {100.0, 98.0, 102.0}, {0.22, 0.25, 0.19},
                                                                    {0.01, 0.015, 0.02}, 0.03, corr));
    Script::ScriptProductSettings_ productSettings;
    productSettings.defaultIndex_ = "EQ[A]";
    const Script::ScriptProductData_ product("berm3", {Cell_(TODAY.AddDays(120)), Cell_(TODAY.AddDays(240)), Cell_(TODAY.AddDays(365))},
                                             {"EXERCISE MAX(101 - (FIX(EQ[A]) + FIX(EQ[B]) + FIX(EQ[C])) / 3, 0)",
                                              "EXERCISE MAX(101 - (FIX(EQ[A]) + FIX(EQ[B]) + FIX(EQ[C])) / 3, 0)",
                                              "pay PAYS MAX(101 - (FIX(EQ[A]) + FIX(EQ[B]) + FIX(EQ[C])) / 3, 0)"},
                                             productSettings);
    auto run = [&](const String_& engine) {
        auto settings = Cases::Settings(engine);
        settings.lsmcTrainingPaths_ = 2048;
        return Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), settings);
    };
    const auto reference = run("AADET");
    const auto actual = run("JIT");
    ASSERT_GT(reference.aggregated_, 0.0);
    ASSERT_EQ(actual.risks_.size(), 10U);
    Check(actual, reference, 2051);
}

namespace {
    void CheckJitRngConfig(std::string_view name, const char* rsg, bool useBb, const char* precision) {
        auto run = [&](const String_& engine) {
            auto settings = Cases::Settings(engine, name);
            settings.usePassiveConstants_ = false;
            settings.rsg_ = rsg;
            settings.useBb_ = useBb;
            settings.normalPrecision_ = precision;
            return Script::MCSimulation<Number_>(Cases::Product(name), Cases::Model(name), 2051, Cases::Valuation(), settings);
        };
        const auto reference = run("AADET");
        const auto actual = run("JIT");
        ASSERT_GT(reference.aggregated_, 0.0) << name;
        Check(actual, reference, 2051);
    }
} // namespace

TEST(ScriptJitTest, TestBrownianBridgeAndMrg32JitMatchAadet) {
    for (const auto* name : {"asian", "upout", "basket", "cap", "bermput"})
        ASSERT_NO_FATAL_FAILURE(CheckJitRngConfig(name, "sobol", true, "Default"));
    for (const auto* precision : {"Default", "Precise"}) {
        ASSERT_NO_FATAL_FAILURE(CheckJitRngConfig("call", "mrg32", false, precision));
        ASSERT_NO_FATAL_FAILURE(CheckJitRngConfig("asian", "mrg32", true, precision));
    }
}

namespace {
    Handle_<ModelData_> MakeHybridBsLogDfModel(double spotA = 100.0) {
        Dal::HybridSettings_ h;
        h.domesticCurrency_ = "USD";
        h.components_ = {
            Handle_<Dal::HybridComponentData_>(
                new Dal::HybridLogDfRateData_("usd", "USD", {0.0, 0.25, 0.5, 1.0, 2.0}, {0.0, -0.008, -0.017, -0.036, -0.075}, "LOG_CUBIC_NATURAL")),
            Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("aaa", "EQ[AAA]", "USD", "W_AAA", spotA, 0.22, 0.01)),
            Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("bbb", "EQ[BBB]", "USD", "W_BBB", 98.0, 0.28, 0.015))};
        Dal::Matrix_<> corr(2, 2, 0.45);
        corr(0, 0) = corr(1, 1) = 1.0;
        h.correlation_ = Handle_<Dal::HybridCorrelationData_>(new Dal::HybridConstantCorrelationData_("corr", {"W_AAA", "W_BBB"}, corr));
        return Handle_<ModelData_>(new Dal::HybridModelData_("hybrid_bs_logdf", h));
    }

    Handle_<ModelData_> MakeHybridLocalVolModel(double spot = 100.0, double volShift = 0.0, double maxStep = 1.0 / 24.0) {
        const Dal::Vector_<> spots{60.0, 80.0, 100.0, 120.0, 150.0};
        const Dal::Vector_<> times{0.0, 0.5, 1.0};
        Dal::Matrix_<> vols(5, 3);
        const double grid[5][3] = {{0.34, 0.31, 0.29}, {0.27, 0.25, 0.24}, {0.21, 0.20, 0.195}, {0.18, 0.185, 0.19}, {0.20, 0.21, 0.22}};
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 3; ++j)
                vols(i, j) = grid[i][j] + volShift;
        const Handle_<Dal::LocalVolSurfaceData_> surf(new Dal::LocalVolSurfaceData_("lv", spots, times, vols));
        Dal::HybridSettings_ h;
        h.domesticCurrency_ = "USD";
        h.components_ = {
            Handle_<Dal::HybridComponentData_>(new Dal::HybridLogDfRateData_("usd", "USD", {0.0, 0.5, 1.0, 2.0}, {0.0, -0.018, -0.038, -0.080})),
            Handle_<Dal::HybridComponentData_>(new Dal::HybridLocalVolEquityData_("eq", "EQ[A]", "USD", "W_EQ", spot, 0.01, surf, maxStep))};
        h.correlation_ = Handle_<Dal::HybridCorrelationData_>(new Dal::HybridConstantCorrelationData_("corr", {"W_EQ"}, Dal::Matrix_<>(1, 1, 1.0)));
        return Handle_<ModelData_>(new Dal::HybridModelData_("hybrid_lv", h));
    }

    Handle_<ModelData_> MakeHybridGsrEqModel(size_t factors, double volScale = 1.0) {
        Dal::Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.032;
        proj(0, 2) = -0.32;
        const Handle_<Dal::GSRCurveData_> curve(
            new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
        Dal::HybridSettings_ h;
        h.domesticCurrency_ = "USD";
        if (factors == 1) {
            const Handle_<Dal::GSRVolData_> vol(
                new Dal::GSRVolData_("vol", {TODAY, TODAY.AddDays(180)}, {0.015 * volScale, 0.018 * volScale}, {TODAY}, {1.0}));
            h.components_ = {Handle_<Dal::HybridComponentData_>(new Dal::HybridGSRRateData_("rate", {"R0"}, curve, vol)),
                             Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("eq", "EQ[A]", "USD", "EQ", 100.0, 0.22, 0.01))};
            h.correlation_ = Dal::AssembleHybridCorrelation("corr", h.components_, {{"EQ", "R0", -0.3}});
        } else {
            Dal::MultiFactorGSRVolSettings_ mv;
            mv.factorNames_ = {"R0", "R1"};
            mv.gKnotDates_ = {TODAY, TODAY.AddDays(180)};
            mv.hKnotDates_ = {TODAY};
            mv.gValues_ = Dal::Matrix_<>(2, 2);
            mv.gValues_(0, 0) = 0.016 * volScale;
            mv.gValues_(0, 1) = 0.019 * volScale;
            mv.gValues_(1, 0) = 0.010 * volScale;
            mv.gValues_(1, 1) = 0.012 * volScale;
            mv.hValues_ = Dal::Matrix_<>(2, 1);
            mv.hValues_(0, 0) = 1.0;
            mv.hValues_(1, 0) = 0.65;
            mv.correlations_ = Dal::Matrix_<>(2, 2, 0.35);
            mv.correlations_(0, 0) = mv.correlations_(1, 1) = 1.0;
            const Handle_<Dal::MultiFactorGSRVolData_> multiVol(new Dal::MultiFactorGSRVolData_("mv", mv));
            h.components_ = {Handle_<Dal::HybridComponentData_>(new Dal::HybridGSRRateData_("rate", {}, curve, multiVol)),
                             Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("eq", "EQ[A]", "USD", "EQ", 100.0, 0.22, 0.01))};
            h.correlation_ = Dal::AssembleHybridCorrelation("corr", h.components_, {{"EQ", "R0", -0.25}, {"EQ", "R1", 0.15}});
        }
        return Handle_<ModelData_>(new Dal::HybridModelData_("hybrid_gsr_eq", h));
    }
} // namespace

TEST(ScriptJitTest, TestHybridBsLogDfAndFxBasketCompileToJit) {
    const Script::ScriptProductData_ bsProduct(
        "hybrid_bs", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"99", "mid = 0.5 * (FIX(EQ[AAA]) + FIX(EQ[BBB]))", "pay PAYS MAX(0.5 * (mid + 0.5 * (FIX(EQ[AAA]) + FIX(EQ[BBB]))) - K, 0)"});
    const auto bsModel = MakeHybridBsLogDfModel(100.0);
    const auto bsRef = Script::MCSimulation<Number_>(bsProduct, bsModel, 2051, Cases::Valuation(), Cases::Settings("AADET"));
    const auto bsJit = Script::MCSimulation<Number_>(bsProduct, bsModel, 2051, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_GT(bsRef.aggregated_, 0.0);
    Check(bsJit, bsRef, 2051);
    const auto bsReboundModel = MakeHybridBsLogDfModel(105.0);
    const auto bsRebound = Script::MCSimulation<Number_>(bsProduct, bsReboundModel, 2051, Cases::Valuation(), Cases::Settings("JIT"));
    if (Script::JitAvailable())
        ASSERT_TRUE(bsRebound.aad_.cacheHit_);
    Check(bsRebound, Script::MCSimulation<Number_>(bsProduct, bsReboundModel, 2051, Cases::Valuation(), Cases::Settings("AADET")), 2051);

    const Handle_<Dal::HybridBSEquityData_> a(new Dal::HybridBSEquityData_("a", "EQ[A]", "EUR", "W2", 100.0, 0.20, 0.01));
    const Handle_<Dal::HybridBSEquityData_> b(new Dal::HybridBSEquityData_("b", "EQ[B]", "EUR", "W1", 80.0, 0.26, 0.02));
    Dal::HybridSettings_ fx;
    fx.domesticCurrency_ = "USD";
    fx.components_ = {Handle_<Dal::HybridComponentData_>(new Dal::HybridFxBasketData_("euro", "USD", "EUR", "W3", 1.15, 0.11, 0.03, {a, b})),
                      Handle_<Dal::HybridComponentData_>(new Dal::HybridDeterministicRateData_("cash", "USD", 0.045)),
                      Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("us", "EQ[C]", "USD", "W4", 95.0, 0.18, 0.01))};
    fx.correlation_ =
        Dal::AssembleHybridCorrelation("corr", fx.components_, {{"W1", "W2", 0.5}, {"W1", "W3", -0.25}, {"W2", "W3", 0.3}, {"W3", "W4", -0.15}});
    const Handle_<ModelData_> fxModel(new Dal::HybridModelData_("hybrid_fx", fx));
    const Script::ScriptProductData_ fxProduct(
        "quanto", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"95", "s1 = FIX(EQ[A]) * FIX(FX[EUR/USD]) / 1.15",
         "pay PAYS MAX(0.5 * s1 + 0.25 * FIX(EQ[B]) * FIX(FX[EUR/USD]) / 0.92 + 0.25 * FIX(EQ[C]) - K, 0)"});
    const auto fxRef = Script::MCSimulation<Number_>(fxProduct, fxModel, 2051, Cases::Valuation(), Cases::Settings("AADET"));
    const auto fxJit = Script::MCSimulation<Number_>(fxProduct, fxModel, 2051, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_GT(fxRef.aggregated_, 0.0);
    Check(fxJit, fxRef, 2051);
}

TEST(ScriptJitTest, TestHybridLocalVolSurfaceCompilesAllKnotVegasToJit) {
    const Script::ScriptProductData_ product("lv_asian", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
                                             {"99", "a = FIX(EQ[A])", "pay PAYS MAX(0.5 * (a + FIX(EQ[A])) - K, 0)"});
    // Include an exact interior spot knot (100.0) and exact left-boundary knot (60.0).
    for (const double spot : {100.0, 60.0}) {
        const auto model = MakeHybridLocalVolModel(spot);
        const auto ref = Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), Cases::Settings("AADET"));
        const auto jit = Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), Cases::Settings("JIT"));
        ASSERT_EQ(ref.risks_.size(), 21U);
        Check(jit, ref, 2051);
    }
    const auto shifted = MakeHybridLocalVolModel(103.5, 0.015);
    const auto rebound = Script::MCSimulation<Number_>(product, shifted, 2051, Cases::Valuation(), Cases::Settings("JIT"));
    if (Script::JitAvailable())
        ASSERT_TRUE(rebound.aad_.cacheHit_);
    Check(rebound, Script::MCSimulation<Number_>(product, shifted, 2051, Cases::Valuation(), Cases::Settings("AADET")), 2051);
}

namespace {
    Handle_<Dal::GSRSLVModelData_> MakeSlvModelData() {
        Dal::Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.03;
        proj(0, 2) = -0.30;
        const Handle_<Dal::GSRCurveData_> curve(
            new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
        Dal::MultiFactorGSRVolSettings_ mv;
        mv.factorNames_ = {"R0"};
        mv.gKnotDates_ = {TODAY};
        mv.hKnotDates_ = {TODAY};
        mv.gValues_ = Dal::Matrix_<>(1, 1, 0.015);
        mv.hValues_ = Dal::Matrix_<>(1, 1, 1.0);
        mv.correlations_ = Dal::Matrix_<>(1, 1, 1.0);
        const Handle_<Dal::MultiFactorGSRModelData_> gaussian(
            new Dal::MultiFactorGSRModelData_("g", curve, Handle_<Dal::MultiFactorGSRVolData_>(new Dal::MultiFactorGSRVolData_("v", mv))));
        Dal::Matrix_<> lev(5, 3);
        const double vals[5][3] = {{1.25, 1.20, 1.18}, {1.10, 1.08, 1.06}, {1.00, 1.00, 1.00}, {0.92, 0.94, 0.95}, {0.85, 0.88, 0.90}};
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 3; ++j)
                lev(i, j) = vals[i][j];
        const Handle_<Dal::GSRLeverageData_> leverage(
            new Dal::GSRLeverageData_("lev", {-0.04, -0.02, 0.0, 0.02, 0.04}, {0.0, 180.0 / 365.0, 1.0}, lev));
        Dal::GSRSLVSettings_ slvSettings;
        slvSettings.kappa_ = 1.2;
        slvSettings.volOfVol_ = 0.35;
        slvSettings.varianceCorrelations_ = {-0.25};
        slvSettings.maxStep_ = 0.125;
        return Handle_<Dal::GSRSLVModelData_>(new Dal::GSRSLVModelData_("slv", gaussian, leverage, slvSettings));
    }

    Handle_<ModelData_> MakeHybridLocalVolGsrModel(const Dal::Vector_<>& spots, const Dal::Vector_<>& times, double maxStep) {
        Dal::Matrix_<> vols(spots.size(), times.size());
        for (int i = 0; i < vols.Rows(); ++i) {
            const double m = std::log(spots[static_cast<size_t>(i)] / 100.0);
            for (int j = 0; j < vols.Cols(); ++j)
                vols(i, j) = std::max(0.08, 0.22 - 0.10 * m + 0.04 * m * m + 0.01 * times[static_cast<size_t>(j)]);
        }
        const Handle_<Dal::LocalVolSurfaceData_> surf(new Dal::LocalVolSurfaceData_("lv_gsr", spots, times, vols));
        Dal::Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.032;
        proj(0, 2) = -0.32;
        const Handle_<Dal::GSRCurveData_> curve(
            new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
        const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("vol", {TODAY, TODAY.AddDays(180)}, {0.014, 0.016}, {TODAY}, {1.0}));
        Dal::HybridSettings_ h;
        h.domesticCurrency_ = "USD";
        h.components_ = {
            Handle_<Dal::HybridComponentData_>(new Dal::HybridGSRRateData_("rate", {"R0"}, curve, vol)),
            Handle_<Dal::HybridComponentData_>(new Dal::HybridLocalVolEquityData_("eq", "EQ[LV]", "USD", "W_EQ", 100.0, 0.01, surf, maxStep))};
        h.correlation_ = Dal::AssembleHybridCorrelation("corr", h.components_, {{"W_EQ", "R0", -0.25}});
        return Handle_<ModelData_>(new Dal::HybridModelData_("hybrid_lv_gsr", h));
    }

    Handle_<ModelData_> MakeSkewedLocalVolLogDfModel(const Dal::Vector_<>& spots, const Dal::Vector_<>& times, double maxStep) {
        Dal::Matrix_<> vols(spots.size(), times.size());
        for (int i = 0; i < vols.Rows(); ++i) {
            const double m = std::log(spots[static_cast<size_t>(i)] / 100.0);
            for (int j = 0; j < vols.Cols(); ++j)
                vols(i, j) = std::max(0.08, 0.22 - 0.10 * m + 0.04 * m * m + 0.015 * times[static_cast<size_t>(j)]);
        }
        const Handle_<Dal::LocalVolSurfaceData_> surf(new Dal::LocalVolSurfaceData_("skew_lv_ldf", spots, times, vols));
        const Dal::Vector_<Handle_<Dal::HybridComponentData_>> components{
            Handle_<Dal::HybridComponentData_>(
                new Dal::HybridLogDfRateData_("usd", "USD", {0.0, 0.5, 1.0, 2.0, 3.0, 5.0}, {0.0, -0.015, -0.032, -0.070, -0.112, -0.200})),
            Handle_<Dal::HybridComponentData_>(new Dal::HybridLocalVolEquityData_("eq", "EQ[UOC]", "USD", "W_EQ", 100.0, 0.01, surf, maxStep))};
        const Handle_<Dal::HybridCorrelationData_> corr(new Dal::HybridConstantCorrelationData_("corr", {"W_EQ"}, Dal::Matrix_<>(1, 1, 1.0)));
        return Handle_<ModelData_>(new Dal::HybridModelData_("skew_lv_logdf", "USD", components, corr));
    }
} // namespace

TEST(ScriptJitTest, TestHybridGsrAndSlvCompileToJit) {
    const Script::ScriptProductData_ product(
        "hybrid_gsr", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"100", "c = 100 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - 0.025, 0) pay PAYS c ON 2025-01-01",
         "pay PAYS MAX(FIX(EQ[A]) - K, 0) + 100 * MAX(FIX(IR[USD,SWAP,2Y]) - 0.03, 0)"});
    for (const size_t factors : {size_t{1}, size_t{2}}) {
        auto settings = Cases::Settings("JIT");
        settings.useBb_ = true;
        auto refSettings = Cases::Settings("AADET");
        refSettings.useBb_ = true;
        const auto model = MakeHybridGsrEqModel(factors);
        const auto ref = Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), refSettings);
        const auto jit = Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), settings);
        ASSERT_GT(ref.aggregated_, 0.0);
        Check(jit, ref, 2051);
        const auto moved = MakeHybridGsrEqModel(factors, 1.15);
        const auto rebound = Script::MCSimulation<Number_>(product, moved, 2051, Cases::Valuation(), settings);
        if (Script::JitAvailable())
            ASSERT_TRUE(rebound.aad_.cacheHit_);
        Check(rebound, Script::MCSimulation<Number_>(product, moved, 2051, Cases::Valuation(), refSettings), 2051);
    }

    const auto slvData = MakeSlvModelData();
    Dal::HybridSettings_ slvHybrid;
    slvHybrid.domesticCurrency_ = "USD";
    slvHybrid.components_ = {Handle_<Dal::HybridComponentData_>(new Dal::HybridGSRSLVRateData_("rate", "VOL", "BRIDGE", slvData)),
                             Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("eq", "EQ[A]", "USD", "EQ", 100.0, 0.2, 0.01))};
    slvHybrid.correlation_ = Dal::AssembleHybridCorrelation("corr", slvHybrid.components_, {{"EQ", "R0", -0.2}});
    const Handle_<ModelData_> slvModel(new Dal::HybridModelData_("hybrid_slv", slvHybrid));
    const Script::ScriptProductData_ slvProduct(
        "slv_hybrid_call", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"c = 100 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - 0.025, 0)",
         "pay PAYS c + MAX(FIX(EQ[A]) - 100, 0) + 100 * MAX(FIX(IR[USD,SWAP,2Y]) - 0.03, 0)"});
    const auto slvRef = Script::MCSimulation<Number_>(slvProduct, slvModel, 1027, Cases::Valuation(), Cases::Settings("AADET"));
    const auto slvJit = Script::MCSimulation<Number_>(slvProduct, slvModel, 1027, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_GT(slvRef.aggregated_, 0.0);
    Check(slvJit, slvRef, 1027);

    const Handle_<ModelData_> standaloneSlv(slvData);
    const Script::ScriptProductData_ standaloneProduct(
        "slv_standalone", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"pay PAYS 100 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - 0.025, 0)", "pay PAYS 100 * MAX(FIX(IR[USD,SWAP,2Y]) - 0.03, 0)"});
    const auto saRef = Script::MCSimulation<Number_>(standaloneProduct, standaloneSlv, 1027, Cases::Valuation(), Cases::Settings("AADET"));
    const auto saJit = Script::MCSimulation<Number_>(standaloneProduct, standaloneSlv, 1027, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_GT(saRef.aggregated_, 0.0);
    Check(saJit, saRef, 1027);
}

TEST(ScriptJitTest, TestMultivariateAndMultiModelLsmcCompileToJit) {
    // 1. CorrelatedBS 2-feature Bermudan with validation + RetrainedBump.
    {
        Dal::Matrix_<> corr(2, 2, 0.4);
        corr(0, 0) = corr(1, 1) = 1.0;
        const Handle_<ModelData_> model(
            new Dal::CorrelatedBSModelData_("cbs2", {"EQ[A]", "EQ[B]"}, {100.0, 98.0}, {0.22, 0.26}, {0.01, 0.015}, 0.035, corr));
        Script::ScriptProductSettings_ ps;
        ps.regressionFeatures_ = {"EQ[A]", "EQ[B]"};
        const Script::ScriptProductData_ product(
            "berm_cbs2", {Cell_("K"), Cell_(TODAY.AddDays(120)), Cell_(TODAY.AddDays(240)), Cell_(TODAY.AddDays(365))},
            {"102", "EXERCISE MAX(K - 0.5 * (FIX(EQ[A]) + FIX(EQ[B])), 0)", "EXERCISE MAX(K - 0.5 * (FIX(EQ[A]) + FIX(EQ[B])), 0)",
             "pay PAYS MAX(K - 0.5 * (FIX(EQ[A]) + FIX(EQ[B])), 0)"},
            ps);
        auto run = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.lsmcBasisDegree_ = 2;
            s.lsmcTrainingPaths_ = 2048;
            s.lsmcValidationPaths_ = 512;
            s.lsmcPolicyRiskMode_ = "RetrainedBump";
            return Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), s);
        };
        const auto ref = run("AADET");
        const auto jit = run("JIT");
        ASSERT_GT(ref.aggregated_, 0.0);
        ASSERT_EQ(jit.aad_.engine_, Script::JitAvailable() ? "JIT" : "AADET") << jit.aad_.fallback_.c_str();
        if (Script::JitAvailable())
            ASSERT_TRUE(jit.aad_.fallback_.empty());
        ASSERT_NEAR(jit.aggregated_ / 2051.0, ref.aggregated_ / 2051.0, 1e-9);
        for (size_t i = 0; i < ref.risks_.size(); ++i)
            ASSERT_NEAR(jit.risks_[i], ref.risks_[i], 1e-7) << ref.names_[i].c_str();
    }

    // 2. 3-feature VAR[...] path-dependent Bermudan.
    {
        Script::ScriptProductSettings_ ps;
        ps.regressionFeatures_ = {"VAR[s]", "VAR[avg]", "VAR[peak]"};
        const Script::ScriptProductData_ product(
            "berm_var3", {Cell_("K"), Cell_(TODAY.AddDays(120)), Cell_(TODAY.AddDays(240)), Cell_(TODAY.AddDays(365))},
            {"103", "s = SPOT() avg = s peak = s EXERCISE MAX(K - avg, 0)",
             "s = SPOT() avg = 0.5 * (avg + s) peak = MAX(peak, s) EXERCISE MAX(K - avg, 0)",
             "s = SPOT() avg = (2 * avg + s) / 3 pay PAYS MAX(K - avg, 0)"},
            ps);
        auto run = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.lsmcBasisDegree_ = 2;
            s.lsmcTrainingPaths_ = 2048;
            return Script::MCSimulation<Number_>(product, Cases::Model("call"), 2051, Cases::Valuation(), s);
        };
        const auto ref = run("AADET");
        const auto jit = run("JIT");
        ASSERT_GT(ref.aggregated_, 0.0);
        Check(jit, ref, 2051);
    }

    // 3. GSR Bermudan swaption (stochastic numeraire + IR regressor + delayed coupon).
    {
        Dal::Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.032;
        proj(0, 2) = -0.32;
        const Handle_<Dal::GSRCurveData_> curve(
            new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
        const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("vol", {TODAY, TODAY.AddDays(180)}, {0.014, 0.016}, {TODAY}, {1.0}));
        const Handle_<ModelData_> model(new Dal::GSRModelData_("gsr_berm", curve, vol));
        Script::ScriptProductSettings_ ps;
        ps.regressionFeatures_ = {"IR[USD,SWAP,5Y]"};
        const Script::ScriptProductData_ product(
            "gsr_berm_swaption", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365)), Cell_(TODAY.AddDays(545))},
            {"0.03", "pay PAYS 0.25 ON 2025-01-01 EXERCISE 100 * MAX(FIX(IR[USD,SWAP,5Y]) - K, 0)",
             "EXERCISE 100 * MAX(FIX(IR[USD,SWAP,5Y]) - K, 0)", "pay PAYS 100 * MAX(FIX(IR[USD,SWAP,5Y]) - K, 0)"},
            ps);
        auto run = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.lsmcBasisDegree_ = 2;
            s.lsmcTrainingPaths_ = 2048;
            return Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), s);
        };
        const auto ref = run("AADET");
        const auto jit = run("JIT");
        ASSERT_GT(ref.aggregated_, 0.0);
        Check(jit, ref, 2051);
    }

    // 4. Hybrid LocalVol Bermudan put with RetrainedBump.
    {
        const auto model = MakeHybridLocalVolModel(100.0, 0.0, 1.0 / 12.0);
        const Script::ScriptProductData_ product(
            "hybrid_lv_berm", {Cell_("K"), Cell_(TODAY.AddDays(120)), Cell_(TODAY.AddDays(240)), Cell_(TODAY.AddDays(365))},
            {"102", "EXERCISE MAX(K - FIX(EQ[A]), 0)", "EXERCISE MAX(K - FIX(EQ[A]), 0)", "pay PAYS MAX(K - FIX(EQ[A]), 0)"});
        auto run = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.lsmcBasisDegree_ = 2;
            s.lsmcTrainingPaths_ = 2048;
            s.lsmcPolicyRiskMode_ = "RetrainedBump";
            return Script::MCSimulation<Number_>(product, model, 2051, Cases::Valuation(), s);
        };
        const auto ref = run("AADET");
        const auto jit = run("JIT");
        ASSERT_GT(ref.aggregated_, 0.0);
        ASSERT_EQ(jit.aad_.engine_, Script::JitAvailable() ? "JIT" : "AADET") << jit.aad_.fallback_.c_str();
        if (Script::JitAvailable())
            ASSERT_TRUE(jit.aad_.fallback_.empty());
        ASSERT_NEAR(jit.aggregated_ / 2051.0, ref.aggregated_ / 2051.0, 1e-9);
        for (size_t i = 0; i < ref.risks_.size(); ++i)
            ASSERT_NEAR(jit.risks_[i], ref.risks_[i], 1e-7) << ref.names_[i].c_str();
    }
}

namespace {
    Script::Detail::PortfolioBatchOutput_
    PortfolioPayoff(const Script::Detail::PreparedPortfolio_& portfolio, size_t trade, double weight) {
        const auto& prepared = portfolio.Trades()[trade];
        auto coord = Script::ScriptRiskOutputAxis(prepared.Product())[prepared.PayOffIdx()];
        coord.id_ = "trade:" + String_(std::to_string(trade)) + ":" + coord.id_;
        return {trade, std::move(coord), weight};
    }

    void CheckWeightedPortfolioParity(const Script::Detail::PortfolioWeightedBatchResult_& jitW,
                                      const Script::Detail::PortfolioWeightedBatchResult_& refW,
                                      size_t paths) {
        ASSERT_NEAR(jitW.weightedSum_ / paths, refW.weightedSum_ / paths, 1e-9);
        ASSERT_EQ(jitW.componentSums_.size(), refW.componentSums_.size());
        for (size_t i = 0; i < refW.componentSums_.size(); ++i)
            ASSERT_NEAR(jitW.componentSums_[i] / paths, refW.componentSums_[i] / paths, 1e-9);
        ASSERT_EQ(jitW.modelGradientSums_.size(), refW.modelGradientSums_.size());
        for (size_t i = 0; i < refW.modelGradientSums_.size(); ++i)
            ASSERT_NEAR(jitW.modelGradientSums_[i] / paths, refW.modelGradientSums_[i] / paths, 1e-8);
        ASSERT_EQ(jitW.constantGradientSums_.size(), refW.constantGradientSums_.size());
        for (size_t t = 0; t < refW.constantGradientSums_.size(); ++t)
            for (size_t c = 0; c < refW.constantGradientSums_[t].size(); ++c)
                ASSERT_NEAR(jitW.constantGradientSums_[t][c] / paths, refW.constantGradientSums_[t][c] / paths, 1e-8);
    }

    void CheckJacobianPortfolioParity(const Script::Detail::PortfolioJacobianBatchResult_& jitJ,
                                      const Script::Detail::PortfolioJacobianBatchResult_& refJ,
                                      const Dal::Vector_<double>& weightedComponents,
                                      size_t paths,
                                      size_t width) {
        ASSERT_EQ(jitJ.componentSums_, weightedComponents);
        ASSERT_EQ(jitJ.modelGradientSums_.Rows(), static_cast<int>(width));
        ASSERT_EQ(jitJ.modelGradientSums_.Cols(), refJ.modelGradientSums_.Cols());
        for (int r = 0; r < static_cast<int>(width); ++r) {
            for (int c = 0; c < refJ.modelGradientSums_.Cols(); ++c)
                ASSERT_NEAR(jitJ.modelGradientSums_(r, c) / paths, refJ.modelGradientSums_(r, c) / paths, 1e-8);
            for (size_t t = 0; t < refJ.constantGradientSums_.size(); ++t)
                for (int c = 0; c < refJ.constantGradientSums_[t].Cols(); ++c)
                    ASSERT_NEAR(jitJ.constantGradientSums_[t](r, c) / paths, refJ.constantGradientSums_[t](r, c) / paths, 1e-8);
        }
    }

    void CheckPortfolioJitParity(const Handle_<Script::ScriptPortfolioData_>& data,
                                 const Dal::Vector_<double>& weights,
                                 size_t paths,
                                 size_t width) {
        auto prep = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.usePassiveConstants_ = false;
            return Script::Detail::PrepareScriptPortfolio(data, static_cast<int>(paths), Cases::Valuation(), s);
        };
        const auto refPort = prep("AADET");
        const auto jitPort = prep("JIT");
        Dal::Vector_<Script::Detail::PortfolioBatchOutput_> refOut, jitOut;
        for (size_t i = 0; i < weights.size(); ++i) {
            refOut.push_back(PortfolioPayoff(refPort, i, weights[i]));
            jitOut.push_back(PortfolioPayoff(jitPort, i, weights[i]));
        }
        const Script::PathBatch_ batch{0, paths};
        const auto refW = Script::Detail::EvaluatePortfolioWeightedBatch(refPort, 0, batch, refOut);
        const auto jitW = Script::Detail::EvaluatePortfolioWeightedBatch(jitPort, 0, batch, jitOut);
        ASSERT_NO_FATAL_FAILURE(CheckWeightedPortfolioParity(jitW, refW, paths));
        const auto refJ = Script::Detail::EvaluatePortfolioJacobianBatch(refPort, 0, batch, refOut, width);
        const auto jitJ = Script::Detail::EvaluatePortfolioJacobianBatch(jitPort, 0, batch, jitOut, width);
        ASSERT_NO_FATAL_FAILURE(CheckJacobianPortfolioParity(jitJ, refJ, jitW.componentSums_, paths, width));
        ASSERT_EQ(refW.aad_.Backend(), "AADET");
        ASSERT_TRUE(refJ.aad_.fallback_.empty());
        if (Script::JitAvailable()) {
            ASSERT_TRUE(jitW.aad_.WholePath()) << jitW.aad_.fallback_.c_str();
            ASSERT_TRUE(jitJ.aad_.WholePath()) << jitJ.aad_.fallback_.c_str();
            ASSERT_GT(jitJ.aad_.workspaceBytesPerWorker_, jitW.aad_.workspaceBytesPerWorker_);
            ASSERT_EQ(jitJ.aad_.isa_, jitW.aad_.isa_);
            ASSERT_TRUE(jitJ.aad_.cacheHit_);
        }
    }
} // namespace

TEST(ScriptJitTest, TestPortfolioSharesIdenticalJacobianRows) {
    const auto model = Cases::Model("call");
    Dal::Vector_<Script::PortfolioTrade_> trades;
    for (const auto* name : {"one", "two", "three"}) {
        const Handle_<Script::ScriptProductData_> product(
            new Script::ScriptProductData_(name, {Cell_(TODAY.AddDays(365))}, {"pay PAYS MAX(SPOT() - 100, 0)"}));
        trades.push_back({name, product, model});
    }
    const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("identical", trades));
    ASSERT_NO_FATAL_FAILURE(CheckPortfolioJitParity(data, {1., -1., 0.5}, 517, 3));
    if (!Script::JitAvailable())
        return;
    const auto portfolio = Script::Detail::PrepareScriptPortfolio(data, 517, Cases::Valuation(), Cases::Settings("JIT"));
    const Dal::Vector_<Script::Detail::PortfolioBatchOutput_> outputs{PortfolioPayoff(portfolio, 0, 1.), PortfolioPayoff(portfolio, 1, -1.),
                                                                      PortfolioPayoff(portfolio, 2, 0.5)};
    const auto weighted = Script::Detail::EvaluatePortfolioWeightedBatch(portfolio, 0, {0, 517}, outputs);
    const auto jacobian = Script::Detail::EvaluatePortfolioJacobianBatch(portfolio, 0, {0, 517}, outputs, 3);
    const size_t oneRow = weighted.modelGradientSums_.size() * sizeof(double) * jacobian.aad_.lanes_;
    ASSERT_EQ(jacobian.aad_.workspaceBytesPerWorker_, weighted.aad_.workspaceBytesPerWorker_ + oneRow);

    trades[1].product_ =
        Handle_<Script::ScriptProductData_>(new Script::ScriptProductData_("put", {Cell_(TODAY.AddDays(365))}, {"pay PAYS MAX(100 - SPOT(), 0)"}));
    const Handle_<Script::ScriptPortfolioData_> mixed(new Script::ScriptPortfolioData_("mixed", trades));
    ASSERT_NO_FATAL_FAILURE(CheckPortfolioJitParity(mixed, {1., -1., 0.5}, 517, 3));
}

TEST(ScriptJitTest, TestPortfolioWeightedAndJacobianJitMatchAadet) {
    // 1. Multi-trade BS Asian/Call/Put portfolio.
    {
        const Handle_<ModelData_> bs(new BSModelData_("bs", 100.0, 0.22, 0.035, 0.01));
        Dal::Vector_<Script::PortfolioTrade_> trades;
        for (int t = 0; t < 4; ++t) {
            const Dal::Vector_<Cell_> dates{Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))};
            const Dal::Vector_<String_> scripts{String_(std::to_string(95.0 + 3.0 * t)), "a = SPOT()",
                                                t % 2 == 0 ? "pay PAYS MAX(0.5 * (a + SPOT()) - K, 0)" : "pay PAYS MAX(K - 0.5 * (a + SPOT()), 0)"};
            const Handle_<Script::ScriptProductData_> prd(new Script::ScriptProductData_("", dates, scripts));
            trades.push_back({"BS" + String_(std::to_string(t)), prd, bs});
        }
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("p_bs", trades));
        ASSERT_NO_FATAL_FAILURE(CheckPortfolioJitParity(data, {1.5, -0.5, 2.0, -1.0}, 515, 5));
    }

    // 2. Multi-trade Hybrid LocalVol portfolio.
    {
        const auto lv = MakeHybridLocalVolModel(100.0, 0.0, 1.0 / 12.0);
        Dal::Vector_<Script::PortfolioTrade_> trades;
        for (int t = 0; t < 3; ++t) {
            const Dal::Vector_<Cell_> dates{Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))};
            const Dal::Vector_<String_> scripts{String_(std::to_string(96.0 + 4.0 * t)), "a = FIX(EQ[A])",
                                                "pay PAYS MAX(0.5 * (a + FIX(EQ[A])) - K, 0)"};
            const Handle_<Script::ScriptProductData_> prd(new Script::ScriptProductData_("", dates, scripts));
            trades.push_back({"LV" + String_(std::to_string(t)), prd, lv});
        }
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("p_lv", trades));
        ASSERT_NO_FATAL_FAILURE(CheckPortfolioJitParity(data, {1.0, -2.0, 0.5}, 515, 3));
    }

    // 3. Multi-trade GSR portfolio.
    {
        Dal::Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.032;
        proj(0, 2) = -0.32;
        const Handle_<Dal::GSRCurveData_> curve(
            new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
        const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("vol", {TODAY, TODAY.AddDays(180)}, {0.014, 0.016}, {TODAY}, {1.0}));
        const Handle_<ModelData_> gsr(new Dal::GSRModelData_("gsr_p", curve, vol));
        Dal::Vector_<Script::PortfolioTrade_> trades;
        for (int t = 0; t < 3; ++t) {
            const Dal::Vector_<Cell_> dates{Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))};
            const Dal::Vector_<String_> scripts{String_(std::to_string(0.025 + 0.005 * t)),
                                                "pay PAYS 100 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)",
                                                "pay PAYS 100 * MAX(FIX(IR[USD,SWAP,2Y]) - K, 0)"};
            const Handle_<Script::ScriptProductData_> prd(new Script::ScriptProductData_("", dates, scripts));
            trades.push_back({"GSR" + String_(std::to_string(t)), prd, gsr});
        }
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("p_gsr", trades));
        ASSERT_NO_FATAL_FAILURE(CheckPortfolioJitParity(data, {1.0, 0.5, -1.0}, 515, 4));
    }
}

namespace {
    void CheckLongPathJitMatchesAadet(const Script::ScriptProductData_& product,
                                      const Handle_<ModelData_>& model,
                                      size_t maxCodeBytes,
                                      int paths = 515) {
        auto sRef = Cases::Settings("AADET");
        auto sJit = Cases::Settings("JIT");
        sRef.usePassiveConstants_ = false;
        sJit.usePassiveConstants_ = false;
        const auto ref = Script::MCSimulation<Dal::AAD::Number_>(product, model, paths, Cases::Valuation(), sRef);
        const auto jit = Script::MCSimulation<Dal::AAD::Number_>(product, model, paths, Cases::Valuation(), sJit);
        ASSERT_EQ(jit.aad_.engine_, String_("JIT"));
        ASSERT_TRUE(jit.aad_.fallback_.empty()) << jit.aad_.fallback_;
        ASSERT_LT(jit.aad_.codeBytes_, maxCodeBytes);
        ASSERT_NEAR(jit.aggregated_, ref.aggregated_, std::max(1e-7, 1e-9 * std::abs(ref.aggregated_)));
        ASSERT_EQ(jit.risks_.size(), ref.risks_.size());
        for (size_t i = 0; i < ref.risks_.size(); ++i)
            ASSERT_NEAR(jit.risks_[i], ref.risks_[i], std::max(1e-7, 1e-8 * std::abs(ref.risks_[i]))) << i;
        const auto cached = Script::MCSimulation<Dal::AAD::Number_>(product, model, paths, Cases::Valuation(), sJit);
        ASSERT_TRUE(cached.aad_.cacheHit_);
        ASSERT_NEAR(cached.aggregated_, jit.aggregated_, 1e-12);
    }

    Script::ScriptProductData_ MakeDailyBarrierProduct(int days) {
        Dal::Vector_<Cell_> dates{Cell_("B"), Cell_("K"), Cell_(TODAY)};
        Dal::Vector_<String_> events{"130.0", "100.0", "alive = 1"};
        for (int d = 1; d <= days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("IF SPOT() >= B:0.5 THEN alive = 0 END");
        }
        events.back() += " pay PAYS alive * MAX(SPOT() - K, 0)";
        return {"daily_barrier", dates, events};
    }

    Script::ScriptProductData_ MakeDailyAsianProduct(int days) {
        Dal::Vector_<Cell_> dates{Cell_("K")};
        Dal::Vector_<String_> events{"100.0"};
        for (int d = 1; d < days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("APPEND(fixings, SPOT())");
        }
        dates.push_back(Cell_(TODAY.AddDays(days)));
        events.push_back("APPEND(fixings, SPOT()) pay PAYS MAX(AVERAGE(fixings) - K, 0)");
        return {"daily_asian", dates, events};
    }

    Script::ScriptProductData_ MakeDailyLookbackProduct(int days) {
        Dal::Vector_<Cell_> dates{Cell_(TODAY)};
        Dal::Vector_<String_> events{"high = SPOT()"};
        for (int d = 1; d < days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("high = MAX(high, SPOT())");
        }
        dates.push_back(Cell_(TODAY.AddDays(days)));
        events.push_back("high = MAX(high, SPOT()) pay PAYS MAX(high - SPOT(), 0)");
        return {"daily_lookback", dates, events};
    }

    Script::ScriptProductData_ MakeDailySnowballProduct(int months, int daysPerMonth) {
        Dal::Vector_<Cell_> dates{Cell_("KO"), Cell_("KI"), Cell_("COUPON"), Cell_("STRIKE"), Cell_(TODAY)};
        Dal::Vector_<String_> events{"103.0", "80.0", "0.12", "100.0", "alive = 1 knockedIn = 0"};
        int day = 0;
        for (int m = 1; m <= months; ++m) {
            for (int k = 1; k < daysPerMonth; ++k) {
                ++day;
                dates.push_back(Cell_(TODAY.AddDays(day)));
                events.push_back("IF SPOT() <= KI:0.5 THEN knockedIn = 1 END");
            }
            ++day;
            dates.push_back(Cell_(TODAY.AddDays(day)));
            const String_ accrual = String_(std::to_string(static_cast<double>(m) / 12.0));
            String_ ev = "IF SPOT() <= KI:0.5 THEN knockedIn = 1 END IF SPOT() >= KO:0.5 THEN pay PAYS alive * (1.0 + COUPON * " + accrual +
                         ") alive = 0 END";
            if (m == months)
                ev += " pay PAYS alive * (1.0 - knockedIn * MAX(STRIKE - SPOT(), 0) / STRIKE)";
            events.push_back(ev);
        }
        return {"daily_snowball", dates, events};
    }
} // namespace

TEST(ScriptJitTest, TestLoopBlockLongPathsExceeding512StepsCompileAndMatchAadet) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const Handle_<ModelData_> bs(new BSModelData_("bs", 100.0, 0.22, 0.03, 0.01));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyBarrierProduct(1000), bs, 32768U));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyAsianProduct(1000), bs, 32768U));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyLookbackProduct(1000), bs, 32768U));
    const size_t snowballMaxCode = Dal::AAD::Jit::ActiveIsa() == Dal::AAD::Jit::Isa_::AVX512 ? 81920U : 65536U;
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailySnowballProduct(36, 21), bs, snowballMaxCode));

    // 2-asset 600-day CorrelatedBS basket Asian (1200 normals).
    Dal::Matrix_<> corr(2, 2, 0.4);
    corr(0, 0) = corr(1, 1) = 1.0;
    const Handle_<ModelData_> cbs(
        new Dal::CorrelatedBSModelData_("pair", {"EQ[A]", "EQ[B]"}, {100.0, 95.0}, {0.20, 0.26}, {0.01, 0.02}, 0.03, corr));
    Dal::Vector_<Cell_> dates{Cell_("K")};
    Dal::Vector_<String_> events{"97.0"};
    for (int d = 1; d < 600; ++d) {
        dates.push_back(Cell_(TODAY.AddDays(d)));
        events.push_back("APPEND(avg, 0.5 * (FIX(EQ[A]) + FIX(EQ[B])))");
    }
    dates.push_back(Cell_(TODAY.AddDays(600)));
    events.push_back("APPEND(avg, 0.5 * (FIX(EQ[A]) + FIX(EQ[B]))) pay PAYS MAX(AVERAGE(avg) - K, 0)");
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet({"basket_asian_600", dates, events}, cbs, 32768U));
}

namespace {
    Script::ScriptProductData_ MakeInlineBarrierProduct(int days, double barrier, double strike, double width) {
        Dal::Vector_<Cell_> dates{Cell_(TODAY)};
        Dal::Vector_<String_> events{"alive = 1"};
        const String_ check = "IF SPOT() >= " + String_(std::to_string(barrier)) + ":" + String_(std::to_string(width)) + " THEN alive = 0 END";
        for (int d = 1; d <= days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back(check);
        }
        events.back() += " pay PAYS alive * MAX(SPOT() - " + String_(std::to_string(strike)) + ", 0)";
        return {"inline_barrier", dates, events};
    }

    void CheckCacheHitMatchesAadet(const Script::ScriptProductData_& product,
                                   const Handle_<ModelData_>& model,
                                   bool expectHit,
                                   size_t paths = 515) {
        const auto ref = Script::MCSimulation<Number_>(product, model, paths, Cases::Valuation(), Cases::Settings("AADET"));
        const auto jit = Script::MCSimulation<Number_>(product, model, paths, Cases::Valuation(), Cases::Settings("JIT"));
        ASSERT_NO_FATAL_FAILURE(Check(jit, ref, paths));
        if (expectHit)
            ASSERT_TRUE(jit.aad_.cacheHit_);
    }
} // namespace

TEST(ScriptJitTest, TestCrossTradeStrikeBarrierCouponParameterizationHitsCache) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const Handle_<ModelData_> bs(new BSModelData_("bs_param", 100.0, 0.22, 0.03, 0.01));

    // 1. Inline strike & notional sweep on European call (including notional == 1.0).
    const std::array<std::pair<double, double>, 5> calls{{{85.0, 1.5}, {95.0, 2.0}, {100.0, 1.0}, {105.0, 0.75}, {115.0, 3.25}}};
    for (size_t i = 0; i < calls.size(); ++i) {
        const String_ ev = "pay PAYS " + String_(std::to_string(calls[i].second)) + " * MAX(SPOT() - " +
                           String_(std::to_string(calls[i].first)) + ", 0)";
        const Script::ScriptProductData_ prd("call_param", {Cell_(TODAY.AddDays(365))}, {ev});
        ASSERT_NO_FATAL_FAILURE(CheckCacheHitMatchesAadet(prd, bs, i > 0));
    }

    // 2. Unrolled (20D) and looped (260D LoopBlock) barrier sweep with varying barrier, strike, and smoothing width.
    const std::array<std::array<double, 3>, 4> barriers{{{125.0, 95.0, 0.5}, {135.0, 100.0, 0.25}, {140.0, 105.0, 1.0}, {130.0, 90.0, 0.4}}};
    for (const int days : {20, 260}) {
        for (size_t i = 0; i < barriers.size(); ++i) {
            const auto prd = MakeInlineBarrierProduct(days, barriers[i][0], barriers[i][1], barriers[i][2]);
            ASSERT_NO_FATAL_FAILURE(CheckCacheHitMatchesAadet(prd, bs, i > 0));
        }
    }

    // 3. GSR cap/floor sweep across strikes & notionals.
    const auto gsr = Cases::Model("cap");
    const std::array<std::pair<double, double>, 3> caps{{{0.020, 100.0}, {0.030, 250.0}, {0.045, 50.0}}};
    for (size_t i = 0; i < caps.size(); ++i) {
        const String_ ev = "pay PAYS " + String_(std::to_string(caps[i].second)) + " * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - " +
                           String_(std::to_string(caps[i].first)) + ", 0)";
        const Script::ScriptProductData_ prd("cap_param", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))}, {ev, ev});
        ASSERT_NO_FATAL_FAILURE(CheckCacheHitMatchesAadet(prd, gsr, i > 0));
    }
}

TEST(ScriptJitTest, TestPrimalDoubleSimulationMatchesTreeEvaluatorAcrossSharpBranchesAndModels) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto checkParity = [](const Script::ScriptProductData_& product, const Handle_<ModelData_>& model, int paths = 1027) {
        Script::MonteCarloSettings_ treeSettings;
        treeSettings.compiled_ = false;
        Script::MonteCarloSettings_ compiledSettings;
        compiledSettings.compiled_ = true;
        const auto ref = Script::MCSimulation<double>(product, model, paths, Cases::Valuation(), treeSettings);
        const auto jit = Script::MCSimulation<double>(product, model, paths, Cases::Valuation(), compiledSettings);
        ASSERT_NEAR(jit.aggregated_, ref.aggregated_, std::max(1e-9, 1e-11 * std::abs(ref.aggregated_)));
    };

    const Handle_<ModelData_> bs(new BSModelData_("bs", 100.0, 0.22, 0.03, 0.01));
    // Sharp 156W up-and-out call (hits looped forward-only JIT with sharp If + SupEqual).
    const Date_ maturity3Y(TODAY.AddDays(3 * 365));
    const Script::ScriptProductData_ sharpUoc(
        "sharp_uoc_156w",
        {Cell_("STRIKE"), Cell_("BARRIER"), Cell_(TODAY),
         Cell_("START: " + Dal::Date::ToString(TODAY) + " END: " + Dal::Date::ToString(maturity3Y) + " FREQ: 1W"), Cell_(maturity3Y)},
        {"110.0", "145.0", "alive = 1", "IF SPOT() >= BARRIER THEN alive = 0 END", "pay PAYS alive * MAX(SPOT() - STRIKE, 0.0)"});
    ASSERT_NO_FATAL_FAILURE(checkParity(sharpUoc, bs));

    // Sharp IfElse + And/Or/Not + Equal/Sup + ConstVar.
    const Script::ScriptProductData_ sharpLogic(
        "sharp_logic", {Cell_("LOW"), Cell_("HIGH"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"90.0", "120.0", "IF (SPOT() > LOW AND SPOT() != HIGH) OR SPOT() = LOW THEN tag = 2 ELSE tag = 1 END",
         "pay PAYS tag * MAX(SPOT() - 100.0, 0.0)"});
    ASSERT_NO_FATAL_FAILURE(checkParity(sharpLogic, bs));

    // 2-asset CorrelatedBS basket Asian.
    Dal::Matrix_<> corr(2, 2, 0.35);
    corr(0, 0) = corr(1, 1) = 1.0;
    const Handle_<ModelData_> cbs(
        new Dal::CorrelatedBSModelData_("pair", {"EQ[A]", "EQ[B]"}, {100.0, 95.0}, {0.20, 0.26}, {0.01, 0.02}, 0.03, corr));
    Dal::Vector_<Cell_> dates{Cell_("K")};
    Dal::Vector_<String_> events{"97.0"};
    for (int d = 1; d <= 12; ++d) {
        dates.push_back(Cell_(TODAY.AddDays(d * 30)));
        events.push_back(d < 12 ? String_("APPEND(avg, 0.5 * (FIX(EQ[A]) + FIX(EQ[B])))")
                                : String_("APPEND(avg, 0.5 * (FIX(EQ[A]) + FIX(EQ[B]))) pay PAYS MAX(AVERAGE(avg) - K, 0.0)"));
    }
    ASSERT_NO_FATAL_FAILURE(checkParity({"sharp_basket_asian", dates, events}, cbs));

    // Guarded untaken branch division-by-zero falls back cleanly without throwing.
    const Script::ScriptProductData_ guardedBranch(
        "guarded_branch", {Cell_(TODAY.AddDays(365))}, {"x = 0.0 IF SPOT() < 0.0 THEN y = 1.0 / x ELSE y = MAX(SPOT() - 100.0, 0.0) END pay PAYS y"});
    ASSERT_NO_FATAL_FAILURE(checkParity(guardedBranch, bs, 257));
}

namespace {
    Handle_<ModelData_> ConstantSpot(double spot = 100.0) { return Handle_<ModelData_>(new BSModelData_("bs", spot, 0.0)); }

    void CheckHardAppend(const Script::ScriptProductData_& product,
                         const Handle_<ModelData_>& model,
                         size_t paths,
                         double expected,
                         bool supported = true,
                         double absError = 0.0) {
        SCOPED_TRACE(::testing::Message() << product.Name().c_str() << " paths=" << paths << " expected=" << expected);
        const auto check = [&](const char* mode, const Script::SimResults_& result) {
            SCOPED_TRACE(mode);
            const double price = result.aggregated_ / paths;
            ASSERT_TRUE(std::isfinite(price));
            ASSERT_NEAR(price, expected, absError);
        };
        const auto valuation = Cases::Valuation();
        Script::MonteCarloSettings_ tree, stream, jit;
        tree.compiled_ = false;
        stream.aadEngine_ = "AADET";
        jit.aadEngine_ = "JIT";
        auto metadata = Dal::CreateModel<double>(model);
        const auto prepared = Script::PrepareScript(product, metadata.get(), valuation, jit);
        Script::SimResults_ direct(Dal::Vector_<String_>{});
        const bool usedJit = Script::Detail::TryDoubleScalarJit(prepared, *metadata, model.get(), &prepared.CompiledProgram(false), paths, jit.rsg_,
                                                                jit.useBb_, Script::Detail::ScalarSimulationObjective_{}, &direct);
        ASSERT_EQ(usedJit, supported && Script::JitAvailable());
        if (usedJit)
            check("direct", direct);
        check("prepared", Script::MCSimulation<double>(prepared, model, paths));
        check("default", Script::MCSimulation<double>(product, model, paths, valuation));
        check("tree", Script::MCSimulation<double>(product, model, paths, valuation, tree));
        check("AADET", Script::MCSimulation<double>(product, model, paths, valuation, stream));
    }
} // namespace

TEST(ScriptJitTest, TestHardBranchAppendMixedLanesAndTail) {
    const Script::ScriptProductData_ product("mixed", {Cell_(TODAY.AddDays(365))},
                                             {"IF SPOT() > 100 THEN APPEND(v, SPOT()) ELSE APPEND(v, 2 * SPOT()) END pay PAYS SUM(v)"});
    auto rng = Script::CreateRNG("sobol", 1, false);
    rng->SkipNormalTo(0);
    Dal::Vector_<> normal(1);
    double sum = 0.0;
    for (size_t path = 1; path <= 257; ++path) {
        rng->FillNormal(&normal);
        const double spot = 100.0 * std::exp(0.04 - 0.055 - 0.5 * 0.24 * 0.24 + 0.24 * normal[0]);
        if (path <= 4)
            ASSERT_EQ(spot > 100.0, path == 2);
        sum += spot > 100.0 ? spot : 2.0 * spot;
        if (path == 4 || path == 257)
            CheckHardAppend(product, Cases::Model("call"), path, std::exp(-0.04) * sum / path, true, 1e-10);
    }
}

TEST(ScriptJitTest, TestHardBranchAppendNestedVectors) {
    const Script::ScriptProductData_ product("nested", {Cell_(TODAY.AddDays(1))},
                                             {"APPEND(v, 4) IF SPOT() > 90 THEN APPEND(v, 5) "
                                              "IF SPOT() > 110 THEN APPEND(v, 7) ELSE APPEND(v, 2) END APPEND(w, SUM(v)) "
                                              "ELSE APPEND(w, -1) APPEND(v, 0) APPEND(v, 1) END pay PAYS 100 * SUM(v) + SUM(w)"});
    CheckHardAppend(product, ConstantSpot(120.0), 5, 1616.0);
    CheckHardAppend(product, ConstantSpot(), 5, 1111.0);
    CheckHardAppend(product, ConstantSpot(80.0), 5, 499.0);
}

TEST(ScriptJitTest, TestHardBranchAppendPreservesOrder) {
    // At 2^54, adding 1 or 2 before cancelling the prefix would round it away.
    const Script::ScriptProductData_ product("order", {Cell_("K"), Cell_(TODAY.AddDays(1))},
                                             {"18014398509481984", "APPEND(v, K) IF SPOT() > 90 THEN APPEND(v, -K) APPEND(v, 1) "
                                                                   "ELSE APPEND(v, -K) APPEND(v, 2) END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(), 5, 1.0);
    CheckHardAppend(product, ConstantSpot(80.0), 5, 2.0);
}

TEST(ScriptJitTest, TestHardBranchAppendAcrossEvents) {
    const String_ branch = "IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(v, 2) END";
    const auto model = ConstantSpot();
    const Cell_ first(TODAY.AddDays(1));
    CheckHardAppend({"single", {first}, {branch + " pay PAYS SUM(v)"}}, model, 5, 7.0);
    const Script::ScriptProductData_ repeated("repeated", {first, Cell_(TODAY.AddDays(2)), Cell_(TODAY.AddDays(3)), Cell_(TODAY.AddDays(6))},
                                              {branch, branch, branch, "pay PAYS SUM(v)"});
    CheckHardAppend(repeated, model, 9, 21.0);
    const auto aad = Script::MCSimulation<Number_>(repeated, model, 9, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_DOUBLE_EQ(aad.aggregated_ / 9, 21.0);
    if (Script::JitAvailable())
        ASSERT_TRUE(aad.aad_.WholePath()) << aad.aad_.fallback_.c_str();
    Check(aad, Script::MCSimulation<Number_>(repeated, model, 9, Cases::Valuation(), Cases::Settings("AADET")), 9);
}

TEST(ScriptJitTest, TestHardBranchAppendLoopFitsJitGraph) {
    const Script::ScriptProductData_ product("loop", {Cell_(TODAY.AddDays(1))},
                                             {"FOR(i, 0, 256) IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(v, 2) END END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(), 5, 1792.0);
}

TEST(ScriptJitTest, TestHardBranchAppendDistinctPredicates) {
    const Script::ScriptProductData_ product("predicates", {Cell_(TODAY.AddDays(1))},
                                             {"IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
                                              "IF 90 > SPOT() THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
                                              "IF SPOT() > 110 THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
                                              "IF SPOT() > SPOT() THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
                                              "IF SPOT() >= SPOT() THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(), 5, 7.0 + 2.0 + 2.0 + 2.0 + 7.0);
}

TEST(ScriptJitTest, TestHardBranchAppendDistinctValues) {
    const Script::ScriptProductData_ product("values", {Cell_(TODAY.AddDays(1))},
                                             {"IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
                                              "IF SPOT() > 90 THEN APPEND(v, 13) ELSE APPEND(v, 2) END "
                                              "IF SPOT() > 90 THEN APPEND(v, 13) ELSE APPEND(v, 3) END "
                                              "IF SPOT() > 90 THEN APPEND(v, 3) ELSE APPEND(v, 13) END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(), 5, 7.0 + 13.0 + 13.0 + 3.0);
    CheckHardAppend(product, ConstantSpot(80.0), 5, 2.0 + 2.0 + 3.0 + 13.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRebindsRepeatedLiterals) {
    const auto repeated = [](const String_& branch) {
        return Script::ScriptProductData_("rebind", {Cell_(TODAY.AddDays(1))}, {"FOR(i, 0, 3) " + branch + " END pay PAYS SUM(v)"});
    };
    const auto first = repeated("IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(v, 2) END");
    const auto second = repeated("IF SPOT() > 110 THEN APPEND(v, 13) ELSE APPEND(v, 3) END");
    CheckHardAppend(first, ConstantSpot(), 5, 21.0);
    CheckHardAppend(second, ConstantSpot(), 5, 9.0);
    CheckHardAppend(second, ConstantSpot(120.0), 5, 39.0);
    CheckHardAppend(first, ConstantSpot(), 5, 21.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRoundedSpotBarrier) {
    const auto check = [](const String_& level, double barrier) {
        const Script::ScriptProductData_ product("spot_barrier", {Cell_("K"), Cell_(TODAY.AddDays(1))},
                                                 {level, "IF SPOT() >= K THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
                                                         "IF SPOT() > " + level + " THEN APPEND(v, 13) ELSE APPEND(v, 3) END pay PAYS SUM(v)"});
        // A rounded exp(log(spot)) can land on either side of the original spot.
        for (double spot : {std::nextafter(barrier, 0.0), barrier, std::nextafter(barrier, 2.0 * barrier)}) {
            SCOPED_TRACE(::testing::Message() << "barrier=" << level.c_str() << " spot=" << spot);
            const double price = std::exp(std::log(spot));
            CheckHardAppend(product, ConstantSpot(spot), 5, (price >= barrier ? 7.0 : 2.0) + (price > barrier ? 13.0 : 3.0));
        }
    };
    check("100", 100.0);
    check("150", 150.0);
    check("0.9", 0.9);
    check("1", 1.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRoundingSingle) {
    // 10 * 0.1 rounds to 1. Fusing the comparison subtraction leaves a positive residual.
    const Script::ScriptProductData_ product("single_rounding", {Cell_(TODAY.AddDays(1))},
                                             {"x = (SPOT() + 9) * 0.1 IF x > 1 THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(1.0), 5, 2.0);
}

TEST(ScriptJitTest, TestHardBranchAppendPowerRounding) {
    const auto model = ConstantSpot(1.0);
    const auto check = [&](const String_& condition, double expected, bool twice = false) {
        SCOPED_TRACE(::testing::Message() << condition.c_str() << " twice=" << twice);
        String_ branch = "IF " + condition + " THEN APPEND(v, 7) ELSE APPEND(v, 2) END";
        if (twice)
            branch = "FOR(i, 0, 2) " + branch + " END";
        const String_ event = "x = SPOT() * 0.3 " + branch + " pay PAYS SUM(v)";
        CheckHardAppend({"power", {Cell_(TODAY.AddDays(1))}, {event}}, model, 5, expected);
    };
    // pow(0.3, 3) rounds one double below 0.027. Repeated products and exp(3 * log(0.3)) straddle it.
    check("x ^ 3 = 0.027", 2.0);
    check("x ^ 3 = 0.027", 4.0, true);
    check("x ^ 3 = x * x * x", 2.0);
    for (const String_& power : {String_("x ^ 3"), String_("x ^ (SPOT() + 2)")}) {
        check(power + " = 0.026999999999999996", 7.0);
        check(power + " > 0.026999999999999996", 2.0);
        check(power + " < 0.026999999999999996", 2.0);
        check(power + " > 0.026999999999999993", 7.0);
        check(power + " < 0.027", 7.0);
    }
}

TEST(ScriptJitTest, TestHardBranchAppendPowerLoopRounding) {
    const auto check = [](const String_& step, const String_& condition, double expected) {
        SCOPED_TRACE(::testing::Message() << step.c_str() << " then " << condition.c_str());
        Cases::ProductEvents_ events;
        for (int d = 1; d <= 64; ++d)
            events.Add(d, step);
        events.Add(65, "IF " + condition + " THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)");
        CheckHardAppend({"power_loop", events.dates_, events.events_}, ConstantSpot(1.0), 5, expected);
    };
    check("x = (SPOT() * 0.3) ^ 3", "x = 0.027", 2.0);
    check("x = (SPOT() * 0.3) ^ 3", "x = 0.026999999999999996", 7.0);
    check("x = SPOT() * 0.3", "x ^ 3 = 0.027", 2.0);
    check("x = SPOT() * 0.3 IF x ^ (SPOT() + 2) < 0.026999999999999996 THEN hit = 1 ELSE hit = 0 END", "hit > 0", 2.0);
}

namespace {
    void CheckSharedPowerBody(const String_& step, const String_& first, const String_& second, double expected) {
        SCOPED_TRACE(::testing::Message() << step.c_str() << " with " << first.c_str() << " then " << second.c_str());
        Cases::ProductEvents_ events;
        for (int d = 1; d <= 32; ++d)
            events.Add(d, step);
        events.Add(33, "IF " + first + " THEN APPEND(v, 7) ELSE APPEND(v, 2) END");
        for (int d = 34; d <= 65; ++d)
            events.Add(d, step);
        events.Add(66, "IF " + second + " THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)");
        CheckHardAppend({"power_shared", events.dates_, events.events_}, ConstantSpot(1.0), 5, expected);
    }
} // namespace

TEST(ScriptJitTest, TestHardBranchAppendPowerSharedBody) {
    const String_ step = "x = (SPOT() * 0.3) ^ 3 y = (SPOT() * 0.3) ^ (SPOT() + 2)";
    CheckSharedPowerBody(step, "x = 0.027", "y < 0.026999999999999996", 4.0);
    CheckSharedPowerBody(step, "x = 0.026999999999999996", "y = 0.026999999999999996", 14.0);
}

TEST(ScriptJitTest, TestHardBranchAppendPowerOuterRounding) {
    const auto model = ConstantSpot(1.0);
    const auto check = [&](const String_& function, const String_& factor, const String_& ulp) {
        const String_ reference = function + "(" + factor + " ^ 3)";
        for (const String_& exponent : {String_("3"), String_("(SPOT() + 2)")}) {
            const String_ prefix = "x = SPOT() * " + factor + " IF " + function + "(x ^ " + exponent + ")";
            const auto price = [&](const String_& branch, double expected) {
                const String_ event = prefix + branch;
                SCOPED_TRACE(event.c_str());
                CheckHardAppend({"power_outer", {Cell_(TODAY.AddDays(1))}, {event}}, model, 5, expected);
            };
            const String_ append = " THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)";
            price(" < " + reference + append, 2.0);
            price(" < " + reference + " THEN a = 7 ELSE a = 2 END pay PAYS a", 2.0);
            price(" = " + reference + append, 7.0);
            price(" > " + reference + " - " + ulp + append, 7.0);
            price(" < " + reference + " + " + ulp + append, 7.0);
        }
    };
    // The magnitudes of the two references lie in [1, 2) and [1/16, 1/8), respectively.
    check("EXP", "0.71", "2 ^ (-52)");
    check("LOG", "0.96", "2 ^ (-56)");
}

TEST(ScriptJitTest, TestHardBranchAppendDualPackRounding) {
    // The model spot and the two outer functions make this path eligible for dual-pack execution.
    const Script::ScriptProductData_ product(
        "dual_pack", {Cell_(TODAY.AddDays(1))},
        {"IF EXP((SPOT() * 0.71) ^ 3) < EXP(0.71 ^ 3) THEN APPEND(v, 7) ELSE APPEND(v, 2) END "
         "IF LOG((SPOT() * 0.96) ^ (SPOT() + 2)) < LOG(0.96 ^ 3) THEN APPEND(v, 13) ELSE APPEND(v, 3) END pay PAYS SUM(v)"});
    const auto model = ConstantSpot(1.0);
    for (const size_t paths : {5U, 8U, 17U})
        CheckHardAppend(product, model, paths, 5.0);
}

TEST(ScriptJitTest, TestHardBranchAppendPowerOuterSharedBody) {
    CheckSharedPowerBody("x = EXP((SPOT() * 0.71) ^ 3) y = EXP((SPOT() * 0.71) ^ (SPOT() + 2))",
                         "x < EXP(0.71 ^ 3)", "y < EXP(0.71 ^ 3)", 4.0);
    CheckSharedPowerBody("x = LOG((SPOT() * 0.96) ^ 3) y = LOG((SPOT() * 0.96) ^ (SPOT() + 2))",
                         "x < LOG(0.96 ^ 3)", "y < LOG(0.96 ^ 3)", 4.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRoundingThroughFunctions) {
    // Two ulps at 100 keep the rounded product strictly below or above 10 on either side.
    const double step = 2.0 * (std::nextafter(100.0, 101.0) - 100.0);
    const auto check = [&](const String_& condition) {
        SCOPED_TRACE(condition.c_str());
        const Script::ScriptProductData_ product("function_rounding", {Cell_(TODAY.AddDays(1))},
                                                 {"IF " + condition + " THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)"});
        CheckHardAppend(product, ConstantSpot(1.0), 5, 2.0);
        CheckHardAppend(product, ConstantSpot(1.0 - step), 5, 2.0);
        CheckHardAppend(product, ConstantSpot(1.0 + step), 5, 7.0);
    };
    check("EXP((SPOT() + 99) * 0.1 - 10) > 1");
    check("LOG((SPOT() + 99) * 0.1 - 9) > 0");
    check("EXP((SPOT() + 99) / 10 - 10) > 1");
}

TEST(ScriptJitTest, TestHardBranchAppendRoundingRepeated) {
    const auto model = ConstantSpot(1.0);
    const auto check = [&](const String_& expression, const String_& condition, double expected) {
        SCOPED_TRACE(::testing::Message() << expression.c_str() << " with " << condition.c_str());
        const String_ event = "x = " + expression + " FOR(i, 0, 2) IF " + condition + " THEN APPEND(v, 7) ELSE APPEND(v, 2) END END pay PAYS SUM(v)";
        CheckHardAppend({"repeated_rounding", {Cell_(TODAY.AddDays(1))}, {event}}, model, 5, expected);
    };
    check("(SPOT() + 9) * 0.1", "x > 1", 4.0);
    check("(SPOT() + 9) * 0.1", "x = 1", 14.0);
    check("(SPOT() + 9) * 0.1", "1 >= x", 14.0);
    check("(SPOT() + 9) * 0.1 + 0", "x > 1", 4.0);
    check("(SPOT() + 9) / 10", "x > 1", 4.0);
    // Multiplying by a rounded reciprocal can already change the quotient by one ulp.
    check("(SPOT() + 2) / 10", "x = 0.3", 14.0);
    check("(SPOT() + 2) * 0.1", "x > 0.3", 14.0);
    check("EXP((SPOT() + 99) * 0.1 - 10)", "x > 1", 4.0);
    // Scale the difference so the one-ulp distinction survives both functions.
    check("LOG(EXP(((SPOT() + 2) / 10 - 0.3) * 16))", "x > 0", 4.0);
    check("LOG(EXP(((SPOT() + 2) * 0.1 - 0.3) * 16))", "x > 0", 14.0);
}

TEST(ScriptJitTest, TestHardBranchAppendLoopRoundingOutput) {
    const auto model = ConstantSpot(1.0);
    const String_ gap = "(SPOT() + 99) * 0.1 - 10";
    const String_ nested = "LOG(EXP(" + gap + "))";
    const String_ branch = "IF x > y THEN APPEND(v, 7) ELSE APPEND(v, 2) END";
    const auto check = [&](int days, const String_& x, const String_& y, const String_& append, double expected) {
        SCOPED_TRACE(::testing::Message() << days << " days, x=" << x.c_str() << ", y=" << y.c_str());
        Cases::ProductEvents_ events;
        for (int d = 1; d < days; ++d)
            events.Add(d, "x = " + x);
        events.Add(days, "y = " + y + " " + append + " pay PAYS SUM(v)");
        CheckHardAppend({"loop_output", events.dates_, events.events_}, model, 5, expected);
    };
    // The same expression is evaluated inline on the final date and in a loop only above 64 dates.
    check(64, gap, gap, branch, 2.0);
    check(65, gap, gap, branch, 2.0);
    check(65, "(SPOT() + 109) * 0.1 - 10", gap, branch, 7.0);
    check(65, gap, gap, branch, 2.0);
    check(65, nested, nested, branch, 2.0);
    check(65, gap, gap, "FOR(i, 0, 2) " + branch + " END", 4.0);
}

TEST(ScriptJitTest, TestHardBranchAppendLoopRoundingInputs) {
    const auto check = [](const String_& initial, const String_& step) {
        SCOPED_TRACE(initial.c_str());
        Cases::ProductEvents_ events;
        events.Add(1, "hit = 0 " + initial);
        for (int d = 2; d <= 65; ++d)
            events.Add(d, step);
        events.Add(66, "IF hit > 0 THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)");
        CheckHardAppend({"loop_inputs", events.dates_, events.events_}, ConstantSpot(1.0), 5, 2.0);
    };
    // Only the first iteration reads the initial x. Later iterations must also see rounded carry values.
    check("x = (SPOT() + 99) * 0.1 - 10", "IF x > 0 THEN hit = 1 END x = SPOT() - 1");
    check("x = (SPOT() + 2) / 10", "IF x > 0.3 THEN hit = 1 END x = SPOT() - 1");
    check("x = SPOT() - 1", "IF x > 0 THEN hit = 1 END x = (SPOT() + 99) * 0.1 - 10");
    check("x = SPOT() - 1 lag = x", "IF lag > 0 THEN hit = 1 END lag = x x = (SPOT() + 99) * 0.1 - 10");
}

TEST(ScriptJitTest, TestHardBranchAppendLoopRoundingSharedBody) {
    Cases::ProductEvents_ events;
    const String_ step = "x = (SPOT() + 99) * 0.1 - 10 y = (SPOT() + 9) * 0.1 - 1";
    for (int d = 1; d <= 32; ++d)
        events.Add(d, step);
    events.Add(33, "IF x > 0 THEN APPEND(v, 7) ELSE APPEND(v, 2) END");
    for (int d = 34; d <= 65; ++d)
        events.Add(d, step);
    events.Add(66, "IF y > 0 THEN APPEND(v, 7) ELSE APPEND(v, 2) END pay PAYS SUM(v)");
    CheckHardAppend({"shared_body", events.dates_, events.events_}, ConstantSpot(1.0), 5, 4.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRoundingScalarBranches) {
    const Script::ScriptProductData_ product("scalar_rounding", {Cell_(TODAY.AddDays(1))},
                                             {"APPEND(v, 1) x = (SPOT() + 9) * 0.1 IF x > 1 THEN a = 7 ELSE a = 2 END "
                                              "IF x > 1 THEN b = 7 ELSE b = 2 END pay PAYS SUM(v) + a + b"});
    CheckHardAppend(product, ConstantSpot(1.0), 5, 5.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRepeatedExpressionFitsJitGraph) {
    // Four fresh slots per iteration (subtract, compare, select, add) would exhaust the graph.
    const Script::ScriptProductData_ product("repeated_expression", {Cell_(TODAY.AddDays(1))},
                                             {"FOR(i, 0, 8192) IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(v, 2) END END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(), 5, 8192.0 * 7.0);
}

TEST(ScriptJitTest, TestHardBranchAppendRepeatedOperandsAtGraphLimit) {
    // A fresh add and select per entry used to exhaust the graph at 5,457 pairs.
    for (const int pairs : {5456, 5457}) {
        SCOPED_TRACE(pairs);
        const String_ loop = "FOR(i, 0, " + String_(std::to_string(pairs)) + ") ";
        const String_ event = "IF SPOT() > 1.5 THEN " + loop + "APPEND(v, SPOT()+SPOT()) APPEND(v, SPOT()+SPOT()) END ELSE " +
                              loop + "APPEND(v, 2) APPEND(v, 2) END END pay PAYS SUM(v)";
        const Script::ScriptProductData_ product("repeated_operands", {Cell_(TODAY.AddDays(1))}, {event});
        CheckHardAppend(product, ConstantSpot(1.0), 257, 4.0 * pairs);
        CheckHardAppend(product, ConstantSpot(2.0), 257, 8.0 * pairs);
    }
}

TEST(ScriptJitTest, TestHardBranchAppendDistinctOperandsExceedGraphLimit) {
    // Each addition reads a different x. Its result, the branch selection and the ordered sum need distinct slots.
    const Script::ScriptProductData_ product("distinct_operands", {Cell_(TODAY.AddDays(1))},
                                             {"x = 0 IF SPOT() > 1.5 THEN FOR(i, 0, 6000) "
                                              "x = x + SPOT() APPEND(v, x) x = x + SPOT() APPEND(v, x) END ELSE "
                                              "FOR(i, 0, 6000) APPEND(v, 2) APPEND(v, 2) END END pay PAYS SUM(v)"});
    CheckHardAppend(product, ConstantSpot(1.0), 257, 24000.0, false);
    CheckHardAppend(product, ConstantSpot(2.0), 257, 12000.0 * 12001.0, false);

    // Each caller can also execute another request's replay chunks while waiting for its own price.
    Script::MonteCarloSettings_ jit;
    jit.aadEngine_ = "JIT";
    std::array<std::future<double>, 4> prices;
    for (size_t i = 0; i < prices.size(); ++i)
        prices[i] = std::async(std::launch::async, [&, i] {
            return Script::MCSimulation<double>(product, ConstantSpot(i % 2 ? 2.0 : 1.0), 257, Cases::Valuation(), jit).aggregated_ / 257;
        });
    for (size_t i = 0; i < prices.size(); ++i)
        ASSERT_EQ(prices[i].get(), i % 2 ? 12000.0 * 12001.0 : 24000.0);
}

TEST(ScriptJitTest, TestHardBranchAppendUnequalLengthsFallBack) {
    const Cell_ date(TODAY.AddDays(1));
    const Script::ScriptProductData_ oneSided("one_sided", {date}, {"APPEND(v, 4) IF SPOT() > 90 THEN APPEND(v, 7) END pay PAYS AVERAGE(v)"});
    CheckHardAppend(oneSided, ConstantSpot(), 5, 5.5, true);
    CheckHardAppend(oneSided, ConstantSpot(80.0), 5, 4.0, true);
    const Script::ScriptProductData_ different("different_vectors", {date},
                                               {"IF SPOT() > 90 THEN APPEND(v, 7) ELSE APPEND(w, 2) END pay PAYS 100 * SUM(v) + SUM(w)"});
    CheckHardAppend(different, ConstantSpot(), 5, 700.0, true);
    CheckHardAppend(different, ConstantSpot(80.0), 5, 2.0, true);
    const Script::ScriptProductData_ indexed("indexed_unequal", {date},
                                             {"APPEND(v, 4) IF SPOT() > 90 THEN APPEND(v, 7) END pay PAYS v[0] + SUM(v)"});
    CheckHardAppend(indexed, ConstantSpot(), 5, 15.0, false);
    CheckHardAppend(indexed, ConstantSpot(80.0), 5, 8.0, false);
}

namespace {
    void CheckSecondOrderJitMatchesAadet(const Script::ScriptProductData_& product,
                                         const Handle_<ModelData_>& model,
                                         const Dal::Vector_<String_>& secondOrderInputs,
                                         double smooth,
                                         size_t nPaths,
                                         bool full = false) {
        Script::MonteCarloSettings_ jitSettings;
        jitSettings.aadEngine_ = "JIT";
        jitSettings.smooth_ = smooth;
        jitSettings.secondOrderInputs_ = secondOrderInputs;
        jitSettings.fullHessian_ = full;

        Script::MonteCarloSettings_ aadetSettings = jitSettings;
        aadetSettings.aadEngine_ = "AADET";

        const auto jit = Script::MCSimulation<Dal::AAD::Number_>(product, model, nPaths, Cases::Valuation(), jitSettings);
        const auto ref = Script::MCSimulation<Dal::AAD::Number_>(product, model, nPaths, Cases::Valuation(), aadetSettings);
        ASSERT_EQ(jit.aad_.engine_, "JIT");
        ASSERT_TRUE(jit.aad_.fallback_.empty()) << jit.aad_.fallback_;
        ASSERT_GT(jit.aad_.codeBytes_, 0U);
        ASSERT_NEAR(jit.aggregated_, ref.aggregated_, std::max(1e-9, 1e-10 * std::abs(ref.aggregated_)));
        ASSERT_EQ(jit.risks_.size(), ref.risks_.size());
        for (size_t i = 0; i < jit.risks_.size(); ++i)
            ASSERT_NEAR(jit.risks_[i], ref.risks_[i], std::max(1e-9, 1e-10 * std::abs(ref.risks_[i]))) << i;
        ASSERT_EQ(jit.secondOrderRisks_.size(), ref.secondOrderRisks_.size());
        for (size_t d = 0; d < jit.secondOrderRisks_.size(); ++d)
            ASSERT_NEAR(jit.secondOrderRisks_[d], ref.secondOrderRisks_[d],
                        std::max(1e-8, 1e-9 * std::abs(ref.secondOrderRisks_[d])))
                << secondOrderInputs[d];
        if (full)
            for (const auto& x : secondOrderInputs)
                for (const auto& y : secondOrderInputs)
                    ASSERT_NEAR(jit.Hessian(x, y), ref.Hessian(x, y), std::max(1e-8, 1e-9 * std::abs(ref.Hessian(x, y)))) << x << " " << y;
    }
} // namespace

TEST(ScriptJitTest, TestCheckpointedLoopReplaysUnevenBlocksAndTail) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto product = MakeDailyBarrierProduct(251);
    auto settings = Cases::Settings("JIT");
    const auto model = Cases::Model("call");
    const auto dense = Script::MCSimulation<Number_>(product, model, 1027, Cases::Valuation(), settings);
    settings.jitCheckpoint_ = true;
    const auto sparse = Script::MCSimulation<Number_>(product, model, 1027, Cases::Valuation(), settings);
    settings.aadEngine_ = "AADET";
    const auto ref = Script::MCSimulation<Number_>(product, model, 1027, Cases::Valuation(), settings);
    ASSERT_NO_FATAL_FAILURE(Check(sparse, ref, 1027));
    ASSERT_TRUE(dense.aad_.WholePath());
    ASSERT_LT(sparse.aad_.workspaceBytesPerWorker_, dense.aad_.workspaceBytesPerWorker_ / 2);
}

TEST(ScriptJitTest, TestFullHessianRespectsAxesAndCrossGreeks) {
    const Script::ScriptProductData_ product("cross", {Cell_("K"), Cell_(TODAY.AddDays(365))}, {"3.0", "pay PAYS K * SPOT() * SPOT()"});
    auto settings = Cases::Settings("AADET");
    settings.secondOrderInputs_ = {"K", "spot", "vol"};
    const auto model = Cases::Model("call");
    const auto diagonal = Script::MCSimulation<Number_>(product, model, 515, Cases::Valuation(), settings);
    ASSERT_THROW(static_cast<void>(diagonal.Hessian("K", "spot")), Dal::Exception_);
    settings.fullHessian_ = true;
    const auto reference = Script::MCSimulation<Number_>(product, model, 515, Cases::Valuation(), settings);
    settings.aadEngine_ = "JIT";
    const auto jit = Script::MCSimulation<Number_>(product, model, 515, Cases::Valuation(), settings);
    ASSERT_EQ(jit.aad_.WholePath(), Script::JitAvailable()) << jit.aad_.fallback_;
    ASSERT_NEAR(jit.Hessian("spot", "K"), jit["spot"] / 3.0, 1e-8);
    ASSERT_THROW(static_cast<void>(jit.Hessian("spot", "unknown")), Dal::Exception_);
    for (const auto& x : settings.secondOrderInputs_) {
        ASSERT_NEAR(jit.Hessian(x, x), diagonal.SecondOrder(x), 1e-8);
        for (const auto& y : settings.secondOrderInputs_) {
            ASSERT_NEAR(jit.Hessian(x, y), reference.Hessian(x, y), 1e-8);
            ASSERT_NEAR(jit.Hessian(x, y), jit.Hessian(y, x), 1e-8);
        }
    }
}

TEST(ScriptJitTest, TestFullHessianRequiresSelectedAxes) {
    auto settings = Cases::Settings("JIT");
    settings.fullHessian_ = true;
    ASSERT_THROW(Script::ValidateSimulationSettings(settings), Dal::Exception_);
}

TEST(ScriptJitTest, TestAdaptiveJitReusesWarmKernelForSmallRequests) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const Script::ScriptProductData_ product("adaptive", {Cell_(TODAY.AddDays(123))}, {"pay PAYS SPOT() * SPOT() + LOG(SPOT())"});
    const auto run = [&](size_t paths, bool adaptive) {
        auto settings = Cases::Settings("JIT");
        settings.adaptiveJit_ = adaptive;
        return Script::MCSimulation<Number_>(product, Cases::Model("call"), paths, Cases::Valuation(), settings);
    };
    const auto cold = run(3, true);
    ASSERT_FALSE(cold.aad_.WholePath());
    ASSERT_FALSE(cold.aad_.fallback_.empty());
    bool promoted = false;
    for (size_t i = 0; i < 32 && !promoted; ++i)
        promoted = run(128, true).aad_.WholePath();
    ASSERT_TRUE(promoted);
    const auto warm = run(3, true);
    ASSERT_TRUE(warm.aad_.WholePath());
    ASSERT_TRUE(warm.aad_.cacheHit_);
    ASSERT_NEAR(warm.aggregated_, cold.aggregated_, 1e-8);
    auto settings = Cases::Settings("JIT");
    settings.adaptiveJit_ = true;
    settings.enableAad_ = false;
    const auto passive = [&](size_t paths) {
        return Script::MCSimulation<double>(product, Cases::Model("call"), paths, Cases::Valuation(), settings);
    };
    ASSERT_EQ(passive(3).aad_.fallback_, "Adaptive JIT: small uncached request");
    ASSERT_TRUE(passive(8192).aad_.WholePath());
    ASSERT_TRUE(passive(3).aad_.cacheHit_);
    settings.aadEngine_ = "AADET";
    ASSERT_EQ(passive(3).aad_.Backend(), "DOUBLE");
}

TEST(ScriptJitTest, TestSecondOrderJitMatchesAadetAcrossCallDigitalLoopedUocAndBasket) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const Handle_<ModelData_> bs(new BSModelData_("bs", 100.0, 0.22, 0.03, 0.01));
    const Script::ScriptProductData_ call("call_so", {Cell_("K"), Cell_(TODAY.AddDays(365))}, {"100.0", "pay PAYS MAX(SPOT() - K, 0.0)"});
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(call, bs, {"spot", "vol", "K"}, 0.25, 2051U));

    const Script::ScriptProductData_ digital(
        "digital_so", {Cell_("K"), Cell_(TODAY.AddDays(365))}, {"110.0", "IF SPOT() >= K:2.0 THEN pay PAYS 1.0 ELSE pay PAYS 0.0 END"});
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(digital, bs, {"spot", "K"}, 0.1, 2051U));

    const Date_ mat3y = TODAY.AddDays(3 * 365);
    const Script::ScriptProductData_ uoc156(
        "uoc156_so",
        {Cell_("STRIKE"), Cell_("BARRIER"), Cell_(TODAY),
         Cell_("START: " + Dal::Date::ToString(TODAY) + " END: " + Dal::Date::ToString(mat3y) + " FREQ: 1W"), Cell_(mat3y)},
        {"120.0", "150.0", "alive = 1", "IF SPOT() >= BARRIER:0.1 THEN alive = 0 END",
         "IF SPOT() >= BARRIER:0.1 THEN alive = 0 END pay PAYS alive * MAX(SPOT() - STRIKE, 0.0)"});
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(uoc156, bs, {"spot", "vol"}, 0.1, 1027U));

    Dal::Matrix_<> corr(2, 2, 0.35);
    corr(0, 0) = corr(1, 1) = 1.0;
    const Handle_<ModelData_> cbs(
        new Dal::CorrelatedBSModelData_("pair", {"EQ[A]", "EQ[B]"}, {100.0, 95.0}, {0.20, 0.26}, {0.01, 0.02}, 0.03, corr));
    const Script::ScriptProductData_ basket(
        "basket_so", {Cell_("K"), Cell_(TODAY.AddDays(365))}, {"97.0", "pay PAYS MAX(0.5 * (FIX(EQ[A]) + FIX(EQ[B])) - K, 0.0)"});
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(basket, cbs, {"spot:EQ[A]", "spot:EQ[B]", "K"}, 0.2, 2051U));
}

namespace {
    Handle_<ModelData_> MakeSkewedLocalVolModel(const Dal::Vector_<>& spots,
                                                const Dal::Vector_<>& times,
                                                double spot,
                                                double rate,
                                                double div,
                                                double maxStep,
                                                bool reverseComponentNames = false) {
        Dal::Matrix_<> vols(spots.size(), times.size());
        for (int i = 0; i < vols.Rows(); ++i) {
            const double moneyness = std::log(spots[static_cast<size_t>(i)] / spot);
            for (int j = 0; j < vols.Cols(); ++j) {
                const double t = times[static_cast<size_t>(j)];
                vols(i, j) = std::max(0.08, 0.22 - 0.10 * moneyness + 0.04 * moneyness * moneyness + 0.015 * t);
            }
        }
        const Handle_<Dal::LocalVolSurfaceData_> surface(new Dal::LocalVolSurfaceData_("skew_lv", spots, times, vols));
        const String_ eqName = reverseComponentNames ? String_("z_equity") : String_("equity");
        const String_ rateName = reverseComponentNames ? String_("a_rate") : String_("rate");
        const Dal::Vector_<Handle_<Dal::HybridComponentData_>> components{
            Handle_<Dal::HybridComponentData_>(new Dal::HybridLocalVolEquityData_(eqName, "EQ[UOC]", "USD", "W_EQ", spot, div, surface, maxStep)),
            Handle_<Dal::HybridComponentData_>(new Dal::HybridDeterministicRateData_(rateName, "USD", rate))};
        const Handle_<Dal::HybridCorrelationData_> corr(new Dal::HybridConstantCorrelationData_("corr", {"W_EQ"}, Dal::Matrix_<>(1, 1, 1.0)));
        return Handle_<ModelData_>(new Dal::HybridModelData_("skew_lv_hybrid", "USD", components, corr));
    }
} // namespace

TEST(ScriptJitTest, TestLocalVolHybridLoopedLongPathsCompileAndMatchAadet) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    // Case 1: 156-week UOC on a skewed 31x61 local-vol surface (previously fell back with "JIT graph size limit").
    const auto times61 = Dal::Vector::XRange(0.0, 5.0, 61);
    const auto spots31 = Dal::Vector::XRange(50.0, 200.0, 31);
    const auto uocModel = MakeSkewedLocalVolModel(spots31, times61, 100.0, 0.03, 0.01, 1.0);
    const Date_ maturity3Y(TODAY.AddDays(3 * 365));
    const Script::ScriptProductData_ uocProduct(
        "lv_uoc_156w",
        {Cell_("STRIKE"), Cell_("BARRIER"), Cell_(TODAY),
         Cell_("START: " + Dal::Date::ToString(TODAY) + " END: " + Dal::Date::ToString(maturity3Y) + " FREQ: 1W"), Cell_(maturity3Y)},
        {"110.0", "145.0", "alive = 1", "IF SPOT() >= BARRIER:0.25 THEN alive = 0 END",
         "pay PAYS alive * MAX(SPOT() - STRIKE, 0.0)"});
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(uocProduct, uocModel, 16384U));

    // Case 2: Multi-substep pure-evolution loop (maxStep = 1/52 on a 2Y semi-annual Asian).
    const auto substepModel = MakeSkewedLocalVolModel(spots31, Dal::Vector::XRange(0.0, 3.0, 13), 100.0, 0.04, 0.015, 1.0 / 52.0);
    Dal::Vector_<Cell_> asianDates{Cell_("K")};
    Dal::Vector_<String_> asianEvents{"100.0"};
    for (int m = 1; m <= 4; ++m) {
        asianDates.push_back(Cell_(TODAY.AddDays(m * 182)));
        asianEvents.push_back(m < 4 ? String_("APPEND(obs, FIX(EQ[UOC]))")
                                    : String_("APPEND(obs, FIX(EQ[UOC])) pay PAYS MAX(AVERAGE(obs) - K, 0.0)"));
    }
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet({"lv_substep_asian", asianDates, asianEvents}, substepModel, 16384U));

    // Case 3: Reversed component alphabetical order + single time knot + non-uniform spot knots on 180D daily barrier.
    const Dal::Vector_<> nonUniformSpots{55.0, 75.0, 92.0, 100.0, 112.0, 135.0, 180.0};
    const Dal::Vector_<> singleTime{0.5};
    const auto singleTimeModel = MakeSkewedLocalVolModel(nonUniformSpots, singleTime, 100.0, 0.02, 0.005, 1.0, true);
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyBarrierProduct(180), singleTimeModel, 16384U));

    // Case 4: 156W UOC and multi-substep Asian with HybridLogDfRate_ + 31x61 LocalVol via stepInputs_.
    const auto logDfUocModel = MakeSkewedLocalVolLogDfModel(spots31, times61, 1.0);
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(uocProduct, logDfUocModel, 131072U));
    const auto logDfSubstepModel = MakeSkewedLocalVolLogDfModel(spots31, Dal::Vector::XRange(0.0, 3.0, 13), 1.0 / 52.0);
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet({"lv_logdf_substep_asian", asianDates, asianEvents}, logDfSubstepModel, 131072U));

    // Case 5: 31x61 LocalVol + stochastic GSR rate via RecordScope_::RecordLookup2D (no hinge explosion).
    const auto lvGsrModel = MakeHybridLocalVolGsrModel(spots31, times61, 1.0 / 24.0);
    const Script::ScriptProductData_ lvGsrProduct(
        "lv_gsr_asian", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"100.0", "a = FIX(EQ[LV])", "pay PAYS MAX(0.5 * (a + FIX(EQ[LV])) - K, 0.0) + 50.0 * MAX(FIX(IR[USD,SWAP,2Y]) - 0.03, 0.0)"});
    const auto lvGsrRef = Script::MCSimulation<Number_>(lvGsrProduct, lvGsrModel, 515, Cases::Valuation(), Cases::Settings("AADET"));
    const auto lvGsrJit = Script::MCSimulation<Number_>(lvGsrProduct, lvGsrModel, 515, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_GT(lvGsrRef.aggregated_, 0.0);
    ASSERT_LT(lvGsrJit.aad_.codeBytes_, 262144U);
    Check(lvGsrJit, lvGsrRef, 515);
}

namespace {
    Handle_<Dal::GSRCurveData_> MakeLongGsrCurve() {
        Dal::Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.032;
        proj(0, 2) = -0.32;
        return Handle_<Dal::GSRCurveData_>(
            new Dal::GSRCurveData_("curve_long", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
    }

    Handle_<ModelData_> MakeLongGsr1FModel() {
        const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("vol1", {TODAY, TODAY.AddDays(180)}, {0.014, 0.016}, {TODAY}, {1.0}));
        return Handle_<ModelData_>(new Dal::GSRModelData_("gsr1f_long", MakeLongGsrCurve(), vol));
    }

    Handle_<ModelData_> MakeLongGsr2FModel() {
        Dal::MultiFactorGSRVolSettings_ mv;
        mv.factorNames_ = {"R0", "R1"};
        mv.gKnotDates_ = {TODAY, TODAY.AddDays(180)};
        mv.hKnotDates_ = {TODAY};
        mv.gValues_ = Dal::Matrix_<>(2, 2);
        mv.gValues_(0, 0) = 0.015;
        mv.gValues_(0, 1) = 0.018;
        mv.gValues_(1, 0) = 0.009;
        mv.gValues_(1, 1) = 0.011;
        mv.hValues_ = Dal::Matrix_<>(2, 1);
        mv.hValues_(0, 0) = 1.0;
        mv.hValues_(1, 0) = 0.65;
        mv.correlations_ = Dal::Matrix_<>(2, 2, 0.35);
        mv.correlations_(0, 0) = mv.correlations_(1, 1) = 1.0;
        const Handle_<Dal::MultiFactorGSRVolData_> multiVol(new Dal::MultiFactorGSRVolData_("mv2", mv));
        return Handle_<ModelData_>(new Dal::MultiFactorGSRModelData_("gsr2f_long", MakeLongGsrCurve(), multiVol));
    }

    Handle_<ModelData_> MakeLongGsrSlvModel(double maxStep) {
        Dal::MultiFactorGSRVolSettings_ mv;
        mv.factorNames_ = {"R0"};
        mv.gKnotDates_ = {TODAY};
        mv.hKnotDates_ = {TODAY};
        mv.gValues_ = Dal::Matrix_<>(1, 1, 0.015);
        mv.hValues_ = Dal::Matrix_<>(1, 1, 1.0);
        mv.correlations_ = Dal::Matrix_<>(1, 1, 1.0);
        const Handle_<Dal::MultiFactorGSRVolData_> vol(new Dal::MultiFactorGSRVolData_("v", mv));
        const Handle_<Dal::MultiFactorGSRModelData_> g(new Dal::MultiFactorGSRModelData_("g_slv", MakeLongGsrCurve(), vol));
        Dal::Matrix_<> lev(5, 3);
        const double vals[5][3] = {{1.25, 1.20, 1.18}, {1.10, 1.08, 1.06}, {1.00, 1.00, 1.00}, {0.92, 0.94, 0.95}, {0.85, 0.88, 0.90}};
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 3; ++j)
                lev(i, j) = vals[i][j];
        const Handle_<Dal::GSRLeverageData_> leverage(new Dal::GSRLeverageData_("lev_l", {-0.04, -0.02, 0.0, 0.02, 0.04}, {0.0, 0.5, 1.0}, lev));
        Dal::GSRSLVSettings_ slv;
        slv.kappa_ = 1.2;
        slv.volOfVol_ = 0.35;
        slv.varianceCorrelations_ = {-0.25};
        slv.maxStep_ = maxStep;
        return Handle_<ModelData_>(new Dal::GSRSLVModelData_("slv_long", g, leverage, slv));
    }

    Handle_<ModelData_> MakeLongHybridFxModel() {
        const Handle_<Dal::HybridBSEquityData_> a(new Dal::HybridBSEquityData_("a", "EQ[A]", "EUR", "W2", 100.0, 0.20, 0.01));
        const Handle_<Dal::HybridBSEquityData_> b(new Dal::HybridBSEquityData_("b", "EQ[B]", "EUR", "W1", 80.0, 0.26, 0.02));
        Dal::HybridSettings_ fx;
        fx.domesticCurrency_ = "USD";
        fx.components_ = {Handle_<Dal::HybridComponentData_>(new Dal::HybridFxBasketData_("euro", "USD", "EUR", "W3", 1.15, 0.11, 0.03, {a, b})),
                          Handle_<Dal::HybridComponentData_>(new Dal::HybridDeterministicRateData_("cash", "USD", 0.045)),
                          Handle_<Dal::HybridComponentData_>(new Dal::HybridBSEquityData_("us", "EQ[C]", "USD", "W4", 95.0, 0.18, 0.01))};
        fx.correlation_ =
            Dal::AssembleHybridCorrelation("corr", fx.components_, {{"W1", "W2", 0.5}, {"W1", "W3", -0.25}, {"W2", "W3", 0.3}, {"W3", "W4", -0.15}});
        return Handle_<ModelData_>(new Dal::HybridModelData_("hybrid_fx_long", fx));
    }

    Script::ScriptProductData_ MakeDailyLiborRangeAccrualProduct(int days) {
        Dal::Vector_<Cell_> dates{Cell_("LO"), Cell_(TODAY)};
        Dal::Vector_<String_> events{"0.025", "acc = 0"};
        for (int d = 1; d <= days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("IF FIX(IR[USD,LIBOR_3M_LCH]) >= LO:0.001 THEN acc = acc + 1 END");
        }
        events.back() += " pay PAYS 100.0 * acc / " + String_(std::to_string(days));
        return {"daily_libor_ra", dates, events};
    }

    Script::ScriptProductData_ MakeDailyLiborAvgProduct(int days) {
        Dal::Vector_<Cell_> dates{Cell_("K")};
        Dal::Vector_<String_> events{"0.03"};
        for (int d = 1; d < days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("APPEND(r, FIX(IR[USD,LIBOR_3M_LCH]))");
        }
        dates.push_back(Cell_(TODAY.AddDays(days)));
        events.push_back("APPEND(r, FIX(IR[USD,LIBOR_3M_LCH])) pay PAYS 100.0 * MAX(AVERAGE(r) - K, 0)");
        return {"daily_libor_avg", dates, events};
    }

    Script::ScriptProductData_ MakeDailyHybridIdxBarrierProduct(int days, const String_& idx) {
        Dal::Vector_<Cell_> dates{Cell_("B"), Cell_("K"), Cell_(TODAY)};
        Dal::Vector_<String_> events{"130.0", "100.0", "alive = 1"};
        for (int d = 1; d <= days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("IF FIX(" + idx + ") >= B:0.5 THEN alive = 0 END");
        }
        events.back() += " pay PAYS alive * MAX(FIX(" + idx + ") - K, 0)";
        return {"daily_hybrid_barrier", dates, events};
    }

    Script::ScriptProductData_ MakeDailyFxAsianProduct(int days) {
        Dal::Vector_<Cell_> dates{Cell_("K")};
        Dal::Vector_<String_> events{"95.0"};
        const String_ expr = "0.5 * FIX(EQ[A]) * FIX(FX[EUR/USD]) / 1.15 + 0.25 * FIX(EQ[B]) * FIX(FX[EUR/USD]) / 0.92 + 0.25 * FIX(EQ[C])";
        for (int d = 1; d < days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("APPEND(b, " + expr + ")");
        }
        dates.push_back(Cell_(TODAY.AddDays(days)));
        events.push_back("APPEND(b, " + expr + ") pay PAYS MAX(AVERAGE(b) - K, 0)");
        return {"daily_fx_asian", dates, events};
    }
} // namespace

TEST(ScriptJitTest, TestGsrGsrSlvAndGeneralHybridLoopedLongPathsCompileAndMatchAadet) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    // 1. Standalone 1F & 2F GSR daily-observed LoopBlock paths.
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyLiborRangeAccrualProduct(200), MakeLongGsr1FModel(), 32768U, 259));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyLiborAvgProduct(120), MakeLongGsr2FModel(), 32768U, 259));

    // 2. Standalone GSR-SLV fine-substep and daily-observed LoopBlock paths.
    const Script::ScriptProductData_ quarterlyCap(
        "slv_qcap",
        {Cell_("K"), Cell_(TODAY.AddDays(91)), Cell_(TODAY.AddDays(182)), Cell_(TODAY.AddDays(273)), Cell_(TODAY.AddDays(364))},
        {"0.03", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)",
         "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)"});
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(quarterlyCap, MakeLongGsrSlvModel(1.0 / 200.0), 32768U, 259));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyLiborRangeAccrualProduct(100), MakeLongGsrSlvModel(1.0), 32768U, 259));

    // 3. General HybridModel: BS+GSR, FXBasket+BS+DetRate, and LocalVol+GSR (substep & daily-observed).
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyHybridIdxBarrierProduct(200, "EQ[A]"), MakeHybridGsrEqModel(1), 32768U, 259));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(MakeDailyFxAsianProduct(200), MakeLongHybridFxModel(), 32768U, 259));
    const auto spots15 = Dal::Vector::XRange(50.0, 180.0, 15);
    const auto times13 = Dal::Vector::XRange(0.0, 2.0, 13);
    const Script::ScriptProductData_ lvGsrSubstep(
        "lv_gsr_sub", {Cell_("K"), Cell_(TODAY.AddDays(182)), Cell_(TODAY.AddDays(365))},
        {"100.0", "a = FIX(EQ[LV])", "pay PAYS MAX(0.5 * (a + FIX(EQ[LV])) - K, 0) + 50.0 * MAX(FIX(IR[USD,SWAP,2Y]) - 0.03, 0)"});
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(lvGsrSubstep, MakeHybridLocalVolGsrModel(spots15, times13, 1.0 / 180.0), 32768U, 259));
    ASSERT_NO_FATAL_FAILURE(CheckLongPathJitMatchesAadet(
        MakeDailyHybridIdxBarrierProduct(100, "EQ[LV]"), MakeHybridLocalVolGsrModel(spots15, times13, 1.0), 32768U, 259));
}

namespace {
    bool MatchesTlsRef(double actual, double ref, size_t nPaths) { return std::abs(actual - ref) <= 1e-8 * static_cast<double>(nPaths); }

    bool RunTlsAlternatingIteration(const Script::ScriptProductData_& uocProd,
                                    const Script::ScriptProductData_& callProd,
                                    const Script::ScriptProductData_& basketProd,
                                    const Handle_<ModelData_>& callModel,
                                    const Handle_<ModelData_>& basketModel,
                                    const Script::MonteCarloSettings_& jitCfg,
                                    const Script::MonteCarloSettings_& fwdCfg,
                                    const std::array<double, 5>& refs) {
        const auto uocJit = Script::MCSimulation<Number_>(uocProd, callModel, 2048, Cases::Valuation(), jitCfg);
        const auto callJit = Script::MCSimulation<Number_>(callProd, callModel, 4096, Cases::Valuation(), jitCfg);
        const auto basketJit = Script::MCSimulation<Number_>(basketProd, basketModel, 4096, Cases::Valuation(), jitCfg);
        const auto callFwd = Script::MCSimulation<double>(callProd, callModel, 4096, Cases::Valuation(), fwdCfg);
        const auto uocFwd = Script::MCSimulation<double>(uocProd, callModel, 2048, Cases::Valuation(), fwdCfg);
        return MatchesTlsRef(uocJit.aggregated_, refs[0], 2048) && MatchesTlsRef(callJit.aggregated_, refs[1], 4096) &&
               MatchesTlsRef(basketJit.aggregated_, refs[2], 4096) && MatchesTlsRef(callFwd.aggregated_, refs[3], 4096) &&
               MatchesTlsRef(uocFwd.aggregated_, refs[4], 2048);
    }
} // namespace

TEST(ScriptJitTest, TestTlsWorkspaceReuseAcrossAlternatingSizesAndConcurrentWorkers) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto callProd = Cases::Product("call");
    const auto callModel = Cases::Model("call");
    const auto basketProd = Cases::Product("basket");
    const auto basketModel = Cases::Model("basket");
    const auto uocProd = MakeDailyBarrierProduct(250);
    const auto jitCfg = Cases::Settings("JIT");
    auto fwdCfg = jitCfg;
    fwdCfg.enableAad_ = false;
    auto fwdRefCfg = Cases::Settings("AADET");
    fwdRefCfg.enableAad_ = false;

    const auto shortPath = Script::MCSimulation<double>(MakeDailyBarrierProduct(128), callModel, 257, Cases::Valuation(), fwdCfg);
    const auto longPath = Script::MCSimulation<double>(uocProd, callModel, 257, Cases::Valuation(), fwdCfg);
    ASSERT_TRUE(shortPath.aad_.WholePath());
    ASSERT_TRUE(longPath.aad_.WholePath());
    const size_t extraPackBytes = (250 - 128) * sizeof(double) * longPath.aad_.lanes_;
    ASSERT_LT(longPath.aad_.workspaceBytesPerWorker_, shortPath.aad_.workspaceBytesPerWorker_ + 4 * extraPackBytes);

    const std::array<double, 5> refs{
        Script::MCSimulation<Number_>(uocProd, callModel, 2048, Cases::Valuation(), Cases::Settings("AADET")).aggregated_,
        Script::MCSimulation<Number_>(callProd, callModel, 4096, Cases::Valuation(), Cases::Settings("AADET")).aggregated_,
        Script::MCSimulation<Number_>(basketProd, basketModel, 4096, Cases::Valuation(), Cases::Settings("AADET")).aggregated_,
        Script::MCSimulation<double>(callProd, callModel, 4096, Cases::Valuation(), fwdRefCfg).aggregated_,
        Script::MCSimulation<double>(uocProd, callModel, 2048, Cases::Valuation(), fwdRefCfg).aggregated_,
    };

    std::vector<std::thread> threads;
    std::atomic<bool> ok{true};
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&]() {
            for (int iter = 0; iter < 6; ++iter)
                if (!RunTlsAlternatingIteration(uocProd, callProd, basketProd, callModel, basketModel, jitCfg, fwdCfg, refs))
                    ok.store(false, std::memory_order_relaxed);
        });
    }
    for (auto& th : threads)
        th.join();
    ASSERT_TRUE(ok.load());
}

TEST(ScriptJitTest, TestPrimalLsmcTrainingAndHardReplayJitMatchScalarAcrossBsCbsAndGsr) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto valuation = Cases::Valuation();
    auto checkModel = [&](const Script::ScriptProductData_& product, const Handle_<ModelData_>& model, int degree) {
        Script::MonteCarloSettings_ refCfg;
        refCfg.compiled_ = true;
        refCfg.lsmcBasisDegree_ = degree;
        refCfg.lsmcTrainingPaths_ = 1024;
        refCfg.aadEngine_ = "AADET";
        auto jitCfg = refCfg;
        jitCfg.aadEngine_ = "JIT";
        const auto ref = Script::MCSimulation<double>(product, model, 1024, valuation, refCfg);
        const auto jit = Script::MCSimulation<double>(product, model, 1024, valuation, jitCfg);
        ASSERT_NEAR(jit.aggregated_ / 1024.0, ref.aggregated_ / 1024.0, 1e-11);
    };

    Dal::Vector_<Cell_> bsDates{Cell_("K")};
    Dal::Vector_<String_> bsEvents{"100.0"};
    for (int i = 1; i <= 6; ++i) {
        bsDates.push_back(Cell_(TODAY.AddDays(45 * i)));
        bsEvents.push_back("EXERCISE MAX(K - SPOT(), 0)");
    }
    checkModel({"bs_berm_jit", bsDates, bsEvents}, Cases::Model("call"), 3);

    Dal::Vector_<Cell_> cbsDates{Cell_("K")};
    Dal::Vector_<String_> cbsEvents{"100.0"};
    for (int i = 1; i <= 4; ++i) {
        cbsDates.push_back(Cell_(TODAY.AddDays(60 * i)));
        cbsEvents.push_back("EXERCISE MAX(K - MIN(FIX(EQ[A]), FIX(EQ[B])), 0)");
    }
    Script::ScriptProductSettings_ cbsSettings;
    cbsSettings.regressionFeatures_ = {"EQ[A]", "EQ[B]"};
    Dal::Matrix_<> corr(2, 2, 0.35);
    corr(0, 0) = corr(1, 1) = 1.0;
    const Handle_<ModelData_> cbsModel(
        new Dal::CorrelatedBSModelData_("cbs_lsmc", {"EQ[A]", "EQ[B]"}, {100.0, 100.0}, {0.25, 0.28}, {0.01, 0.01}, 0.03, corr));
    checkModel({"cbs_berm_jit", cbsDates, cbsEvents, cbsSettings}, cbsModel, 2);

    Dal::Vector_<Cell_> gsrDates{Cell_("K")};
    Dal::Vector_<String_> gsrEvents{"0.03"};
    for (int i = 1; i <= 4; ++i) {
        gsrDates.push_back(Cell_(TODAY.AddDays(180 * i)));
        gsrEvents.push_back("EXERCISE MAX(FIX(IR[USD,LIBOR_6M_LCH]) - K, 0)");
    }
    Script::ScriptProductSettings_ gsrSettings;
    gsrSettings.regressionFeatures_ = {"IR[USD,LIBOR_6M_LCH]"};
    const Handle_<Dal::GSRCurveData_> curve(
        new Dal::GSRCurveData_("gsr_lsmc_c", TODAY, "USD", {TODAY, TODAY.AddDays(1825)}, {0.0, -0.15}, {}, Dal::Matrix_<>(0, 0)));
    const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("gsr_lsmc_v", {TODAY}, {0.02}, {TODAY}, {1.0}));
    checkModel({"gsr_berm_jit", gsrDates, gsrEvents, gsrSettings}, Handle_<ModelData_>(new Dal::GSRModelData_("gsr_lsmc", curve, vol)), 3);
}

TEST(ScriptJitTest, TestAadExecutionReportsStructuredJitDiagnostics) {
    const auto callProd = Cases::Product("call");
    const auto callModel = Cases::Model("call");
    const auto aadet = Script::MCSimulation<Number_>(callProd, callModel, 256, Cases::Valuation(), Cases::Settings("AADET"));
    ASSERT_EQ(aadet.aad_.engine_, "AADET");
    ASSERT_TRUE(aadet.aad_.fallback_.empty());
    ASSERT_TRUE(aadet.aad_.isa_.empty());
    ASSERT_EQ(aadet.aad_.lanes_, 0U);
    ASSERT_EQ(aadet.aad_.codeBytes_, 0U);
    ASSERT_EQ(aadet.aad_.forwardSpills_, 0U);
    ASSERT_EQ(aadet.aad_.reverseSpills_, 0U);

    if (!Script::JitAvailable())
        GTEST_SKIP();
    const bool is512 = Dal::AAD::Jit::ActiveIsa() == Dal::AAD::Jit::Isa_::AVX512;
    const String_ expectedIsa = is512 ? "AVX512" : "AVX2";
    const size_t expectedLanes = is512 ? 8U : 4U;

    const auto jitFirst = Script::MCSimulation<Number_>(callProd, callModel, 256, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_EQ(jitFirst.aad_.engine_, "JIT");
    ASSERT_TRUE(jitFirst.aad_.fallback_.empty());
    ASSERT_EQ(jitFirst.aad_.isa_, expectedIsa);
    ASSERT_EQ(jitFirst.aad_.lanes_, expectedLanes);
    ASSERT_GT(jitFirst.aad_.codeBytes_, 0U);
    ASSERT_GT(jitFirst.aad_.workspaceBytesPerWorker_, 0U);

    const auto jitCached = Script::MCSimulation<Number_>(callProd, callModel, 256, Cases::Valuation(), Cases::Settings("JIT"));
    ASSERT_TRUE(jitCached.aad_.cacheHit_);
    ASSERT_EQ(jitCached.aad_.isa_, jitFirst.aad_.isa_);
    ASSERT_EQ(jitCached.aad_.lanes_, jitFirst.aad_.lanes_);
    ASSERT_EQ(jitCached.aad_.codeBytes_, jitFirst.aad_.codeBytes_);
    ASSERT_EQ(jitCached.aad_.forwardSpills_, jitFirst.aad_.forwardSpills_);
    ASSERT_EQ(jitCached.aad_.reverseSpills_, jitFirst.aad_.reverseSpills_);

    auto soAadetSettings = Cases::Settings("AADET");
    soAadetSettings.secondOrderInputs_ = {"spot", "vol"};
    const auto soAadet = Script::MCSimulation<Number_>(callProd, callModel, 256, Cases::Valuation(), soAadetSettings);
    ASSERT_EQ(soAadet.aad_.engine_, "AADET");
    ASSERT_TRUE(soAadet.aad_.fallback_.empty());
    ASSERT_TRUE(soAadet.aad_.isa_.empty());
    ASSERT_EQ(soAadet.aad_.lanes_, 0U);

    auto soSettings = Cases::Settings("JIT");
    soSettings.secondOrderInputs_ = {"spot", "vol"};
    const auto jitSo = Script::MCSimulation<Number_>(callProd, callModel, 256, Cases::Valuation(), soSettings);
    ASSERT_EQ(jitSo.aad_.engine_, "JIT");
    ASSERT_TRUE(jitSo.aad_.fallback_.empty());
    ASSERT_EQ(jitSo.aad_.isa_, expectedIsa);
    ASSERT_EQ(jitSo.aad_.lanes_, expectedLanes);
    ASSERT_GT(jitSo.aad_.codeBytes_, 0U);

    auto fallbackSettings = Cases::Settings("JIT");
    fallbackSettings.compiled_ = false;
    const auto fallback = Script::MCSimulation<Number_>(callProd, callModel, 128, Cases::Valuation(), fallbackSettings);
    ASSERT_EQ(fallback.aad_.Backend(), "JIT_SWEEP");
    ASSERT_FALSE(fallback.aad_.WholePath());
    ASSERT_FALSE(fallback.aad_.fallback_.empty());
    ASSERT_TRUE(fallback.aad_.isa_.empty());
    ASSERT_EQ(fallback.aad_.lanes_, 0U);
    ASSERT_EQ(fallback.aad_.codeBytes_, 0U);
    ASSERT_EQ(fallback.aad_.forwardSpills_, 0U);
    ASSERT_EQ(fallback.aad_.reverseSpills_, 0U);
}

namespace {
    Dal::Vector_<String_> ModelParamLabels(const Handle_<ModelData_>& model) {
        return Dal::CreateModel<double>(model)->ParameterLabels();
    }

    Script::ScriptProductData_ MakeDailyRateRangeAccrual(int days) {
        Dal::Vector_<Cell_> dates{Cell_("LO"), Cell_("HI"), Cell_(TODAY)};
        Dal::Vector_<String_> events{"0.01", "0.06", "acc = 0"};
        for (int d = 1; d <= days; ++d) {
            dates.push_back(Cell_(TODAY.AddDays(d)));
            events.push_back("IF FIX(IR[USD,LIBOR_3M_LCH]) >= LO:0.002 THEN IF FIX(IR[USD,LIBOR_3M_LCH]) <= HI:0.002 THEN acc = acc + 1 END END");
        }
        events.back() += " pay PAYS 100.0 * acc / " + String_(std::to_string(days)) + ".0";
        return {"ir_ra_so", dates, events};
    }
} // namespace

TEST(ScriptJitTest, TestSecondOrderJitGsrGsrSlvHybridLoopBlockAndChunkedColumnsMatchAadet) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    // 1. Flat 1F GSR quarterly cap (second-order via recorded GSR coefficients).
    const Handle_<ModelData_> gsr1 = MakeLongGsr1FModel();
    const auto gsr1L = ModelParamLabels(gsr1);
    const Script::ScriptProductData_ qcap(
        "qcap_so", {Cell_("K"), Cell_(TODAY.AddDays(91)), Cell_(TODAY.AddDays(182)), Cell_(TODAY.AddDays(273)), Cell_(TODAY.AddDays(364))},
        {"0.03", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)",
         "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)"});
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(qcap, gsr1, {gsr1L[0], gsr1L[1], "K"}, 0.002, 515U));

    // 2. Long-path 1F GSR LoopBlock (60d range accrual).
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(MakeDailyRateRangeAccrual(60), gsr1, {gsr1L[0], gsr1L[1], "LO", "HI"}, 0.002, 259U));

    // 3. Long-path 2F GSR LoopBlock (40d range accrual).
    const Handle_<ModelData_> gsr2 = MakeLongGsr2FModel();
    const auto gsr2L = ModelParamLabels(gsr2);
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(MakeDailyRateRangeAccrual(40), gsr2, {gsr2L[0], gsr2L[2], "LO", "HI"}, 0.002, 259U));

    // 4. GSR-SLV LoopBlock with Lookup2D leverage surface.
    const Handle_<ModelData_> slv = MakeLongGsrSlvModel(1.0 / 32.0);
    const auto slvL = ModelParamLabels(slv);
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(qcap, slv, {slvL[0], slvL[1], "K"}, 0.002, 259U));

    // 5. General Hybrid BS + GSR LoopBlock (150d daily barrier, > 128 steps triggers LoopBlock).
    const Handle_<ModelData_> hyb = MakeHybridGsrEqModel(1);
    const auto hybL = ModelParamLabels(hyb);
    ASSERT_NO_FATAL_FAILURE(
        CheckSecondOrderJitMatchesAadet(MakeDailyHybridIdxBarrierProduct(150, "EQ[A]"), hyb, {hybL[0], hybL[1], "B", "K"}, 0.2, 129U));

    // 6. Chunked-column tangent (> 8 columns: 12 second-order inputs on 4-asset CorrelatedBS basket).
    Dal::Matrix_<> corr4(4, 4, 0.30);
    for (int i = 0; i < 4; ++i)
        corr4(i, i) = 1.0;
    const Handle_<ModelData_> cbs4(new Dal::CorrelatedBSModelData_(
        "cbs4_so", {"EQ[A]", "EQ[B]", "EQ[C]", "EQ[D]"}, {100.0, 98.0, 105.0, 92.0}, {0.20, 0.24, 0.22, 0.26}, {0.01, 0.015, 0.01, 0.02}, 0.03,
        corr4));
    const Script::ScriptProductData_ basket4(
        "basket4_so", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"98.0", "avg = 0.25 * (FIX(EQ[A]) + FIX(EQ[B]) + FIX(EQ[C]) + FIX(EQ[D]))",
         "avg = 0.5 * avg + 0.125 * (FIX(EQ[A]) + FIX(EQ[B]) + FIX(EQ[C]) + FIX(EQ[D])) pay PAYS MAX(avg - K, 0)"});
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(
        basket4, cbs4,
        {"spot:EQ[A]", "vol:EQ[A]", "div:EQ[A]", "spot:EQ[B]", "vol:EQ[B]", "div:EQ[B]", "spot:EQ[C]", "vol:EQ[C]", "div:EQ[C]", "spot:EQ[D]",
         "vol:EQ[D]", "K"},
        0.2, 515U));
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitMatchesAadet(
        basket4, cbs4, {"K", "spot:EQ[A]", "vol:EQ[A]", "div:EQ[A]", "spot:EQ[B]", "vol:EQ[B]", "div:EQ[B]", "spot:EQ[C]", "vol:EQ[C]", "spot:EQ[D]"},
        0.2, 515U, true));
}

namespace {
    Script::ScriptProductData_
    MakeUniformStepProduct(const char* name, int daysPerStep, int steps, const String_& stepEvent, const String_& payEvent) {
        Dal::Vector_<Dal::Cell_> dates;
        Dal::Vector_<String_> events;
        for (int i = 1; i <= steps; ++i) {
            dates.push_back(Cell_(TODAY.AddDays(daysPerStep * i)));
            events.push_back(i < steps ? stepEvent : payEvent);
        }
        return Script::ScriptProductData_(name, dates, events);
    }

    Script::ScriptProductData_ MakeNonUniformAsianProduct(const char* name, const std::vector<int>& offsets, double strike) {
        Dal::Vector_<Dal::Cell_> dates;
        Dal::Vector_<String_> events;
        for (size_t i = 0; i < offsets.size(); ++i) {
            dates.push_back(Cell_(TODAY.AddDays(offsets[i])));
            if (i + 1 < offsets.size()) {
                events.push_back("acc = acc + SPOT()");
            } else {
                const String_ pay("acc = (acc + SPOT()) / " + std::to_string(offsets.size()) + " pay PAYS MAX(acc - " + std::to_string(strike) +
                                  ", 0)");
                events.push_back(pay);
            }
        }
        return Script::ScriptProductData_(name, dates, events);
    }
} // namespace

TEST(ScriptJitTest, TestEquityMaturityAndScheduleGeneralizationReusesKernel) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    const auto model = Cases::Model("call");
    const auto jitSet = Cases::Settings("JIT");
    const auto refSet = Cases::Settings("AADET");

    // 1. European calls across different maturities (0.5Y, 1Y, 1.5Y, 2Y) and strikes share one compiled kernel.
    const std::array<std::pair<int, double>, 4> calls{{{180, 95.0}, {365, 100.0}, {547, 105.0}, {730, 112.0}}};
    for (size_t i = 0; i < calls.size(); ++i) {
        const String_ ev("pay PAYS MAX(SPOT() - " + std::to_string(calls[i].second) + ", 0)");
        const Script::ScriptProductData_ prod("gen_call", {Cell_(TODAY.AddDays(calls[i].first))}, {ev});
        const auto jit = Script::MCSimulation<Number_>(prod, model, 515, Cases::Valuation(), jitSet);
        const auto ref = Script::MCSimulation<Number_>(prod, model, 515, Cases::Valuation(), refSet);
        if (i > 0)
            ASSERT_TRUE(jit.aad_.cacheHit_) << "call idx=" << i;
        Check(jit, ref, 515);
    }

    // 2. Non-uniform calendar Asians (same step count, different day offsets & strikes) share one compiled kernel.
    const auto asian1 = MakeNonUniformAsianProduct("gen_asian1", {31, 59, 90, 120, 151, 181}, 98.0);
    const auto asian2 = MakeNonUniformAsianProduct("gen_asian2", {28, 61, 95, 130, 165, 210}, 104.0);
    const auto jA1 = Script::MCSimulation<Number_>(asian1, model, 515, Cases::Valuation(), jitSet);
    const auto jA2 = Script::MCSimulation<Number_>(asian2, model, 515, Cases::Valuation(), jitSet);
    ASSERT_TRUE(jA2.aad_.cacheHit_);
    Check(jA1, Script::MCSimulation<Number_>(asian1, model, 515, Cases::Valuation(), refSet), 515);
    Check(jA2, Script::MCSimulation<Number_>(asian2, model, 515, Cases::Valuation(), refSet), 515);

    // 3. 60-step uniform barriers across different maturities and barrier levels share one compiled kernel.
    const auto bar1 = MakeUniformStepProduct("gen_bar1", 6, 60, "IF SPOT() > 125 THEN knocked = 1 END",
                                             "IF SPOT() > 125 THEN knocked = 1 END pay PAYS (1 - knocked) * MAX(SPOT() - 100, 0)");
    const auto bar2 = MakeUniformStepProduct("gen_bar2", 9, 60, "IF SPOT() > 138 THEN knocked = 1 END",
                                             "IF SPOT() > 138 THEN knocked = 1 END pay PAYS (1 - knocked) * MAX(SPOT() - 105, 0)");
    const auto jB1 = Script::MCSimulation<Number_>(bar1, model, 515, Cases::Valuation(), jitSet);
    const auto jB2 = Script::MCSimulation<Number_>(bar2, model, 515, Cases::Valuation(), jitSet);
    ASSERT_TRUE(jB2.aad_.cacheHit_);
    Check(jB1, Script::MCSimulation<Number_>(bar1, model, 515, Cases::Valuation(), refSet), 515);
    Check(jB2, Script::MCSimulation<Number_>(bar2, model, 515, Cases::Valuation(), refSet), 515);
}

TEST(ScriptJitTest, TestIrnUsesJitAcrossSecondOrderAndPortfolio) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    constexpr size_t paths = 515;

    // 1. Second-order MC with IRN (diagonal and full Hessian).
    {
        const auto product = Cases::Product("call");
        const auto model = Cases::Model("call");
        auto makeSet = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.rsg_ = "irn";
            s.secondOrderInputs_ = {"spot", "vol"};
            s.fullHessian_ = true;
            return s;
        };
        const auto ref = Script::MCSimulation<Number_>(product, model, paths, Cases::Valuation(), makeSet("AADET"));
        const auto jit = Script::MCSimulation<Number_>(product, model, paths, Cases::Valuation(), makeSet("JIT"));
        ASSERT_TRUE(jit.aad_.WholePath()) << jit.aad_.fallback_.c_str();
        Check(jit, ref, paths);
        ASSERT_EQ(jit.secondOrderRisks_.size(), ref.secondOrderRisks_.size());
        for (size_t i = 0; i < ref.secondOrderRisks_.size(); ++i)
            ASSERT_NEAR(jit.secondOrderRisks_[i], ref.secondOrderRisks_[i], 1e-7);
    }

    // 2. Portfolio weighted & Jacobian with IRN.
    {
        const auto model = Cases::Model("call");
        Dal::Vector_<Script::PortfolioTrade_> trades;
        for (const auto* name : {"irn_c1", "irn_c2"}) {
            const Handle_<Script::ScriptProductData_> prod(
                new Script::ScriptProductData_(name, {Cell_(TODAY.AddDays(365))}, {"pay PAYS MAX(SPOT() - 100, 0)"}));
            trades.push_back({name, prod, model});
        }
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("irn_port", trades));
        auto prep = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.rsg_ = "irn";
            s.usePassiveConstants_ = false;
            return Script::Detail::PrepareScriptPortfolio(data, static_cast<int>(paths), Cases::Valuation(), s);
        };
        const auto refPort = prep("AADET");
        const auto jitPort = prep("JIT");
        const Dal::Vector_<Script::Detail::PortfolioBatchOutput_> refOut{PortfolioPayoff(refPort, 0, 1.0), PortfolioPayoff(refPort, 1, 0.5)};
        const Dal::Vector_<Script::Detail::PortfolioBatchOutput_> jitOut{PortfolioPayoff(jitPort, 0, 1.0), PortfolioPayoff(jitPort, 1, 0.5)};
        const auto refW = Script::Detail::EvaluatePortfolioWeightedBatch(refPort, 0, {0, paths}, refOut);
        const auto jitW = Script::Detail::EvaluatePortfolioWeightedBatch(jitPort, 0, {0, paths}, jitOut);
        ASSERT_TRUE(jitW.aad_.WholePath()) << jitW.aad_.fallback_.c_str();
        ASSERT_NO_FATAL_FAILURE(CheckWeightedPortfolioParity(jitW, refW, paths));
        const auto refJ = Script::Detail::EvaluatePortfolioJacobianBatch(refPort, 0, {0, paths}, refOut, 2);
        const auto jitJ = Script::Detail::EvaluatePortfolioJacobianBatch(jitPort, 0, {0, paths}, jitOut, 2);
        ASSERT_TRUE(jitJ.aad_.WholePath()) << jitJ.aad_.fallback_.c_str();
        ASSERT_NO_FATAL_FAILURE(CheckJacobianPortfolioParity(jitJ, refJ, jitW.componentSums_, paths, 2));
    }
}

TEST(ScriptJitTest, TestHistoricalEventsUseJitAcrossLoopLsmcAmcAndSecondOrder) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    constexpr size_t paths = 515;
    const auto model = Cases::Model("call");

    // 1. Long-path (70-step) looped BS Asian with historical event prefix.
    {
        Dal::Vector_<Cell_> dates{Cell_("K"), Cell_(TODAY.AddDays(-10))};
        Dal::Vector_<String_> events{"98.0", "acc = 102.0"};
        for (int i = 1; i <= 70; ++i) {
            dates.push_back(Cell_(TODAY.AddDays(5 * i)));
            events.push_back(i < 70 ? String_("acc = acc + SPOT()")
                                    : String_("acc = (acc + SPOT()) / 71.0 pay PAYS MAX(acc - K, 0)"));
        }
        const Script::ScriptProductData_ prod("hist_loop_asian", dates, events);
        const auto ref = Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), Cases::Settings("AADET"));
        const auto jit = Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), Cases::Settings("JIT"));
        ASSERT_TRUE(jit.aad_.WholePath()) << jit.aad_.fallback_.c_str();
        Check(jit, ref, paths);
    }

    // 2. Historical LSMC Bermudan put (hard + frozen AAD + training).
    {
        const Script::ScriptProductData_ prod(
            "hist_lsmc",
            {Cell_("K"), Cell_(TODAY.AddDays(-5)), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
            {"102.0", "scale = 1.05", "EXERCISE scale * MAX(K - SPOT(), 0)", "EXERCISE scale * MAX(K - SPOT(), 0)"});
        auto makeSet = [&](const String_& engine, bool aad) {
            auto s = Cases::Settings(engine, "bermput");
            s.enableAad_ = aad;
            s.lsmcTrainingPaths_ = 515;
            return s;
        };
        for (bool aad : {false, true}) {
            const auto ref = aad ? Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), makeSet("AADET", true))
                                 : Script::MCSimulation<double>(prod, model, paths, Cases::Valuation(), makeSet("AADET", false));
            Script::JitDiagnostics_ trace;
            const Script::ScopedJitDiagnostics_ observe(&trace);
            const auto jit = aad ? Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), makeSet("JIT", true))
                                 : Script::MCSimulation<double>(prod, model, paths, Cases::Valuation(), makeSet("JIT", false));
            ASSERT_FALSE(trace.empty());
            for (const auto& ev : trace)
                ASSERT_TRUE(ev.execution_.WholePath()) << ev.phase_.c_str() << " " << ev.execution_.fallback_.c_str();
            ASSERT_NEAR(jit.aggregated_ / paths, ref.aggregated_ / paths, 1e-9);
            if (aad)
                Check(jit, ref, paths);
        }
    }

    // 3. Historical second-order MC with active script constant carried from past event.
    {
        const Script::ScriptProductData_ prod(
            "hist_so",
            {Cell_("K"), Cell_(TODAY.AddDays(-5)), Cell_(TODAY.AddDays(365))},
            {"100.0", "shift = 0.5 * K", "pay PAYS MAX(SPOT() - shift - 50.0, 0)"});
        auto makeSet = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.secondOrderInputs_ = {"spot", "K"};
            s.fullHessian_ = true;
            return s;
        };
        const auto ref = Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), makeSet("AADET"));
        const auto jit = Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), makeSet("JIT"));
        ASSERT_TRUE(jit.aad_.WholePath()) << jit.aad_.fallback_.c_str();
        Check(jit, ref, paths);
        for (size_t i = 0; i < ref.secondOrderRisks_.size(); ++i)
            ASSERT_NEAR(jit.secondOrderRisks_[i], ref.secondOrderRisks_[i], 1e-7);
    }

    // 4. Historical AMC GSR swaption with a coupon fixed prior to valuation and paid after exercise.
    {
        const Date_ past = TODAY.AddDays(-5), first = TODAY.AddDays(365), end = TODAY.AddDays(730), curveEnd = TODAY.AddDays(1200);
        const Handle_<Dal::GSRCurveData_> curve(new Dal::GSRCurveData_("curve", TODAY, "USD", {TODAY, curveEnd}, {0.0, -0.09}, {}, {}));
        const Handle_<Dal::GSRVolData_> vol(new Dal::GSRVolData_("vol", {TODAY}, {0.02}, {TODAY}, {1.0}));
        const Handle_<ModelData_> gsr(new Dal::GSRModelData_("gsr_amc_hist", curve, vol));
        const Script::ScriptProductData_ prod(
            "hist_amc",
            {Cell_("K"), Cell_("STREAM Swap"), Cell_(past), Cell_(first), Cell_(end)},
            {"0.03", "USD", "Swap PAYS 0.5 * K ON 2026-01-01", "EXERCISE INTO Swap", "Swap PAYS 2.0 * (FIX(IR[USD,LIBOR_6M_LCH]) - K)"});
        auto makeSet = [&](const String_& engine) {
            auto s = Cases::Settings(engine);
            s.smooth_ = 1e-3;
            s.lsmcTrainingPaths_ = 515;
            return s;
        };
        const auto ref = Script::MCSimulation<Number_>(prod, gsr, paths, Cases::Valuation(), makeSet("AADET"));
        Script::JitDiagnostics_ trace;
        const Script::ScopedJitDiagnostics_ observe(&trace);
        const auto jit = Script::MCSimulation<Number_>(prod, gsr, paths, Cases::Valuation(), makeSet("JIT"));
        ASSERT_FALSE(trace.empty());
        for (const auto& ev : trace)
            ASSERT_TRUE(ev.execution_.WholePath()) << ev.phase_.c_str() << " " << ev.execution_.fallback_.c_str();
        Check(jit, ref, paths);
    }
}

TEST(ScriptJitTest, TestConditionalLsmcExerciseUsesJit) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    constexpr size_t paths = 1027;
    const auto model = Cases::Model("bermput");
    const Script::ScriptProductData_ prod(
        "cond_berm",
        {Cell_("K"), Cell_("B"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"105.0", "110.0", "EXERCISE MAX(K - SPOT(), 0) IF SPOT() < B", "EXERCISE MAX(K - SPOT(), 0) IF SPOT() < B"});
    auto makeSet = [&](const String_& engine, bool aad, bool retrained) {
        auto s = Cases::Settings(engine, "bermput");
        s.enableAad_ = aad;
        s.lsmcTrainingPaths_ = 1027;
        s.lsmcPolicyRiskMode_ = retrained ? "RetrainedBump" : "Frozen";
        return s;
    };
    for (bool aad : {false, true}) {
        const auto ref = aad ? Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), makeSet("AADET", true, true))
                             : Script::MCSimulation<double>(prod, model, paths, Cases::Valuation(), makeSet("AADET", false, false));
        Script::JitDiagnostics_ trace;
        const Script::ScopedJitDiagnostics_ observe(&trace);
        const auto jit = aad ? Script::MCSimulation<Number_>(prod, model, paths, Cases::Valuation(), makeSet("JIT", true, true))
                             : Script::MCSimulation<double>(prod, model, paths, Cases::Valuation(), makeSet("JIT", false, false));
        ASSERT_FALSE(trace.empty());
        for (const auto& ev : trace)
            ASSERT_TRUE(ev.execution_.WholePath()) << ev.phase_.c_str() << " " << ev.execution_.fallback_.c_str();
        ASSERT_NEAR(jit.aggregated_ / paths, ref.aggregated_ / paths, 1e-9);
        if (aad)
            Check(jit, ref, paths);
    }
}

TEST(ScriptJitTest, TestAsymmetricConditionalVectorAppendUsesJit) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    constexpr size_t paths = 515;
    const auto model = Cases::Model("call");
    const Script::ScriptProductData_ sumProd(
        "asym_vec_sum",
        {Cell_(TODAY.AddDays(90)), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"IF SPOT() > 95 THEN APPEND(v, SPOT() - 95) END",
         "IF SPOT() > 95 THEN APPEND(v, SPOT() - 95) END",
         "IF SPOT() > 95 THEN APPEND(v, SPOT() - 95) END pay PAYS SUM(v)"});
    auto fwdSet = Cases::Settings("JIT");
    fwdSet.enableAad_ = false;
    auto refSet = Cases::Settings("AADET");
    refSet.enableAad_ = false;
    const auto jitSum = Script::MCSimulation<double>(sumProd, model, paths, Cases::Valuation(), fwdSet);
    const auto refSum = Script::MCSimulation<double>(sumProd, model, paths, Cases::Valuation(), refSet);
    ASSERT_TRUE(jitSum.aad_.WholePath()) << jitSum.aad_.fallback_.c_str();
    ASSERT_NEAR(jitSum.aggregated_ / paths, refSum.aggregated_ / paths, 1e-10);

    const Script::ScriptProductData_ avgProd(
        "asym_vec_avg",
        {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"APPEND(v, SPOT()) IF SPOT() > 95 THEN APPEND(v, SPOT()) END",
         "IF SPOT() > 105 THEN APPEND(v, SPOT()) END pay PAYS AVERAGE(v) + MAX(v) + MIN(v)"});
    const auto jitAvg = Script::MCSimulation<double>(avgProd, model, paths, Cases::Valuation(), fwdSet);
    const auto refAvg = Script::MCSimulation<double>(avgProd, model, paths, Cases::Valuation(), refSet);
    ASSERT_TRUE(jitAvg.aad_.WholePath()) << jitAvg.aad_.fallback_.c_str();
    ASSERT_NEAR(jitAvg.aggregated_ / paths, refAvg.aggregated_ / paths, 1e-10);

    // Empty-vector reduction must trigger the JIT denominator guard and fall back to the interpreter's error.
    const Script::ScriptProductData_ emptyAvgProd(
        "asym_vec_empty_avg",
        {Cell_(TODAY.AddDays(365))},
        {"IF SPOT() > 100000 THEN APPEND(v, SPOT()) END pay PAYS AVERAGE(v)"});
    ASSERT_THROW(Script::MCSimulation<double>(emptyAvgProd, model, paths, Cases::Valuation(), fwdSet), Dal::ScriptError_);
}

TEST(ScriptJitTest, TestLoopedNonUniformCalendarSchedulesShareCompiledKernel) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    const auto model = Cases::Model("call");
    const auto makeLoopedNonUniform = [&](const String_& name, int baseStep, int jitterMod, double strike) {
        Dal::Vector_<Cell_> dates{Cell_("K")};
        Dal::Vector_<String_> events{String_(std::to_string(strike))};
        int day = 0;
        for (int i = 1; i <= 80; ++i) {
            day += baseStep + (i % jitterMod);
            dates.push_back(Cell_(TODAY.AddDays(day)));
            events.push_back(i < 80 ? String_("acc = acc + SPOT()")
                                    : String_("acc = (acc + SPOT()) / 80.0 pay PAYS MAX(acc - K, 0)"));
        }
        return Script::ScriptProductData_(name, dates, events);
    };
    const auto prodA = makeLoopedNonUniform("loop_nonunif_a", 3, 4, 98.0);
    const auto prodB = makeLoopedNonUniform("loop_nonunif_b", 4, 5, 105.0);
    auto jitSet = Cases::Settings("JIT");
    auto refSet = Cases::Settings("AADET");
    Dal::AAD::Jit::ClearKernelCache(true);
    const auto jitA = Script::MCSimulation<Number_>(prodA, model, 515, Cases::Valuation(), jitSet);
    const auto jitB = Script::MCSimulation<Number_>(prodB, model, 515, Cases::Valuation(), jitSet);
    ASSERT_TRUE(jitA.aad_.WholePath()) << jitA.aad_.fallback_.c_str();
    ASSERT_TRUE(jitB.aad_.WholePath()) << jitB.aad_.fallback_.c_str();
    ASSERT_TRUE(jitB.aad_.cacheHit_);
    Check(jitA, Script::MCSimulation<Number_>(prodA, model, 515, Cases::Valuation(), refSet), 515);
    Check(jitB, Script::MCSimulation<Number_>(prodB, model, 515, Cases::Valuation(), refSet), 515);
}

TEST(ScriptJitTest, TestFuzzyBranchWithVectorsUsesJit) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    constexpr size_t paths = 515;
    const auto model = Cases::Model("call");

    // 1. Vector declared and populated outside a scalar FuzzyIf (nVec == 0).
    const Script::ScriptProductData_ untouched(
        "fuzzy_if_vec_untouched", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"APPEND(v, SPOT())", "IF SPOT() > 100 THEN bonus = 5 ELSE bonus = 1 END pay PAYS AVERAGE(v) + bonus"});
    const auto jitUntouched = Script::MCSimulation<Number_>(untouched, model, paths, Cases::Valuation(), Cases::Settings("JIT"));
    const auto refUntouched = Script::MCSimulation<Number_>(untouched, model, paths, Cases::Valuation(), Cases::Settings("AADET"));
    ASSERT_TRUE(jitUntouched.aad_.WholePath()) << jitUntouched.aad_.fallback_.c_str();
    Check(jitUntouched, refUntouched, paths);

    // 2. Symmetric vector append inside a FuzzyIf (nVec > 0).
    const Script::ScriptProductData_ symmetric(
        "fuzzy_if_vec_symmetric", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"IF SPOT() > 100 THEN APPEND(v, SPOT() - 90) ELSE APPEND(v, 5) END",
         "IF SPOT() > 95 THEN APPEND(v, SPOT() - 85) ELSE APPEND(v, 3) END pay PAYS SUM(v)"});
    const auto jitSym = Script::MCSimulation<Number_>(symmetric, model, paths, Cases::Valuation(), Cases::Settings("JIT"));
    const auto refSym = Script::MCSimulation<Number_>(symmetric, model, paths, Cases::Valuation(), Cases::Settings("AADET"));
    ASSERT_TRUE(jitSym.aad_.WholePath()) << jitSym.aad_.fallback_.c_str();
    Check(jitSym, refSym, paths);
}

TEST(ScriptJitTest, TestParallelForChunkedIrnAndLsmcParity) {
    if (!Script::JitAvailable())
        GTEST_SKIP();
    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(TODAY);
    constexpr size_t paths = 8195;
    const auto model = Cases::Model("call");

    // Multi-chunk IRN forward + AAD + second-order across ParallelFor workers.
    const Script::ScriptProductData_ vecProd(
        "parallel_irn_vec", {Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"IF SPOT() > 100 THEN APPEND(v, SPOT() - 90) ELSE APPEND(v, 5) END",
         "APPEND(v, SPOT() * 0.1) pay PAYS SUM(v)"});
    auto makeIrn = [](const String_& engine) {
        auto s = Cases::Settings(engine);
        s.rsg_ = "irn";
        return s;
    };
    const auto jitIrn = Script::MCSimulation<Number_>(vecProd, model, paths, Cases::Valuation(), makeIrn("JIT"));
    const auto refIrn = Script::MCSimulation<Number_>(vecProd, model, paths, Cases::Valuation(), makeIrn("AADET"));
    ASSERT_TRUE(jitIrn.aad_.WholePath()) << jitIrn.aad_.fallback_.c_str();
    Check(jitIrn, refIrn, paths);

    // Multi-chunk LSMC training + hard replay + AAD replay via ParallelFor fast paths.
    const Script::ScriptProductData_ berm(
        "parallel_lsmc_bermudan", {Cell_("K"), Cell_(TODAY.AddDays(180)), Cell_(TODAY.AddDays(365))},
        {"102.0", "EXERCISE MAX(K - SPOT(), 0)", "EXERCISE MAX(K - SPOT(), 0)"});
    const auto makeLsmc = [](const String_& engine, bool aad) {
        auto s = Cases::Settings(engine);
        s.enableAad_ = aad;
        s.lsmcTrainingPaths_ = 4096;
        return s;
    };
    const auto jitHard = Script::MCSimulation<double>(berm, model, paths, Cases::Valuation(), makeLsmc("JIT", false));
    const auto refHard = Script::MCSimulation<double>(berm, model, paths, Cases::Valuation(), makeLsmc("AADET", false));
    ASSERT_TRUE(jitHard.aad_.WholePath()) << jitHard.aad_.fallback_.c_str();
    ASSERT_NEAR(jitHard.aggregated_ / paths, refHard.aggregated_ / paths, 1e-10);
    const auto jitAad = Script::MCSimulation<Number_>(berm, model, paths, Cases::Valuation(), makeLsmc("JIT", true));
    const auto refAad = Script::MCSimulation<Number_>(berm, model, paths, Cases::Valuation(), makeLsmc("AADET", true));
    ASSERT_TRUE(jitAad.aad_.WholePath()) << jitAad.aad_.fallback_.c_str();
    Check(jitAad, refAad, paths);
}
