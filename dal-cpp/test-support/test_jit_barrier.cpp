#include <gtest/gtest.h>

#include <atomic>
#include <cmath>

#include <dal/script/simulation.hpp>

#include "jitcases.hpp"

namespace Script = Dal::Script;
namespace Cases = Dal::JitCases;

namespace {
    std::atomic<size_t> expCalls{0};
}

extern "C" double __real_exp(double);
extern "C" double __wrap_exp(double value) {
    expCalls.fetch_add(1, std::memory_order_relaxed);
    return __real_exp(value);
}

TEST(ScriptJitTest, TestForwardSpotBarrierAvoidsPerPathExp) {
    if (!Script::JitAvailable() || !__builtin_cpu_supports("fma"))
        GTEST_SKIP() << "Vector exponential requires the FMA JIT";

    const Dal::Handle_<Dal::ModelData_> model(new Dal::BSModelData_("bs", 100.0, 0.20, 0.0, 0.0));
    const auto valuation = Cases::Valuation();
    Script::MonteCarloSettings_ tree, jit;
    tree.compiled_ = false;
    jit.aadEngine_ = "JIT";
    constexpr size_t paths = 1025;
    for (const int updates : {52, 64}) {
        SCOPED_TRACE(updates);
        Cases::ProductEvents_ events;
        const bool flat = updates == 52;
        if (flat) {
            events.dates_.emplace_back("BARRIER");
            events.events_.emplace_back("150");
        }
        events.Add(1, "hit = 0");
        for (int day = 2; day <= updates + 1; ++day)
            events.Add(day, flat ? "IF SPOT() >= BARRIER:0.1 THEN hit = hit + 7 ELSE hit = hit + 2 END"
                                 : "IF SPOT() > 100 THEN hit = hit + 7 ELSE hit = hit + 2 END");
        events.Add(updates + 2, "pay PAYS hit");
        const Script::ScriptProductData_ product("barrier", events.dates_, events.events_);
        auto metadata = Dal::CreateModel<double>(model);
        const auto prepared = Script::PrepareScript(product, metadata.get(), valuation, jit);
        Script::SimResults_ direct(Dal::Vector_<Dal::String_>{});
        expCalls = 0;
        ASSERT_TRUE(Script::Detail::TryDoubleScalarJit(prepared, *metadata, model.get(), &prepared.CompiledProgram(false), paths, jit.rsg_,
                                                       jit.useBb_, Script::Detail::ScalarSimulationObjective_{}, &direct));
        // Per-date setup is fine. Even one scalar exponential per path is not.
        EXPECT_LT(expCalls.load(), paths);
        ASSERT_TRUE(std::isfinite(direct.aggregated_));
        ASSERT_EQ(direct.aggregated_, Script::MCSimulation<double>(product, model, paths, valuation, tree).aggregated_);
    }
}
