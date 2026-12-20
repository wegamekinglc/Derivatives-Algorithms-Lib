#include <gtest/gtest.h>

#include <iostream>
#include <set>

#include <dal/math/random/sobol.hpp>

#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "contract.hpp"

using namespace Dal;
using namespace Dal::JitStudy;
using namespace Dal::JitStudy::Mc;

TEST(ScriptJitTest, TestAadetIgnoresJitDefault) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    const AAD::EngineScope_ requested("JIT");
    const Contract_ contract("asian");
    const auto before = AAD::SweepStatistics();
    MakeAadet(contract, MARKET, 1).evaluate_(0, 5, 0);
    const auto after = AAD::SweepStatistics();
    ASSERT_EQ(before.jit_, after.jit_);
    ASSERT_GT(after.aadet_, before.aadet_);
    ASSERT_EQ(AAD::CurrentEngine(), "JIT");
}

TEST(ScriptJitTest, TestCompiledContractsMatchSimulation) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    const std::set<std::string_view> names(PRODUCTS.begin(), PRODUCTS.end());
    ASSERT_GE(names.size(), 10U);
    ThreadPool_::GetInstance()->Start();
    for (const auto name : PRODUCTS) {
        SCOPED_TRACE(std::string(name));
        Contract_ contract(name);
        const auto& product = contract.product_;
        ASSERT_TRUE(product.ConstVarNames().empty());
        ASSERT_GT(contract.steps_, 0U);
        for (const size_t paths : {2051, 16384}) {
            const auto reference = Script::MCSimulation<AAD::Number_>(product, Model(MARKET), paths, "sobol", false, true, contract.depth_, WIDTH);
            ASSERT_EQ(reference.risks_.size(), 4U);
            ASSERT_GT(reference.aggregated_, 0.0);
            for (auto factory : {MakeAadet, MakeAdept, MakeJit}) {
                SCOPED_TRACE(factory == MakeAadet ? "AADET" : factory == MakeAdept ? "Adept" : "JIT");
                const auto engine = factory(contract, MARKET, ThreadPool_::GetInstance()->NumThreads());
                const auto result = Request(engine, paths);
                ASSERT_NEAR(result[0], reference.aggregated_ / paths, 1e-9);
                for (size_t j = 0; j < MARKET.size(); ++j)
                    ASSERT_NEAR(result[j + 1], reference.risks_[j], 1e-8);
            }
        }
    }
}

namespace {
    double TreePrice(const Contract_& c, const Inputs_& x, size_t paths) {
        const auto& product = c.product_;
        AAD::BlackScholes_<double> model(x[0], x[1], x[2], x[3]);
        model.Allocate(product.TimeLine(), product.DefLine());
        model.Init(product.TimeLine(), product.DefLine());
        AAD::Scenario_<double> path;
        AAD::AllocatePath(product.DefLine(), path);
        AAD::InitializePath(path);
        auto evaluator = product.BuildFuzzyEvaluator<double>(c.depth_, WIDTH);
        auto rng = NewSobol(static_cast<int>(model.SimDim()), 2048);
        rng->SkipNormalTo(0);
        Vector_<> draws(c.steps_);
        double sum = 0.0;
        for (size_t i = 0; i < paths; ++i) {
            rng->FillNormal(&draws);
            model.GeneratePath(draws, &path);
            product.Evaluate(path, evaluator);
            sum += evaluator.VarVals()[product.PayOffIdx()];
        }
        return sum / paths;
    }
} // namespace

TEST(ScriptJitTest, TestIndependentTreeAndFiniteDifferences) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    ThreadPool_::GetInstance()->Start();
    // Keep the first Sobol path away from payoff kinks when taking central differences.
    const Inputs_ x{103.17, 0.211, 0.0293, 0.0148};
    constexpr size_t PATHS = 257;
    for (const auto name : PRODUCTS) {
        SCOPED_TRACE(std::string(name));
        const Contract_ contract(name);
        Result_ expected{TreePrice(contract, x, PATHS)};
        for (size_t i = 0; i < x.size(); ++i) {
            const double h = i ? 1e-6 : 1e-4;
            auto up = x, down = x;
            up[i] += h;
            down[i] -= h;
            expected[i + 1] = (TreePrice(contract, up, PATHS) - TreePrice(contract, down, PATHS)) / (2.0 * h);
        }
        double error = 0.0;
        for (auto factory : {MakeAadet, MakeAdept, MakeJit}) {
            const auto engine = factory(contract, x, ThreadPool_::GetInstance()->NumThreads());
            const auto result = Request(engine, PATHS);
            ASSERT_NEAR(result[0], expected[0], 1e-9);
            for (size_t j = 1; j < result.size(); ++j) {
                error = std::max(error, std::abs(result[j] - expected[j]));
                ASSERT_NEAR(result[j], expected[j], 2e-6);
            }
        }
        std::cout << name << " max absolute finite difference error " << error << '\n';
    }
}

TEST(ScriptJitTest, TestFirstSobolReturnAndPayoffTie) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    const Contract_ contract("cliquet");
    for (const auto& x : {MARKET, Inputs_{1.0, 0.0, 0.0, 0.0}}) {
        const auto reference = MakeAadet(contract, x, 1).evaluate_(0, 1, 0);
        ASSERT_NEAR(reference[0], 0.0, 1e-10);
        ASSERT_GT(reference[3], 90.0);
        for (auto factory : {MakeAdept, MakeJit}) {
            const auto result = factory(contract, x, 1).evaluate_(0, 1, 0);
            for (size_t j = 0; j < result.size(); ++j)
                ASSERT_NEAR(result[j], reference[j], 1e-10);
        }
    }
}

TEST(ScriptJitTest, TestDigitalRampAndRejections) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    const Contract_ contract("digital");
    const Inputs_ x{100.0, 0.0, 0.0, 0.0};
    for (auto factory : {MakeAadet, MakeAdept, MakeJit}) {
        const auto result = factory(contract, x, 1).evaluate_(0, 1, 0);
        ASSERT_NEAR(result[0], 0.5, 1e-10);
        ASSERT_NEAR(result[1], 0.5, 1e-10);
    }
    ASSERT_THROW(Contract_("unsupported"), Exception_);
    ASSERT_THROW(Request(MakeJit(contract, x, 1), 0), Exception_);
}
