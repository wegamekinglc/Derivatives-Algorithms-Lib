#include <gtest/gtest.h>

#include <cmath>
#include <future>
#include <limits>

#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/sharedsecondorder.hpp>

#include "second_order_test_support.hpp"

using namespace Dal;
using namespace Dal::AAD;

namespace {
    using Reason = SecondOrderErrorReason_::Value_;
    using Stage = SecondOrderStage_::Value_;
    namespace TestSupport = SecondOrderTestSupport;

    template <class F_> void CheckError(const F_& function, Reason reason, Stage stage, std::optional<size_t> row = {}) {
        try {
            function();
            FAIL() << "expected a second-order error";
        } catch (const SecondOrderError_& err) {
            EXPECT_EQ(err.Reason().Switch(), reason);
            EXPECT_EQ(err.Stage().Switch(), stage);
            EXPECT_EQ(err.DirectionIndex(), row);
        }
    }

    const auto square = [](const auto& x) { return x[0] * x[0]; };
    const auto identity = [](const auto& x) { return x[0]; };
    template <class T_> T_ RecordSubtractProduct(const T_& base, const T_& left, const T_& right) {
        if constexpr (std::is_same_v<T_, SharedSecondOrderNumber_>)
            return SharedSecondOrderDetail::SubtractProduct(base, left, right);
        else
            return base - left * right;
    }

    const auto largeGraph = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        Number sum = x[0];
        for (int i = 0; i < 400; ++i)
            sum += x[0] * x[0];
        return sum;
    };

    struct CleanupFlags_ {
        CleanupFlags_(bool shared, bool pointwise) {
            SharedSecondOrderDetail::SetCleanupFailureForTest(shared);
            SecondOrderDetail::SetSecondOrderCleanupFailureForTest(pointwise);
        }
        ~CleanupFlags_() {
            SharedSecondOrderDetail::SetCleanupFailureForTest(false);
            SecondOrderDetail::SetSecondOrderCleanupFailureForTest(false);
        }
    };

    template <class A_, class B_> void SameRisk(const A_& a, const B_& b) {
        ASSERT_EQ(a.Value(), b.Value());
        ASSERT_EQ(a.Gradient(), b.Gradient());
        ASSERT_EQ(a.DirectionalDerivatives(), b.DirectionalDerivatives());
        for (int row = 0; row < a.Directions().Rows(); ++row)
            for (int col = 0; col < a.Directions().Cols(); ++col)
                EXPECT_EQ(a.HessianProducts()(row, col), b.HessianProducts()(row, col));
    }

    struct KernelLifetime_ {
        int* copies_;
        int* destructions_;
        Vector_<>* sourcePoint_;
        bool owned_ = false;

        KernelLifetime_(int* copies, int* destructions, Vector_<>* point)
            : copies_(copies), destructions_(destructions), sourcePoint_(point) {}

        KernelLifetime_(const KernelLifetime_& source)
            : copies_(source.copies_), destructions_(source.destructions_), sourcePoint_(source.sourcePoint_), owned_(true) {
            ++*copies_;
            (*sourcePoint_)[0] = 100.0;
            RejectNested();
        }

        ~KernelLifetime_() {
            if (owned_) {
                ++*destructions_;
                RejectNested();
            }
        }

        static void RejectNested() {
            const Matrix_<> seed(3, 1, 1.0);
            CheckError([&] { (void)EvaluateSharedSecondOrder(square, {2.0}, seed); }, Reason::LIFECYCLE, Stage::VALIDATION);
            CheckError([&] { (void)EvaluateSecondOrder(square, {2.0}, seed); }, Reason::LIFECYCLE, Stage::VALIDATION);
        }

        template <class T_> T_ operator()(const Vector_<T_>& x) const { return x[0] * 0x1p56; }
    };
} // namespace

TEST(AADSharedSecondOrderTest, TestOwningRequestSharesOneGraphAcrossDirectionBlocks) {
    Vector_<> point{2.0, 3.0};
    Matrix_<> directions(4, 2, 0.0);
    directions(0, 0) = 1.0;
    directions(1, 1) = -1.0;
    directions(2, 0) = 2.0;
    directions(2, 1) = 3.0;
    directions(3, 1) = -0.0;
    const auto kernel = [](const auto& x) { return x[0] * x[0] * x[1]; };
    const auto risk = EvaluateSharedSecondOrder(kernel, point, directions);
    point.Fill(0.0);
    directions.Fill(0.0);

    ASSERT_DOUBLE_EQ(risk.Value(), 12.0);
    ASSERT_EQ(risk.Point(), (Vector_<>{2.0, 3.0}));
    ASSERT_EQ(risk.Gradient(), (Vector_<>{12.0, 4.0}));
    ASSERT_EQ(risk.DirectionalDerivatives(), (Vector_<>{12.0, -4.0, 36.0, 0.0}));
    ASSERT_DOUBLE_EQ(risk.HessianProducts()(0, 0), 6.0);
    ASSERT_DOUBLE_EQ(risk.HessianProducts()(0, 1), 4.0);
    ASSERT_DOUBLE_EQ(risk.HessianProducts()(1, 0), -4.0);
    ASSERT_DOUBLE_EQ(risk.HessianProducts()(2, 0), 24.0);
    ASSERT_DOUBLE_EQ(risk.HessianProducts()(2, 1), 8.0);
    ASSERT_TRUE(std::signbit(risk.Directions()(3, 1)));
    ASSERT_FALSE(std::signbit(risk.HessianProducts()(3, 1)));
    ASSERT_EQ(risk.Execution().callbackEvaluations_, 1U);
    ASSERT_EQ(risk.Execution().sharedRecordings_, 1U);
    ASSERT_EQ(risk.Execution().sharedTangentSweeps_, 2U);
    ASSERT_EQ(risk.Execution().sharedReverseSweeps_, 2U);
    ASSERT_EQ(risk.Execution().replayDirections_, 0U);
}

TEST(AADSharedSecondOrderTest, TestTwoDirectionsShareOneCompensatedSweepPair) {
    Matrix_<> directions(2, 2, 0.0);
    directions(0, 0) = 1.0;
    directions(1, 0) = -0.25;
    directions(1, 1) = 2.0;
    const auto kernel = [](const auto& x) { return x[0] * x[0] * x[1]; };
    const auto risk = EvaluateSharedSecondOrder(kernel, {2.0, 3.0}, directions);
    SameRisk(risk, EvaluateSecondOrder(kernel, {2.0, 3.0}, directions));
    ASSERT_EQ(risk.Execution().sharedRecordings_, 1U);
    ASSERT_EQ(risk.Execution().sharedTangentSweeps_, 1U);
    ASSERT_EQ(risk.Execution().sharedReverseSweeps_, 1U);
    ASSERT_EQ(risk.Execution().replayDirections_, 0U);
    ASSERT_EQ(SharedSecondOrderDetail::LastLogicalPeak(), 2 * sizeof(SharedSecondOrderDetail::Node_) + 5 * 10 * sizeof(double));
}

TEST(AADSharedSecondOrderTest, TestLinearEdgesPreserveRepeatedOperandOrderAcrossBlocks) {
    Matrix_<> seeds(5, 2, 0.0);
    for (int i = 0; i < seeds.Rows(); ++i) {
        seeds(i, 0) = i - 2;
        seeds(i, 1) = 1 - i;
    }
    const auto kernel = [](const auto& x) {
        return (x[0] + x[1]) * (x[0] - x[1]) + (x[0] + x[0]) * (x[1] - x[1]);
    };
    const auto risk = EvaluateSharedSecondOrder(kernel, {3.0, 2.0}, seeds);
    ASSERT_EQ(risk.Gradient(), (Vector_<>{6.0, -4.0}));
    for (int i = 0; i < seeds.Rows(); ++i) {
        ASSERT_DOUBLE_EQ(risk.DirectionalDerivatives()[i], 6.0 * seeds(i, 0) - 4.0 * seeds(i, 1));
        ASSERT_DOUBLE_EQ(risk.HessianProducts()(i, 0), 2.0 * seeds(i, 0));
        ASSERT_DOUBLE_EQ(risk.HessianProducts()(i, 1), -2.0 * seeds(i, 1));
    }
    ASSERT_EQ(risk.Execution().replayDirections_, 0u);
}

TEST(AADSharedSecondOrderTest, TestSubtractProductMatchesSeparateOperationsForAliasedAndPassiveInputs) {
    const Vector_<> point{2.25, -0.875};
    Matrix_<> seeds(5, 2, 0.0);
    seeds(0, 0) = 1.0;
    seeds(1, 1) = 1.0;
    seeds(3, 0) = -0.75;
    seeds(4, 0) = -1.5;
    seeds(4, 1) = 0.875;
    const auto kernel = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        const auto a = RecordSubtractProduct(x[0], x[0], x[1]);
        const auto b = RecordSubtractProduct(x[1], x[0], x[0]);
        return RecordSubtractProduct(Number(2.0), a, b) * RecordSubtractProduct(a, Number(0.5), x[1]) +
               RecordSubtractProduct(b, x[1], Number(0.125));
    };
    const auto risk = EvaluateSharedSecondOrder(kernel, point, seeds);
    SameRisk(risk, EvaluateSecondOrder(kernel, point, seeds));
    ASSERT_EQ(risk.Execution().sharedTangentSweeps_, 2U);
    ASSERT_EQ(risk.Execution().sharedReverseSweeps_, 2U);
    ASSERT_EQ(risk.Execution().replayDirections_, 0U);
}

TEST(AADSharedSecondOrderTest, TestSubtractProductChecksIntermediateBeforeCancellation) {
    const Vector_<> point{0x1p48, 0x1p25, 0x1p24};
    const Matrix_<> seeds(2, 3, 1.0);
    const auto kernel = [](const auto& x) { return RecordSubtractProduct(x[0], x[1], x[2]); };
    const auto risk = EvaluateSharedSecondOrder(kernel, point, seeds);
    SameRisk(risk, EvaluateSecondOrder(kernel, point, seeds));
    ASSERT_EQ(risk.Execution().sharedTangentSweeps_, 0U);
    ASSERT_EQ(risk.Execution().replayDirections_, 2U);
    ASSERT_EQ(risk.Execution().pointwiseSafePathActivations_, 2U);
}

TEST(AADSharedSecondOrderTest, TestReplayStartsOnlyForProtectionAndPreservesPointwiseRetention) {
    std::async(std::launch::async, [] {
        const Vector_<> point{2.0};
        const Matrix_<> regular(6, 1, 1.0);
        const auto nativeCold = EvaluateSecondOrder(largeGraph, point, regular).Execution();
        const auto nativeHot = EvaluateSecondOrder(largeGraph, point, regular).Execution();
        ASSERT_GT(nativeCold.peakTapeBytes_, nativeHot.peakTapeBytes_);
        ASSERT_GT(EvaluateSharedSecondOrder(largeGraph, point, regular).Execution().retainedTapeBytes_, 0U);

        for (int row : {0, 5}) {
            auto forced = regular;
            forced(row, 0) = 0x1p56;
            const auto risk = EvaluateSharedSecondOrder(square, point, forced);
            const auto& work = risk.Execution();
            EXPECT_EQ(work.replayDirections_, 6U);
            EXPECT_EQ(work.sharedTangentSweeps_, row == 0 ? 0U : 1U);
            EXPECT_EQ(work.sharedReverseSweeps_, row == 0 ? 0U : 1U);
            EXPECT_EQ(work.pointwiseRecordings_, 6U);
            EXPECT_EQ(work.pointwiseReverseSweeps_, 6U);
            EXPECT_EQ(work.pointwiseSafePathActivations_, 6U);
            EXPECT_EQ(work.callbackEvaluations_, work.pointwiseRecordings_ + 1);
            EXPECT_EQ(work.retainedTapeBytes_, 0U);
            EXPECT_DOUBLE_EQ(risk.HessianProducts()(row, 0), 0x1p57);
            EXPECT_DOUBLE_EQ(risk.HessianProducts()((row + 1) % 6, 0), 2.0);
            EXPECT_EQ(EvaluateSecondOrder(largeGraph, point, regular).Execution().peakTapeBytes_, nativeHot.peakTapeBytes_);
        }

        const auto forceRecording = [](const auto& x) { return x[0] * 0x1p56; };
        const auto graphReplay = EvaluateSharedSecondOrder(forceRecording, point, regular);
        EXPECT_EQ(graphReplay.Execution().sharedRecordings_, 1U);
        EXPECT_EQ(graphReplay.Execution().sharedTangentSweeps_, 0U);
        EXPECT_EQ(graphReplay.Execution().callbackEvaluations_, 7U);
        EXPECT_EQ(graphReplay.Execution().pointwiseSafePathActivations_, 6U);
        EXPECT_DOUBLE_EQ(graphReplay.Gradient()[0], 0x1p56);
        CheckError([&] { (void)EvaluateSharedSecondOrder(forceRecording, point, regular, {{}, 512}); },
                   Reason::BUDGET_EXCEEDED, Stage::RECORDING, 0);
        EXPECT_EQ(EvaluateSecondOrder(largeGraph, point, regular).Execution().peakTapeBytes_, nativeHot.peakTapeBytes_);
    }).get();
}

TEST(AADSharedSecondOrderTest, TestHotInputAdmissionAndExactColdAndHotCaps) {
    std::async(std::launch::async, [] {
        const Vector_<> point{2.0};
        const Matrix_<> seed(3, 1, 1.0);
        const auto payload = SecondOrderPayloadBytes(point.size(), seed.Rows());
        const auto cold = EvaluateSharedSecondOrder(largeGraph, point, seed, {payload, {}}).Execution().peakTapeBytes_;
        const auto hot = EvaluateSharedSecondOrder(largeGraph, point, seed).Execution().peakTapeBytes_;
        ASSERT_EQ(hot, cold + sizeof(SharedSecondOrderNumber_));
        EXPECT_EQ(EvaluateSharedSecondOrder(largeGraph, point, seed, {{}, hot}).Execution().peakTapeBytes_, hot);
        EXPECT_EQ(EvaluateSharedSecondOrder(largeGraph, point, seed, {{}, hot - 1}).Execution().peakTapeBytes_, cold);
        EXPECT_EQ(EvaluateSharedSecondOrder(largeGraph, point, seed, {{}, cold}).Execution().peakTapeBytes_, cold);
        CheckError([&] { (void)EvaluateSharedSecondOrder(largeGraph, point, seed, {{}, cold - 1}); },
                   Reason::BUDGET_EXCEEDED, Stage::REVERSE);
        CheckError([&] { (void)EvaluateSharedSecondOrder(largeGraph, point, seed, {payload - 1, {}}); },
                   Reason::BUDGET_EXCEEDED, Stage::VALIDATION);
        CheckError([&] { (void)EvaluateSharedSecondOrder(square, point, Matrix_<>(1, 1, 1.0)); },
                   Reason::INVALID_INPUT, Stage::VALIDATION);
    }).get();
}

TEST(AADSharedSecondOrderTest, TestTwoDirectionsKeepSingleLaneBudgetAndReportActualSweeps) {
    std::async(std::launch::async, [] {
        const Vector_<> point(15, 2.0);
        Matrix_<> seeds(2, 15, 0.0);
        seeds(0, 0) = 1.0;
        seeds(1, 0) = -0.5;
        const auto evaluate = [&](size_t cap) { return EvaluateSharedSecondOrder(identity, point, seeds, {{}, cap}); };
        const auto slotBytes = (point.size() + 1) * sizeof(double);
        const auto paired = evaluate(10 * slotBytes);
        ASSERT_EQ(paired.Execution().sharedTangentSweeps_, 1U);
        ASSERT_EQ(paired.Execution().sharedReverseSweeps_, 1U);
        ASSERT_EQ(paired.Execution().peakTapeBytes_, 10 * slotBytes);

        const auto single = evaluate(6 * slotBytes);
        SameRisk(single, paired);
        ASSERT_EQ(single.Execution().sharedTangentSweeps_, 2U);
        ASSERT_EQ(single.Execution().sharedReverseSweeps_, 2U);
        ASSERT_EQ(single.Execution().peakTapeBytes_, 6 * slotBytes);
        ASSERT_EQ(single.Execution().replayDirections_, 0U);
        CheckError([&] { (void)evaluate(6 * slotBytes - 1); }, Reason::BUDGET_EXCEEDED, Stage::REVERSE);
    }).get();
}

TEST(AADSharedSecondOrderTest, TestRetainedPairAllowsLargerPropagationWithinCap) {
    const auto check = [](int inputs, int rows, size_t cap, size_t width, size_t sweeps) {
        std::async(std::launch::async, [=] {
            SCOPED_TRACE(cap);
            SCOPED_TRACE(rows);
            const SecondOrderOptions_ options{{}, cap};
            const auto first = EvaluateSharedSecondOrder(identity, Vector_<>(15, 2.0), Matrix_<>(2, 15, 1.0), options);
            ASSERT_EQ(first.Execution().retainedTapeBytes_, 16 * 10 * sizeof(double));
            const auto next = EvaluateSharedSecondOrder(identity, Vector_<>(inputs, 2.0), Matrix_<>(rows, inputs, 1.0), options);
            const auto& work = next.Execution();
            const auto recording = first.Execution().retainedTapeBytes_ + inputs * sizeof(SharedSecondOrderNumber_);
            const auto propagation = (inputs + 1) * width * sizeof(double);
            ASSERT_EQ(work.callbackEvaluations_, 1U);
            ASSERT_EQ(work.sharedTangentSweeps_, sweeps);
            ASSERT_EQ(work.sharedReverseSweeps_, sweeps);
            ASSERT_EQ(work.peakTapeBytes_, std::max(recording, propagation));
            ASSERT_EQ(work.retainedTapeBytes_, propagation);
            ASSERT_EQ(next.DirectionalDerivatives(), Vector_<>(rows, 1.0));
        }).get();
    };
    check(27, 2, 2200, 6, 2);
    check(27, 2, 2240, 10, 1);
    check(18, 3, 2200, 14, 1);
    check(18, 5, 2200, 14, 2);
}

TEST(AADSharedSecondOrderTest, TestRetainedPairAllowsNodeGrowthWithinCap) {
    for (int rows : {2, 3, 5}) {
        std::async(std::launch::async, [rows] {
            SCOPED_TRACE(rows);
            const SecondOrderOptions_ options{{}, 3000};
            const auto first = EvaluateSharedSecondOrder(identity, Vector_<>(15, 2.0), Matrix_<>(2, 15, 1.0), options);
            ASSERT_EQ(first.Execution().retainedTapeBytes_, 16 * 10 * sizeof(double));
            const auto next = EvaluateSharedSecondOrder(square, {2.0}, Matrix_<>(rows, 1, 1.0), options);
            const auto& work = next.Execution();
            ASSERT_EQ(work.callbackEvaluations_, 1U);
            ASSERT_EQ(work.sharedRecordings_, 1U);
            ASSERT_EQ(work.sharedTangentSweeps_, rows == 5 ? 2U : 1U);
            ASSERT_EQ(work.sharedReverseSweeps_, work.sharedTangentSweeps_);
            ASSERT_EQ(work.peakTapeBytes_, 64 * (sizeof(SharedSecondOrderDetail::Node_) + sizeof(double)));
            ASSERT_EQ(work.retainedTapeBytes_, work.peakTapeBytes_);
            ASSERT_DOUBLE_EQ(next.Gradient()[0], 4.0);
            ASSERT_DOUBLE_EQ(next.HessianProducts()(rows - 1, 0), 2.0);
        }).get();
    }
}

TEST(AADSharedSecondOrderTest, TestSmallerGraphLeavesRoomForMoreInputsWithinCap) {
    const auto check = [](size_t cap, int initial, int previousNodes, int inputs, int nodes, int rows) {
        std::async(std::launch::async, [=] {
            SCOPED_TRACE(cap);
            const auto evaluate = [cap](int width, int count, int directions) {
                const auto sum = [count](const auto& x) {
                    auto value = x[0];
                    for (int i = 0; i < count; ++i)
                        value += x[0];
                    return value;
                };
                return EvaluateSharedSecondOrder(sum, Vector_<>(width, 2.0), Matrix_<>(directions, width, 1.0), {{}, cap});
            };
            ASSERT_EQ(evaluate(initial, 0, 2).Execution().sharedReverseSweeps_, 1U);
            ASSERT_EQ(evaluate(1, previousNodes, 2).Execution().sharedRecordings_, 1U);
            const auto result = evaluate(inputs, nodes, rows);
            ASSERT_EQ(result.Execution().callbackEvaluations_, 1U);
            ASSERT_LE(result.Execution().peakTapeBytes_, cap);
            ASSERT_EQ(result.DirectionalDerivatives(), Vector_<>(rows, nodes + 1.0));
            ASSERT_DOUBLE_EQ(result.Gradient()[0], nodes + 1.0);
            ASSERT_DOUBLE_EQ(result.HessianProducts()(rows - 1, 0), 0.0);
        }).get();
    };
    check(3000, 15, 1, 15, 0, 3);
    check(12000, 130, 65, 150, 50, 2);
}

TEST(AADSharedSecondOrderTest, TestStickyDomainAndHandleErrorsDoNotReplay) {
    const Matrix_<> seed(3, 1, 1.0);
    const auto caughtDomain = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        try {
            const Number unused = log(x[0]);
            (void)unused;
        } catch (const SecondOrderError_&) {
        }
        return x[0];
    };
    CheckError([&] { (void)EvaluateSharedSecondOrder(caughtDomain, {-1.0}, seed); }, Reason::OUTSIDE_DOMAIN, Stage::RECORDING);
    const auto caughtGrowth = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        try {
            const Number unused = x[0] * x[0];
            (void)unused;
        } catch (const SecondOrderError_&) {
        }
        return x[0];
    };
    CheckError([&] { (void)EvaluateSharedSecondOrder(caughtGrowth, {2.0}, seed, {{}, 64}); }, Reason::BUDGET_EXCEEDED, Stage::RECORDING);
    std::optional<SharedSecondOrderNumber_> previous;
    const auto capture = [&](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        if constexpr (std::is_same_v<Number, SharedSecondOrderNumber_>) {
            if (previous)
                return Number(*previous + x[0]);
            previous = x[0];
        }
        return x[0];
    };
    ASSERT_DOUBLE_EQ(EvaluateSharedSecondOrder(capture, {2.0}, seed).Value(), 2.0);
    const auto reject = [&] {
        CheckError([&] { (void)EvaluateSharedSecondOrder(capture, {2.0}, seed); }, Reason::LIFECYCLE, Stage::RECORDING);
    };
    reject();
    std::async(std::launch::async, reject).get();
    ASSERT_DOUBLE_EQ(EvaluateSharedSecondOrder(square, {2.0}, seed).Value(), 4.0);
}

TEST(AADSharedSecondOrderTest, TestOwnedKernelCopyAndDestructionStayInsideExclusion) {
    Vector_<> point{2.0};
    const Matrix_<> seed(3, 1, 1.0);
    int copies = 0, destructions = 0;
    const KernelLifetime_ kernel(&copies, &destructions, &point);
    const auto risk = EvaluateSharedSecondOrder(kernel, point, seed);
    ASSERT_EQ(copies, 1);
    ASSERT_EQ(destructions, 1);
    ASSERT_EQ(point[0], 100.0);
    ASSERT_EQ(risk.Point()[0], 2.0);
    ASSERT_DOUBLE_EQ(risk.Value(), 0x1p57);
    ASSERT_EQ(risk.Execution().replayDirections_, 3U);
    ASSERT_EQ(risk.Execution().callbackEvaluations_, 4U);
}

TEST(AADSharedSecondOrderTest, TestCleanupPreservesPrimaryExceptionAndRecoversBothRoutes) {
    struct UserFailure_ {};
    const Matrix_<> seed(3, 1, 1.0);
    const auto fail = [](const auto& x) {
        throw UserFailure_{};
        return x[0];
    };
    const auto replay = [](const auto& x) { return x[0] * 0x1p56; };
    {
        const CleanupFlags_ flags(true, true);
        CheckError([&] { (void)EvaluateSharedSecondOrder(square, {2.0}, seed); }, Reason::LIFECYCLE, Stage::CLEANUP);
        EXPECT_THROW((void)EvaluateSharedSecondOrder(fail, {2.0}, seed), UserFailure_);
        CheckError([&] { (void)EvaluateSharedSecondOrder(replay, {2.0}, seed); }, Reason::LIFECYCLE, Stage::CLEANUP);
        CheckError([&] { (void)EvaluateSharedSecondOrder(replay, {2.0}, seed, {{}, 512}); },
                   Reason::BUDGET_EXCEEDED, Stage::RECORDING, 0);
    }
    ASSERT_DOUBLE_EQ(EvaluateSharedSecondOrder(square, {2.0}, seed).Value(), 4.0);
    ASSERT_DOUBLE_EQ(EvaluateSecondOrder(square, {2.0}, seed).Value(), 4.0);
}

TEST(AADSharedSecondOrderTest, TestTailCancellationAndTrueOverflowMatchPointwise) {
    const Matrix_<> seed(3, 1, 1.0);
    const auto tail = [](const auto& x) { return erfc(x[0]) * 1e308; };
    SameRisk(EvaluateSharedSecondOrder(tail, {28.0}, seed), EvaluateSecondOrder(tail, {28.0}, seed));
    const auto cancellation = [](const auto& x) { return (x[0] + 1e16) - 1e16; };
    SameRisk(EvaluateSharedSecondOrder(cancellation, {0.5}, seed), EvaluateSecondOrder(cancellation, {0.5}, seed));
    const auto overflow = [](const auto& x) { return x[0] * 1e308; };
    CheckError([&] { (void)EvaluateSharedSecondOrder(overflow, {2.0}, seed); }, Reason::NUMERICAL_FAILURE, Stage::RECORDING, 0);
}

TEST(AADSharedSecondOrderTest, TestLateCancellationReplaysEachNonzeroDirectionOnce) {
    const auto kernel = [](const auto& x) { return (log(x[0]) - x[1]) * x[2] * 0x1p40; };
    const Vector_<> point{3.0, std::log(3.0), 0.0};
    Matrix_<> directions(2, 3, 0.0);
    directions(0, 2) = 1.0;
    directions(1, 0) = 3.0;
    directions(1, 1) = 1.0;

    const auto result = EvaluateSharedSecondOrder(kernel, point, directions);

    ASSERT_DOUBLE_EQ(result.Value(), 0.0);
    ASSERT_EQ(result.Gradient(), (Vector_<>{0.0, 0.0, 0.0}));
    ASSERT_EQ(result.DirectionalDerivatives(), (Vector_<>{0.0, 0.0}));
    const auto& products = result.HessianProducts();
    ASSERT_DOUBLE_EQ(products(0, 0), 0x1p40 / 3.0);
    ASSERT_DOUBLE_EQ(products(0, 1), -0x1p40);
    ASSERT_DOUBLE_EQ(products(0, 2), 0.0);
    ASSERT_DOUBLE_EQ(products(1, 0), 0.0);
    ASSERT_DOUBLE_EQ(products(1, 1), 0.0);
    ASSERT_DOUBLE_EQ(products(1, 2), 0.0);

    const auto& work = result.Execution();
    ASSERT_EQ(work.sharedRecordings_, 1U);
    ASSERT_EQ(work.sharedTangentSweeps_, 1U);
    ASSERT_EQ(work.sharedReverseSweeps_, 0U);
    ASSERT_EQ(work.replayDirections_, 2U);
    ASSERT_EQ(work.pointwiseRecordings_, 2U);
    ASSERT_EQ(work.pointwiseReverseSweeps_, 2U);
    ASSERT_EQ(work.pointwiseSafePathActivations_, 2U);
    ASSERT_EQ(work.callbackEvaluations_, 3U);
}

TEST(AADSharedSecondOrderTest, TestDirectReplayRejectsADifferentPrice) {
    const auto kernel = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        if constexpr (std::is_same_v<Number, SharedSecondOrderNumber_>)
            return x[0];
        else
            return Number(x[0] + 1.0);
    };
    Matrix_<> directions(2, 1, 1.0);
    directions(0, 0) = 0x1p56;

    CheckError([&] { (void)EvaluateSharedSecondOrder(kernel, {2.0}, directions); }, Reason::NUMERICAL_FAILURE, Stage::RECORDING, 0);
}

TEST(AADSharedSecondOrderTest, TestReplayPreservesProductResidualBeforeCancellation) {
    const Vector_<> point{0x1p-6, 0.0};
    const auto kernel = [](const auto& x) { return (log(x[0]) - (0x1p27 + 1.0) * x[1]) * 0x1p-12; };
    for (int scale : {0, -15}) {
        Matrix_<> directions(2, 2, 0.0);
        directions(0, 0) = std::ldexp(0x1p48, scale);
        directions(0, 1) = std::ldexp(0x1p27 - 1.0, scale);
        directions(1, 1) = -0.0;
        const auto result = EvaluateSharedSecondOrder(kernel, point, directions);
        EXPECT_DOUBLE_EQ(result.Value(), std::log(point[0]) * 0x1p-12);
        EXPECT_EQ(result.Gradient(), (Vector_<>{0x1p-6, -(0x1p27 + 1.0) * 0x1p-12}));
        EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{std::ldexp(0x1p-12, scale), 0.0}));
        EXPECT_DOUBLE_EQ(result.HessianProducts()(0, 0), -directions(0, 0));
        EXPECT_DOUBLE_EQ(result.HessianProducts()(0, 1), 0.0);
        EXPECT_DOUBLE_EQ(result.HessianProducts()(1, 0), 0.0);
        EXPECT_DOUBLE_EQ(result.HessianProducts()(1, 1), 0.0);
        EXPECT_TRUE(std::signbit(result.Directions()(1, 1)));
        EXPECT_FALSE(std::signbit(result.DirectionalDerivatives()[1]));

        const auto& work = result.Execution();
        EXPECT_EQ(work.callbackEvaluations_, 3U);
        EXPECT_EQ(work.sharedRecordings_, 1U);
        EXPECT_EQ(work.sharedTangentSweeps_, 1U);
        EXPECT_EQ(work.sharedReverseSweeps_, 0U);
        EXPECT_EQ(work.replayDirections_, 2U);
        EXPECT_EQ(work.pointwiseRecordings_, 2U);
        EXPECT_EQ(work.pointwiseReverseSweeps_, 2U);
        EXPECT_EQ(work.pointwiseSafePathActivations_, 1U);
        EXPECT_EQ(work.retainedTapeBytes_, 0U);
    }
}

TEST(AADSharedSecondOrderTest, TestCancellationReplayUsesResidualAcrossScales) {
    constexpr double factor = 0x1p27 + 1.0;
    const auto check = [&](int k, int pointExponent, int priceExponent, double sign) {
        SCOPED_TRACE(k);
        const Vector_<> point{std::ldexp(1.0, pointExponent), 0.0};
        const double priceScale = std::ldexp(1.0, priceExponent);
        const auto kernel = [=](const auto& x) { return (log(x[0]) - factor * x[1]) * priceScale; };
        Matrix_<> directions(2, 2, 0.0);
        directions(0, 0) = sign * std::ldexp(1.0, k + pointExponent);
        directions(0, 1) = sign * std::ldexp(0x1p27 - 1.0, k - 54);
        directions(1, 1) = -0.0;
        const auto result = EvaluateSharedSecondOrder(kernel, point, directions);
        EXPECT_DOUBLE_EQ(result.Value(), std::log(point[0]) * priceScale);
        EXPECT_EQ(result.Gradient(), (Vector_<>{std::ldexp(priceScale, -pointExponent), -factor * priceScale}));
        EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{sign * std::ldexp(priceScale, k - 54), 0.0}));
        EXPECT_DOUBLE_EQ(result.HessianProducts()(0, 0), -sign * std::ldexp(priceScale, k - pointExponent));
        EXPECT_DOUBLE_EQ(result.HessianProducts()(0, 1), 0.0);
        EXPECT_DOUBLE_EQ(result.HessianProducts()(1, 0), 0.0);
        EXPECT_DOUBLE_EQ(result.HessianProducts()(1, 1), 0.0);
        EXPECT_TRUE(std::signbit(result.Directions()(1, 1)));
        EXPECT_FALSE(std::signbit(result.DirectionalDerivatives()[1]));

        const auto& work = result.Execution();
        EXPECT_EQ(work.callbackEvaluations_, 3U);
        EXPECT_EQ(work.sharedRecordings_, 1U);
        EXPECT_EQ(work.sharedTangentSweeps_, 1U);
        EXPECT_EQ(work.sharedReverseSweeps_, 0U);
        EXPECT_EQ(work.replayDirections_, 2U);
        EXPECT_EQ(work.pointwiseRecordings_, 2U);
        EXPECT_EQ(work.pointwiseReverseSweeps_, 2U);
        EXPECT_EQ(work.pointwiseSafePathActivations_, 1U);
        EXPECT_EQ(work.retainedTapeBytes_, 0U);
    };
    for (int k : {27, 28, 29})
        check(k, -24, 24 - k, 1.0);
    for (int k : {-600, -80, 0, 40})
        check(k, 0, 0, -1.0);
}

TEST(AADSharedSecondOrderTest, TestReverseProductPreservesTangentResidual) {
    const Vector_<> point{0x1p-24, 0.0, 0.0};
    const double baseLog = std::log(point[0]);
    const auto kernel = [baseLog](const auto& x) {
        return x[2] * (log(x[0]) - baseLog) - x[2] * ((0x1p27 + 1.0) * x[1]);
    };
    Matrix_<> directions(2, 3, 0.0);
    directions(0, 0) = 0x1p24;
    directions(0, 1) = (0x1p27 - 1.0) * 0x1p-6;
    directions(1, 2) = -0.0;
    const auto result = EvaluateSharedSecondOrder(kernel, point, directions);

    EXPECT_EQ(result.Value(), 0.0);
    EXPECT_EQ(result.Gradient(), (Vector_<>{0.0, 0.0, 0.0}));
    EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{0.0, 0.0}));
    EXPECT_EQ(result.HessianProducts()(0, 0), 0.0);
    EXPECT_EQ(result.HessianProducts()(0, 1), 0.0);
    EXPECT_EQ(result.HessianProducts()(0, 2), 0x1p-6);
    EXPECT_FALSE(std::signbit(result.Value()));
    EXPECT_TRUE(std::signbit(result.Directions()(1, 2)));
    EXPECT_FALSE(std::signbit(result.DirectionalDerivatives()[0]));
    EXPECT_FALSE(std::signbit(result.DirectionalDerivatives()[1]));
    for (int col = 0; col < directions.Cols(); ++col) {
        EXPECT_FALSE(std::signbit(result.Gradient()[col]));
        EXPECT_EQ(result.HessianProducts()(1, col), 0.0);
        EXPECT_FALSE(std::signbit(result.HessianProducts()(1, col)));
    }
    EXPECT_FALSE(std::signbit(result.HessianProducts()(0, 0)));
    EXPECT_FALSE(std::signbit(result.HessianProducts()(0, 1)));
    const auto& work = result.Execution();
    EXPECT_EQ(work.callbackEvaluations_, 1U);
    EXPECT_EQ(work.sharedRecordings_, 1U);
    EXPECT_EQ(work.sharedTangentSweeps_, 1U);
    EXPECT_EQ(work.sharedReverseSweeps_, 1U);
    EXPECT_EQ(work.replayDirections_, 0U);
    EXPECT_EQ(work.pointwiseRecordings_, 0U);
    EXPECT_EQ(work.pointwiseReverseSweeps_, 0U);
    EXPECT_EQ(work.pointwiseSafePathActivations_, 0U);
}

TEST(AADSharedSecondOrderTest, TestReverseResidualThroughInternalRepeatedOperand) {
    const Vector_<> point{0x1p-24, 0.0, 0.5};
    const double baseLog = std::log(point[0]);
    const auto kernel = [baseLog](const auto& x) {
        const auto scale = x[2] * x[2] - 0.25;
        return scale * (log(x[0]) - baseLog) - scale * ((0x1p27 + 1.0) * x[1]);
    };
    Matrix_<> directions(2, 3, 0.0);
    directions(0, 0) = 0x1p24 - 0x1p-28;
    directions(0, 1) = (0x1p27 - 1.0) * 0x1p-6;
    const auto result = EvaluateSharedSecondOrder(kernel, point, directions);

    EXPECT_EQ(result.Value(), 0.0);
    EXPECT_EQ(result.Gradient(), (Vector_<>{0.0, 0.0, 0.0}));
    EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{0.0, 0.0}));
    EXPECT_EQ(result.HessianProducts()(0, 0), 0.0);
    EXPECT_EQ(result.HessianProducts()(0, 1), 0.0);
    EXPECT_EQ(result.HessianProducts()(0, 2), -3.0 * 0x1p-6);
    for (int col = 0; col < directions.Cols(); ++col) {
        EXPECT_EQ(result.HessianProducts()(1, col), 0.0);
        EXPECT_FALSE(std::signbit(result.HessianProducts()(1, col)));
    }
    const auto& work = result.Execution();
    EXPECT_EQ(work.callbackEvaluations_, 1U);
    EXPECT_EQ(work.sharedRecordings_, 1U);
    EXPECT_EQ(work.sharedTangentSweeps_, 1U);
    EXPECT_EQ(work.sharedReverseSweeps_, 1U);
    EXPECT_EQ(work.replayDirections_, 0U);
    EXPECT_EQ(work.pointwiseRecordings_, 0U);
}

TEST(AADSharedSecondOrderTest, TestCurvatureUsesOrdinaryAdjointResidual) {
    constexpr double spot = 0x1p-24;
    const double baseLog = std::log(spot);
    const auto kernel = [baseLog](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        const Number a = log(x[0]) - baseLog;
        const Number q = a * a;
        const Number l = 0x1p27 * q;
        const Number r = (0x1p27 + 1.0) * q;
        return 0x1p21 * l - ((0x1p27 - 1.0) * 0x1p-6) * r;
    };
    Matrix_<> directions(2, 1);
    directions(0, 0) = 16.0;
    directions(1, 0) = -0.0;
    const auto result = EvaluateSharedSecondOrder(kernel, {spot}, directions);

    EXPECT_EQ(result.Value(), 0.0);
    EXPECT_EQ(result.Gradient(), (Vector_<>{0.0}));
    EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{0.0, 0.0}));
    EXPECT_EQ(result.HessianProducts()(0, 0), 0x1p47);
    EXPECT_EQ(result.HessianProducts()(1, 0), 0.0);
    EXPECT_TRUE(std::signbit(result.Directions()(1, 0)));
    EXPECT_FALSE(std::signbit(result.DirectionalDerivatives()[1]));
    EXPECT_FALSE(std::signbit(result.HessianProducts()(1, 0)));
    const auto& work = result.Execution();
    EXPECT_EQ(work.callbackEvaluations_, 1U);
    EXPECT_EQ(work.sharedRecordings_, 1U);
    EXPECT_EQ(work.sharedTangentSweeps_, 1U);
    EXPECT_EQ(work.sharedReverseSweeps_, 1U);
    EXPECT_EQ(work.replayDirections_, 0U);
    EXPECT_EQ(work.pointwiseSafePathActivations_, 0U);
}

TEST(AADSharedSecondOrderTest, TestCurvatureCarriesAdjointLowLimbIntoHvpAccumulation) {
    const auto kernel = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        const Number left = x[0] * x[0];
        const Number right = (0x1p27 + 1.0) * Number(x[0] * x[0]);
        return left - ((0x1p27 - 1.0) * 0x1p-54) * right;
    };
    Matrix_<> directions(2, 1);
    directions(0, 0) = 0.5;
    directions(1, 0) = -0.5;
    const auto result = EvaluateSharedSecondOrder(kernel, {0.0}, directions);

    EXPECT_EQ(result.Value(), 0.0);
    EXPECT_EQ(result.Gradient(), (Vector_<>{0.0}));
    EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{0.0, 0.0}));
    EXPECT_EQ(result.HessianProducts()(0, 0), 0x1p-54);
    EXPECT_EQ(result.HessianProducts()(1, 0), -0x1p-54);
    EXPECT_EQ(result.Execution().sharedRecordings_, 1U);
    EXPECT_EQ(result.Execution().sharedTangentSweeps_, 1U);
    EXPECT_EQ(result.Execution().sharedReverseSweeps_, 1U);
    EXPECT_EQ(result.Execution().replayDirections_, 0U);
}

TEST(AADSharedSecondOrderTest, TestSeedProtectionCoversEveryNonzeroDirection) {
    const auto kernel = [](const auto& x) { return (x[0] + x[1]) - x[2]; };
    for (int large : {0, 1}) {
        SCOPED_TRACE(large);
        const int small = 1 - large;
        Matrix_<> directions(2, 3, 0.0);
        directions(large, 0) = 0x1p56;
        directions(small, 0) = directions(small, 2) = 1.0;
        directions(small, 1) = 0x1p-54;
        const auto result = EvaluateSharedSecondOrder(kernel, {0.0, 0.0, 0.0}, directions);

        EXPECT_EQ(result.Value(), 0.0);
        EXPECT_EQ(result.Gradient(), (Vector_<>{1.0, 1.0, -1.0}));
        EXPECT_EQ(result.DirectionalDerivatives()[large], 0x1p56);
        EXPECT_EQ(result.DirectionalDerivatives()[small], 0x1p-54);
        for (int row = 0; row < directions.Rows(); ++row)
            for (int col = 0; col < directions.Cols(); ++col) {
                EXPECT_EQ(result.HessianProducts()(row, col), 0.0);
                EXPECT_FALSE(std::signbit(result.HessianProducts()(row, col)));
            }
        const auto& work = result.Execution();
        EXPECT_EQ(work.callbackEvaluations_, 3U);
        EXPECT_EQ(work.sharedRecordings_, 1U);
        EXPECT_EQ(work.sharedTangentSweeps_, 0U);
        EXPECT_EQ(work.sharedReverseSweeps_, 0U);
        EXPECT_EQ(work.replayDirections_, 2U);
        EXPECT_EQ(work.pointwiseRecordings_, 2U);
        EXPECT_EQ(work.pointwiseReverseSweeps_, 2U);
        EXPECT_EQ(work.pointwiseSafePathActivations_, 2U);
    }
}

TEST(AADSharedSecondOrderTest, TestReplayGradientIsIndependentOfZeroDirectionPosition) {
    const auto kernel = [](const auto& x) {
        using Number = std::decay_t<decltype(x[0])>;
        const Number l = 0x1p27 * x[0];
        const Number r = (0x1p27 + 1.0) * x[0];
        return 0x1p21 * l - ((0x1p27 - 1.0) * 0x1p-6) * r;
    };
    for (int zero : {0, 1}) {
        SCOPED_TRACE(zero);
        Matrix_<> directions(2, 1);
        directions(zero, 0) = -0.0;
        directions(1 - zero, 0) = 0x1p56;
        const auto result = EvaluateSharedSecondOrder(kernel, {0.0}, directions);

        EXPECT_EQ(result.Value(), 0.0);
        EXPECT_EQ(result.Gradient(), (Vector_<>{0x1p-6}));
        EXPECT_EQ(result.DirectionalDerivatives()[1 - zero], 0x1p50);
        EXPECT_EQ(result.DirectionalDerivatives()[zero], 0.0);
        EXPECT_EQ(result.HessianProducts()(0, 0), 0.0);
        EXPECT_EQ(result.HessianProducts()(1, 0), 0.0);
        EXPECT_TRUE(std::signbit(result.Directions()(zero, 0)));
        EXPECT_FALSE(std::signbit(result.DirectionalDerivatives()[zero]));
        EXPECT_FALSE(std::signbit(result.HessianProducts()(zero, 0)));
        const auto& work = result.Execution();
        EXPECT_EQ(work.callbackEvaluations_, 3U);
        EXPECT_EQ(work.sharedRecordings_, 1U);
        EXPECT_EQ(work.sharedTangentSweeps_, 0U);
        EXPECT_EQ(work.sharedReverseSweeps_, 0U);
        EXPECT_EQ(work.replayDirections_, 2U);
        EXPECT_EQ(work.pointwiseRecordings_, 2U);
        EXPECT_EQ(work.pointwiseReverseSweeps_, 2U);
        EXPECT_EQ(work.pointwiseSafePathActivations_, 1U);
    }
}

TEST(AADSharedSecondOrderTest, TestAllZeroReplayProtectsTheGradient) {
    const auto kernel = [](const auto& x) { return x[0] * 0x1p56; };
    const Matrix_<> directions(2, 1, -0.0);

    const auto result = EvaluateSharedSecondOrder(kernel, {2.0}, directions);

    ASSERT_DOUBLE_EQ(result.Value(), 0x1p57);
    ASSERT_EQ(result.Gradient(), (Vector_<>{0x1p56}));
    for (int row = 0; row < directions.Rows(); ++row) {
        ASSERT_TRUE(std::signbit(result.Directions()(row, 0)));
        ASSERT_DOUBLE_EQ(result.DirectionalDerivatives()[row], 0.0);
        ASSERT_FALSE(std::signbit(result.DirectionalDerivatives()[row]));
        ASSERT_DOUBLE_EQ(result.HessianProducts()(row, 0), 0.0);
        ASSERT_FALSE(std::signbit(result.HessianProducts()(row, 0)));
    }

    const auto& work = result.Execution();
    ASSERT_EQ(work.sharedRecordings_, 1U);
    ASSERT_EQ(work.sharedTangentSweeps_, 0U);
    ASSERT_EQ(work.replayDirections_, 2U);
    ASSERT_EQ(work.pointwiseRecordings_, 3U);
    ASSERT_EQ(work.pointwiseReverseSweeps_, 2U);
    ASSERT_EQ(work.pointwiseSafePathActivations_, 2U);
    ASSERT_EQ(work.callbackEvaluations_, 4U);
}

TEST(AADSharedSecondOrderTest, TestOrdinaryRoundingAndExactCancellationStayShared) {
    constexpr double factor = 0x1p27 + 1.0;
    constexpr double seed = (0x1p27 - 1.0) * 0x1p-54;
    const auto kernel = [factor](const auto& x) { return factor * x[0] - factor * x[1]; };
    Matrix_<> directions(3, 2, 0.0);
    directions(0, 0) = seed;
    directions(1, 0) = directions(1, 1) = seed;
    directions(2, 0) = -seed;
    const auto result = EvaluateSharedSecondOrder(kernel, {0.0, 0.0}, directions);
    EXPECT_DOUBLE_EQ(result.Value(), 0.0);
    EXPECT_EQ(result.Gradient(), (Vector_<>{factor, -factor}));
    EXPECT_EQ(result.DirectionalDerivatives(), (Vector_<>{1.0, 0.0, -1.0}));
    for (int row = 0; row < directions.Rows(); ++row)
        for (int col = 0; col < directions.Cols(); ++col)
            EXPECT_DOUBLE_EQ(result.HessianProducts()(row, col), 0.0);
    const auto& work = result.Execution();
    EXPECT_EQ(work.callbackEvaluations_, 1U);
    EXPECT_EQ(work.sharedRecordings_, 1U);
    EXPECT_EQ(work.sharedTangentSweeps_, 1U);
    EXPECT_EQ(work.sharedReverseSweeps_, 1U);
    EXPECT_EQ(work.replayDirections_, 0U);
    EXPECT_EQ(work.pointwiseRecordings_, 0U);

    const auto difference = [factor](const auto& x) { return x[0] - factor * x[1]; };
    Matrix_<> close(2, 2, 0.0);
    close(0, 0) = 0x1.0000000000001p+0;
    close(0, 1) = seed;
    const auto corrected = EvaluateSharedSecondOrder(difference, {0.0, 0.0}, close);
    EXPECT_EQ(corrected.DirectionalDerivatives(), (Vector_<>{5.0 * 0x1p-54, 0.0}));
    EXPECT_EQ(corrected.Execution().sharedTangentSweeps_, 1U);
    EXPECT_EQ(corrected.Execution().sharedReverseSweeps_, 1U);
    EXPECT_EQ(corrected.Execution().replayDirections_, 0U);
}

TEST(AADSharedSecondOrderTest, TestCaughtRecordingErrorStopsLaterOperationsBeforeTheyAppend) {
    bool attemptedLater = false;
    std::optional<TestSupport::ErrorDetails_> first;
    const auto kernel = [&](const auto& x) {
        using T_ = std::decay_t<decltype(x[0])>;
        const T_ prior = x[0] * x[0];
        if constexpr (std::is_same_v<T_, SharedSecondOrderNumber_>) {
            auto* const tape = SharedSecondOrderDetail::active;
            const auto before = tape->size_;
            EXPECT_EQ(before, 1U);
            try {
                const T_ invalid = log(x[0]);
                (void)invalid;
            } catch (const SecondOrderError_& error) {
                EXPECT_EQ(error.Reason().Switch(), Reason::OUTSIDE_DOMAIN);
                EXPECT_EQ(error.Stage().Switch(), Stage::RECORDING);
                EXPECT_FALSE(error.DirectionIndex().has_value());
                EXPECT_PRED_FORMAT2(::testing::IsSubstring, "log requires a positive operand", error.what());
                first = TestSupport::ErrorDetails(error);
            }
            EXPECT_TRUE(first.has_value());
            attemptedLater = true;
            try {
                const T_ later = x[0] * x[0];
                (void)later;
                ADD_FAILURE() << "a failed graph accepted a later operation";
            } catch (const SecondOrderError_& error) {
                EXPECT_EQ(std::optional{TestSupport::ErrorDetails(error)}, first);
            }
            EXPECT_EQ(tape->size_, before);
        }
        return prior;
    };
    const Matrix_<> directions(2, 1, 1.0);
    try {
        (void)EvaluateSharedSecondOrder(kernel, {-1.0}, directions);
        ADD_FAILURE() << "a failed graph published its result";
    } catch (const SecondOrderError_& error) {
        EXPECT_EQ(std::optional{TestSupport::ErrorDetails(error)}, first);
    }
    EXPECT_TRUE(attemptedLater);
    EXPECT_DOUBLE_EQ(EvaluateSharedSecondOrder(square, {-1.0}, directions).Value(), 1.0);
}
