#include <gtest/gtest.h>

#include <iomanip>
#include <iostream>
#include <set>

#include <dal/concurrency/threadpool.hpp>
#include <dal/storage/globals.hpp>

#include "path.hpp"

using namespace Dal;
using namespace Dal::JitStudy;
using namespace Dal::JitStudy::Extended;

double Dal::JitStudy::Extended::DoublePrice(const Contract_& c, const Inputs_& x, size_t paths) {
    auto rng = Draws(c, 0);
    Vector_<> draws(c.steps_);
    const Path_<double> path(c, x);
    double sum = 0.0;
    for (size_t i = 0; i < paths; ++i) {
        rng->FillNormal(&draws);
        sum += path(&draws[0]);
    }
    return sum / paths;
}

TEST(ExtendedJitTest, TestAadetIgnoresJitDefault) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    const AAD::EngineScope_ requested("JIT");
    const Contract_ contract("basket");
    const auto before = AAD::SweepStatistics();
    MakeAadet(contract, contract.inputs_, 1).evaluate_(0, 5, 0);
    const auto after = AAD::SweepStatistics();
    ASSERT_EQ(before.jit_, after.jit_);
    ASSERT_GT(after.aadet_, before.aadet_);
    ASSERT_EQ(AAD::CurrentEngine(), "JIT");
}

TEST(ExtendedJitTest, TestNativePricesAndGreeks) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    auto* pool = ThreadPool_::GetInstance();
    pool->Start();
    const std::set<std::string_view> names(PRODUCTS.begin(), PRODUCTS.end());
    ASSERT_EQ(names.size(), 10U);
    for (const auto name : PRODUCTS) {
        SCOPED_TRACE(std::string(name));
        const Contract_ c(name);
        for (size_t paths : {2051, 16384}) {
            SCOPED_TRACE(paths);
            const auto reference = Native(c, paths);
            ASSERT_GT(reference[0], 0.0);
            double pv = 0.0, risk = 0.0;
            for (auto factory : {MakeAadet, MakeAdept, MakeJit}) {
                SCOPED_TRACE(factory == MakeAadet ? "AADET" : factory == MakeAdept ? "Adept" : "JIT");
                const auto result = Mc::Request(factory(c, c.inputs_, pool->NumThreads()), paths);
                pv = std::max(pv, std::abs(result[0] - reference[0]));
                EXPECT_NEAR(result[0], reference[0], 1e-9);
                for (size_t j = 1; j < result.size(); ++j) {
                    risk = std::max(risk, std::abs(result[j] - reference[j]));
                    EXPECT_NEAR(result[j], reference[j], 1e-8);
                }
            }
            std::cout << std::setprecision(12) << name << " native " << paths << " " << pv << " " << risk << '\n';
        }
    }
}

TEST(ExtendedJitTest, TestFrozenPolicyCentralDifferences) {
    const auto today = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    auto* pool = ThreadPool_::GetInstance();
    pool->Start();
    constexpr size_t PATHS = 257;
    for (const auto name : PRODUCTS) {
        SCOPED_TRACE(std::string(name));
        const Contract_ c(name);
        auto x = c.inputs_;
        for (size_t i = 0; i < x.size(); ++i)
            x[i] *= 1.0073 + i * 0.001;
        Result_ expected{DoublePrice(c, x, PATHS)};
        for (size_t i = 0; i < x.size(); ++i) {
            const double h = std::abs(x[i]) > 1.0 ? 1e-5 : 1e-7;
            auto up = x, down = x;
            up[i] += h;
            down[i] -= h;
            expected[i + 1] = (DoublePrice(c, up, PATHS) - DoublePrice(c, down, PATHS)) / (2.0 * h);
        }
        double error = 0.0;
        for (auto factory : {MakeAadet, MakeAdept, MakeJit}) {
            const auto result = Mc::Request(factory(c, x, pool->NumThreads()), PATHS);
            EXPECT_NEAR(result[0], expected[0], 1e-9);
            for (size_t j = 1; j < result.size(); ++j) {
                error = std::max(error, std::abs(result[j] - expected[j]));
                EXPECT_NEAR(result[j], expected[j], 2e-6);
            }
        }
        std::cout << name << " fd " << error << '\n';
    }
}
