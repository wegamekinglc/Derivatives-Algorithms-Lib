#include <gtest/gtest.h>

#include <future>

#include "aadet.hpp"
#include "baseline.hpp"
#include "jit.hpp"

using namespace Dal::JitStudy;

TEST(AadJitTest, TestAadetIgnoresJitDefault) {
    const Dal::AAD::EngineScope_ requested("JIT");
    Aadet_ engine(12);
    const auto before = Dal::AAD::SweepStatistics();
    engine.Evaluate(MARKET, Normals(5, 12));
    const auto after = Dal::AAD::SweepStatistics();
    ASSERT_EQ(before.jit_, after.jit_);
    ASSERT_GT(after.aadet_, before.aadet_);
    ASSERT_EQ(Dal::AAD::CurrentEngine(), "JIT");
}

TEST(AadJitTest, TestSingleObservationAnalyticGreeks) {
    const Inputs_ inputs{100.0, 0.2, 0.03, 0.01};
    const double terminal = 100.0 * std::exp(0.2);
    const double discount = std::exp(-0.03);
    const double pv = discount * (terminal - 100.0);
    const Result_ expected{pv, discount * terminal / 100.0, discount * terminal * 0.8, 100.0 * discount, -discount * terminal};
    Adept_ adept(1);
    Aadet_ aadet(1);
    Jit_ jit(1);
    for (const auto& result : {adept.Evaluate(inputs, {1.0}), aadet.Evaluate(inputs, {1.0}), jit.Evaluate(inputs, {1.0})}) {
        for (size_t i = 0; i < expected.size(); ++i)
            ASSERT_NEAR(result[i], expected[i], 1e-10);
    }
}

TEST(AadJitTest, TestMasksTiesAndPartialVectors) {
    const Inputs_ inputs{100.0, 0.25, 0.03125, 0.0};
    const std::vector<double> paths{0.0, -0.75, 0.0, 1.25, 0.5, -2.0, 1.0};
    Adept_ adept(1);
    Aadet_ aadet(1);
    Jit_ jit(1);
    for (size_t count = 1; count <= paths.size(); ++count) {
        const std::vector<double> shocks(paths.begin(), paths.begin() + count);
        const auto expected = adept.Evaluate(inputs, shocks);
        if (count <= 3)
            ASSERT_EQ(expected, Result_{});
        for (const auto& result : {aadet.Evaluate(inputs, shocks), jit.Evaluate(inputs, shocks)}) {
            for (size_t i = 0; i < expected.size(); ++i)
                ASSERT_NEAR(result[i], expected[i], 1e-10);
        }
    }
}

TEST(AadJitTest, TestChangedMarketsAndReusedWorkspace) {
    for (size_t steps : {12, 52, 252}) {
        const auto shocks = Normals(257, steps);
        Adept_ adept(steps);
        Aadet_ aadet(steps);
        Jit_ jit(steps);
        for (const auto& inputs : {MARKET, Inputs_{115.0, 0.15, -0.02, 0.03}, MARKET}) {
            const auto reference = adept.Evaluate(inputs, shocks);
            for (const auto& result : {aadet.Evaluate(inputs, shocks), jit.Evaluate(inputs, shocks)}) {
                for (size_t i = 0; i < reference.size(); ++i)
                    ASSERT_NEAR(result[i], reference[i], 1e-10);
            }
        }
        for (const auto& memory : {adept.Memory(), aadet.Memory(), jit.Memory()}) {
            ASSERT_GT(memory.used_, 0U);
            ASSERT_GE(memory.reserved_, memory.used_);
        }
        ASSERT_GT(jit.Memory().code_, 0U);
    }
}

TEST(AadJitTest, TestAsianFiniteDifferences) {
    const size_t steps = 12;
    const std::vector<double> shocks(steps, 0.25);
    const auto value = [&](const Inputs_& inputs) { return Payoff(Prepare(inputs, steps), shocks.data(), steps); };
    Jit_ jit(steps);
    const auto result = jit.Evaluate(MARKET, shocks);
    ASSERT_NEAR(result[0], value(MARKET), 1e-10);
    for (size_t i = 0; i < MARKET.size(); ++i) {
        auto up = MARKET, down = MARKET;
        const double h = i == 0 ? 1e-3 : 1e-5;
        up[i] += h;
        down[i] -= h;
        ASSERT_NEAR(result[1 + i], (value(up) - value(down)) / (2.0 * h), 1e-7);
    }
}

TEST(AadJitTest, TestIncompleteWorkload) {
    ASSERT_THROW(Jit_(0), std::invalid_argument);
    ASSERT_THROW(Jit_(253), std::invalid_argument);
    Jit_ jit(12);
    ASSERT_THROW(jit.Evaluate(MARKET, {}), std::invalid_argument);
    ASSERT_THROW(jit.Evaluate(MARKET, {1.0}), std::invalid_argument);
}

TEST(AadJitTest, TestConcurrentWorkspacesShareOneKernel) {
    constexpr size_t WORKERS = 4;
    Jit_ serial(12);
    Jit_ shared(12, WORKERS);
    ASSERT_EQ(serial.Memory().code_, shared.Memory().code_);
    ASSERT_EQ(shared.Memory().used_ - shared.Memory().code_, WORKERS * (serial.Memory().used_ - serial.Memory().code_));
    std::array<std::future<Result_>, WORKERS> futures;
    std::array<Result_, WORKERS> expected;
    for (size_t i = 0; i < WORKERS; ++i) {
        const auto draws = Normals(253 + i, 12);
        auto inputs = MARKET;
        inputs[0] += i * 4.0;
        expected[i] = serial.Evaluate(inputs, draws);
        futures[i] = std::async(std::launch::async, [&, i, inputs, draws] { return shared.Evaluate(inputs, draws, i); });
    }
    for (size_t i = 0; i < WORKERS; ++i)
        ASSERT_EQ(futures[i].get(), expected[i]);
    ASSERT_THROW(shared.Evaluate(MARKET, Normals(1, 12), WORKERS), std::out_of_range);
    ASSERT_THROW(Jit_(12, 0), std::invalid_argument);
}

TEST(AadJitTest, TestFixedDrawOrderAcrossWorkers) {
    const auto serial = Normals(20, 3);
    const auto batches = NormalBatches(20, 3, 4);
    std::vector<double> combined;
    for (const auto& batch : batches)
        combined.insert(combined.end(), batch.begin(), batch.end());
    ASSERT_EQ(combined, serial);
    ASSERT_THROW(NormalBatches(9, 12, 4), std::invalid_argument);
}
