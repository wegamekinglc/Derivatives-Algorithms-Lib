#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

#include <dal/math/aad/secondorder.hpp>

namespace Dal::AAD::SecondOrderTestSupport {
    // A new thread starts with an empty thread-local arena.
    template <class F_> auto RunOnFreshThread(F_ function) {
        std::packaged_task<std::invoke_result_t<F_>()> task(std::move(function));
        auto result = task.get_future();
        std::thread worker(std::move(task));
        worker.join();
        return result.get();
    }

    template <class F_> SecondOrderResult_ MeasureWarmTape(const F_& run) {
        return RunOnFreshThread([&] {
            const auto retained = run().Execution().retainedTapeBytes_;
            auto warmed = run();
            EXPECT_GT(warmed.Execution().peakTapeBytes_, retained);
            return warmed;
        });
    }

    using Reason = SecondOrderErrorReason_::Value_;
    using Stage = SecondOrderStage_::Value_;
    using ErrorDetails_ = std::tuple<Reason, Stage, std::optional<size_t>, std::string>;

    inline ErrorDetails_ ErrorDetails(const SecondOrderError_& error) {
        return {error.Reason().Switch(), error.Stage().Switch(), error.DirectionIndex(), error.what()};
    }

    template <class F_> std::optional<ErrorDetails_> CheckTapeBudgetFailure(const F_& run, size_t peak, std::optional<Stage> stage = {}) {
        if (peak == 0) {
            ADD_FAILURE() << "expected a positive tape peak";
            return {};
        }
        const auto cap = peak - 1;
        try {
            (void)run(SecondOrderOptions_{{}, cap});
            ADD_FAILURE() << "one byte under the measured tape cap must fail";
        } catch (const SecondOrderError_& error) {
            EXPECT_EQ(error.Reason().Switch(), Reason::BUDGET_EXCEEDED);
            if (stage)
                EXPECT_EQ(error.Stage().Switch(), *stage);
            EXPECT_EQ(error.DirectionIndex(), 0U);
            const auto expected = "requires " + std::to_string(peak) + " bytes with cap " + std::to_string(cap);
            EXPECT_NE(std::string(error.what()).find(expected), std::string::npos) << error.what();
            return ErrorDetails(error);
        }
        return {};
    }

    inline void ExpectSameValues(const SecondOrderResult_& actual, const SecondOrderResult_& baseline) {
        EXPECT_EQ(actual.Value(), baseline.Value());
        EXPECT_EQ(actual.Gradient(), baseline.Gradient());
        EXPECT_EQ(actual.DirectionalDerivatives(), baseline.DirectionalDerivatives());
        const auto& actualProducts = actual.HessianProducts();
        const auto& baselineProducts = baseline.HessianProducts();
        EXPECT_TRUE(std::equal(actualProducts.begin(), actualProducts.end(), baselineProducts.begin(), baselineProducts.end()));
    }

    template <class F_> void ExpectExactTapeCap(const F_& run, const SecondOrderResult_& baseline) {
        const auto peak = baseline.Execution().peakTapeBytes_;
        const auto exact = run(SecondOrderOptions_{{}, peak});
        EXPECT_EQ(exact.Execution().peakTapeBytes_, peak);
        ExpectSameValues(exact, baseline);
    }
} // namespace Dal::AAD::SecondOrderTestSupport
