#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <future>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/platform.hpp>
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
    ASSERT_LE(result.aad_.workspaceBytesPerWorker_, 24U * 1024U);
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
    const Script::ScriptProductData_ product("unsupported", {Cell_(TODAY.AddDays(365))}, {"IF SPOT() > 110 OR SPOT() < 90 THEN pay PAYS 1 END"});
    const auto fallback = Script::MCSimulation<Number_>(product, Cases::Model("call"), 129, Cases::Valuation(), settings);
    settings.aadEngine_ = "AADET";
    const auto native = Script::MCSimulation<Number_>(product, Cases::Model("call"), 129, Cases::Valuation(), settings);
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
    ASSERT_NEAR(passive.aggregated_, reference.aggregated_, 1e-8);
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
                                          {"IF FIX(IR[USD,DF,2028-01-03]) > 0.9 OR FIX(IR[USD,DF,2028-01-03]) < 0.8 THEN pay PAYS 1 END"});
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
    ASSERT_EQ(actual.names_, reference.names_);
    ASSERT_EQ(actual.risks_.size(), 10U);
    ASSERT_NEAR(actual.aggregated_ / 2051.0, reference.aggregated_ / 2051.0, 1e-9);
    for (size_t i = 0; i < actual.risks_.size(); ++i)
        ASSERT_NEAR(actual.risks_[i], reference.risks_[i], 1e-7) << actual.names_[i].c_str();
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
