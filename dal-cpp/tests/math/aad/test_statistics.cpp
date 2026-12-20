#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/platform/platform.hpp>

using namespace Dal::AAD;

TEST(AADTapeStatisticsTest, TestScalarAdditionKeepsBothUnitEdgesInNode) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ x = 2.0, y = 5.0;
    NewRecording(tape);
    Number_ result = x + x;
    result += y;
    const auto usage = MeasureTape(tape);
    ASSERT_EQ(usage.nodes_, 4U);
    ASSERT_EQ(usage.edges_, 4U);
    ASSERT_EQ(usage.liveBytes_, 4 * sizeof(TapNode_));
    ASSERT_EQ(usage.occupiedBytes_, usage.liveBytes_);
    Adjoint(result) = 3.0;
    PropagateToStart(tape);
    ASSERT_DOUBLE_EQ(Adjoint(x), 6.0);
    ASSERT_DOUBLE_EQ(Adjoint(y), 3.0);
    Clear(tape);
}

TEST(AADTapeStatisticsTest, TestScalarProductsAndAdjacentWeightedSumsUseOnlyNodes) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ x = 2.0, y = 3.0;
    NewRecording(tape);
    Number_ product = x * y;
    Number_ step = product * x + y;
    Number_ result = y - step * x;
    const auto usage = MeasureTape(tape);
    ASSERT_EQ(usage.nodes_, 5U);
    ASSERT_EQ(usage.edges_, 8U);
    ASSERT_EQ(usage.liveBytes_, 5 * sizeof(TapNode_));
    ASSERT_EQ(usage.occupiedBytes_, usage.liveBytes_);
    ASSERT_EQ(tape.edges_.OccupiedSlots(), 0U);
    for (const char* engine : {"AADET", "JIT"}) {
        const EngineScope_ scope(engine);
        ZeroAdjoints(tape);
        Adjoint(result) = 1.0;
        PropagateToStart(tape);
        ASSERT_DOUBLE_EQ(Adjoint(x), -39.0);
        ASSERT_DOUBLE_EQ(Adjoint(y), -9.0);
        ASSERT_DOUBLE_EQ(Adjoint(result), 0.0);
    }
    Clear(tape);
}

TEST(AADTapeStatisticsTest, TestInlineAliasedWeightsKeepUnitOperandOrderAcrossRewinds) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ x = 2.0;
    NewRecording(tape);
    Mark(tape);
    for (const bool first : {false, true}) {
        RewindToMark(tape);
        Number_ result;
        if (first)
            result = x + (1e16 * x - 1e16 * x);
        else
            result = (1e16 * x - 1e16 * x) + x;
        ASSERT_EQ(tape.edges_.OccupiedSlots(), 0U);
        ASSERT_EQ(std::prev(tape.nodes_.End())->NumArguments(), 3U);
        for (const auto* engine : {"JIT", "AADET"}) {
            const EngineScope_ scope(engine);
            ZeroAdjoints(tape);
            Adjoint(result) = 1.0;
            PropagateToMark(tape);
            ASSERT_EQ(Adjoint(x), first ? 0.0 : 1.0);
            PropagateToMark(tape);
            ASSERT_EQ(Adjoint(x), first ? 0.0 : 1.0);
        }
    }
    Clear(tape);
}

namespace {
    struct RootPartials_ {
        double v_, factor_, bias_;
    };

    RootPartials_ RootPartials(int shape, double v, double factor) {
        if (shape == 0)
            return {2.0 * v, 0.0, 1.0};
        if (shape == 1)
            return {factor + 1.0, v, 0.0};
        return {factor, v, 1.0};
    }
} // namespace

TEST(AADTapeStatisticsTest, TestAdjacentReverseStopsOnAliasesCancellationAndMarks) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ factor = 3.0, bias = 1.0, x = 2.0;
    NewRecording(tape);
    Number_ prefix = x * factor + bias;
    Mark(tape);
    for (int shape = 0; shape < 3; ++shape) {
        RewindToMark(tape);
        Number_ u = prefix * factor + bias;
        Number_ v = u * factor + bias;
        Number_ root;
        if (shape == 0)
            root = v * v + bias;
        else if (shape == 1)
            root = v * factor + v;
        else
            root = v * factor + bias;
        ASSERT_EQ(tape.edges_.OccupiedSlots(), 0U);
        const auto partials = RootPartials(shape, Value(v), Value(factor));
        for (const auto* engine : {"AADET", "JIT"}) {
            const EngineScope_ scope(engine);
            for (double seed : {-partials.v_, 0.5}) {
                ZeroAdjoints(tape);
                Adjoint(v) = seed;
                Adjoint(u) = 0.25;
                Adjoint(prefix) = 5.0;
                Adjoint(root) = 1.0;
                PropagateToMark(tape);
                const double dv = seed + partials.v_;
                const double du = 0.25 + dv * Value(factor);
                ASSERT_EQ(Adjoint(v), 0.0);
                ASSERT_EQ(Adjoint(u), 0.0);
                ASSERT_EQ(Adjoint(x), 0.0);
                ASSERT_EQ(Adjoint(prefix), 5.0 + du * Value(factor));
                ASSERT_EQ(Adjoint(factor), partials.factor_ + dv * Value(u) + du * Value(prefix));
                ASSERT_EQ(Adjoint(bias), partials.bias_ + dv + du);
                PropagateMarkToStart(tape);
                ASSERT_EQ(Adjoint(x), (5.0 + du * Value(factor)) * Value(factor));
            }
        }
    }
    Clear(tape);
}

TEST(AADTapeStatisticsTest, TestInlinePairSkipsBothZeroSignsWithNonfiniteWeight) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ x = 0.0, y = 2.0;
    NewRecording(tape);
    Number_ product = sqrt(x) * y;
    ASSERT_EQ(tape.edges_.OccupiedSlots(), 0U);
    for (const auto* engine : {"JIT", "AADET"}) {
        const EngineScope_ scope(engine);
        for (const double seed : {0.0, -0.0, std::numeric_limits<double>::denorm_min()}) {
            ZeroAdjoints(tape);
            Adjoint(product) = seed;
            PropagateToStart(tape);
            if (seed == 0.0)
                ASSERT_EQ(Adjoint(x), 0.0);
            else
                ASSERT_TRUE(std::isinf(Adjoint(x)));
            ASSERT_EQ(Adjoint(y), 0.0);
            ASSERT_EQ(Adjoint(product), 0.0);
            ASSERT_FALSE(std::signbit(Adjoint(product)));
        }
    }
    Clear(tape);
}

TEST(AADTapeStatisticsTest, TestScalarExpressionStoresAdjacentProductAndAddendInNode) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ x = 2.0;
    NewRecording(tape);
    Number_ scaled = 3.0 * x;
    Number_ result = scaled * x + x;
    const auto usage = MeasureTape(tape);
    ASSERT_EQ(usage.nodes_, 3U);
    ASSERT_EQ(usage.edges_, 4U);
    ASSERT_EQ(usage.liveBytes_, 3 * sizeof(TapNode_));
    ASSERT_EQ(usage.occupiedBytes_, usage.liveBytes_);
    Adjoint(result) = 1.0;
    PropagateToStart(tape);
    ASSERT_DOUBLE_EQ(Adjoint(x), 13.0);
    Clear(tape);
}

TEST(AADTapeStatisticsTest, TestNonAdjacentWeightedSumStoresOnlyLeadingEdgeInNode) {
    auto& tape = *Tape();
    Clear(tape);
    Number_ x = 2.0, y = 3.0;
    NewRecording(tape);
    Number_ product = x * y + x;
    const auto usage = MeasureTape(tape);
    ASSERT_EQ(usage.nodes_, 3U);
    ASSERT_EQ(usage.edges_, 3U);
    ASSERT_EQ(usage.liveBytes_, 3 * sizeof(TapNode_) + 2 * sizeof(TapeEdge_));
    ASSERT_EQ(usage.occupiedBytes_, usage.liveBytes_);
    Adjoint(product) = 2.0;
    PropagateToStart(tape);
    ASSERT_DOUBLE_EQ(Adjoint(x), 8.0);
    ASSERT_DOUBLE_EQ(Adjoint(y), 4.0);
    Clear(tape);
}

#if !defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
TEST(AADTapeStatisticsTest, TestCompactScalarAndVectorNodes) {
    ASSERT_LE(sizeof(TapNode_), 32U);
    for (const size_t lanes : {0U, 5U}) {
        Tape_ tape(false);
        tape.multi_ = lanes != 0;
        tape.numAdj_ = lanes;
        for (size_t i = 0; i < BLOCK_SIZE + 1; ++i)
            tape.RecordNode<3>();
        const auto usage = MeasureTape(tape);
        ASSERT_EQ(usage.edges_, 3 * usage.nodes_);
        ASSERT_LE(usage.liveBytes_, usage.nodes_ * (32 + 3 * (sizeof(double) + sizeof(double*)) + lanes * sizeof(double)));
    }
}
#endif

TEST(AADTapeStatisticsTest, TestVectorWeightedSumPacksBothWeightsWithoutUsingScalarAdjoint) {
    auto& tape = *Tape();
    for (size_t width : {4U, 8U, 16U}) {
        Clear(tape);
        const auto mode = SetNumResultsForAAD(true, width);
        Number_ factor = 3.0, bias = 5.0, x = 2.0;
        NewRecording(tape);
        Mark(tape);
        Number_ result = x * factor + bias;
        const auto usage = MeasureTape(tape);
        ASSERT_EQ(usage.nodes_, 4U);
        ASSERT_EQ(usage.edges_, 3U);
        ASSERT_EQ(tape.edges_.OccupiedSlots(), 1U);
        ASSERT_EQ(usage.liveBytes_, 4 * (sizeof(TapNode_) + width * sizeof(double)) + sizeof(TapeEdge_));
        ASSERT_EQ(usage.occupiedBytes_, usage.liveBytes_);
        for (const auto* engine : {"AADET", "JIT"}) {
            const EngineScope_ scope(engine);
            ZeroAdjoints(tape);
            Adjoint(result) = 17.0;
            for (size_t i = 0; i < width; ++i)
                NativeOperations_::SetSeed(result, i + 1.0, i);
            PropagateToMark(tape);
            PropagateToMark(tape);
            ASSERT_EQ(Adjoint(result), 17.0);
            for (size_t i = 0; i < width; ++i) {
                ASSERT_EQ(NativeOperations_::ReadAdjoint(x, i), 3.0 * (i + 1));
                ASSERT_EQ(NativeOperations_::ReadAdjoint(factor, i), 2.0 * (i + 1));
                ASSERT_EQ(NativeOperations_::ReadAdjoint(bias, i), i + 1.0);
                ASSERT_EQ(NativeOperations_::ReadAdjoint(result, i), 0.0);
            }
        }
        RewindToMark(tape);
        Number_ other = factor * x + bias;
        ASSERT_EQ(tape.edges_.OccupiedSlots(), 3U);
        ZeroAdjoints(tape);
        NativeOperations_::SetSeed(other, 2.0, width - 1);
        PropagateToMark(tape);
        ASSERT_EQ(NativeOperations_::ReadAdjoint(x, width - 1), 6.0);
        Clear(tape);
    }
}

TEST(AADTapeStatisticsTest, TestVectorWeightsKeepAliasOrderAcrossResultBlockAndRewind) {
    auto& tape = *Tape();
    Clear(tape);
    constexpr size_t WIDTH = 16;
    const auto mode = SetNumResultsForAAD(true, WIDTH);
    for (size_t i = 1; i < ADJ_BLOCK_SIZE / WIDTH; ++i)
        tape.RecordNode<0>();
    Number_ x = 2.0;
    NewRecording(tape);
    Mark(tape);
    for (const auto* engine : {"JIT", "AADET"}) {
        const EngineScope_ scope(engine);
        RewindToMark(tape);
        Number_ result = (1e16 * x - 1e16 * x) + x;
        ASSERT_EQ(tape.adjointsMulti_.AllocatedBlocks(), 2U);
        ASSERT_EQ(tape.edges_.OccupiedSlots(), 1U);
        ZeroAdjoints(tape);
        NativeOperations_::SetSeed(result, 1.0, WIDTH - 1);
        PropagateToMark(tape);
        ASSERT_EQ(NativeOperations_::ReadAdjoint(x, WIDTH - 1), 1.0);
        ASSERT_EQ(NativeOperations_::ReadAdjoint(x, 0), 0.0);
    }
    Clear(tape);
}

TEST(AADTapeStatisticsTest, TestOrdinaryVectorStorageDoesNotReserveTheMaximumWidth) {
    Tape_ tape(false);
    tape.multi_ = true;
    tape.numAdj_ = 8;
    const size_t slots = tape.adjointsMulti_.CapacitySlots();
    ASSERT_LT(slots * sizeof(double), 128U * 1024);
    ASSERT_EQ(slots % tape.numAdj_, 0U);
    const size_t initial = MeasureTape(tape).capacityBytes_;
    for (size_t i = 0; i < slots / tape.numAdj_; ++i)
        tape.RecordNode<0>();
    Mark(tape);
    ASSERT_EQ(MeasureTape(tape).capacityBytes_, initial);
    auto* suffix = tape.RecordNode<0>();
    suffix->Adjoint(7) = 3.0;
    ASSERT_EQ(MeasureTape(tape).capacityBytes_, initial + slots * sizeof(double));
    RewindToMark(tape);
    ASSERT_EQ(MeasureTape(tape).occupiedBytes_, slots * sizeof(double) + slots / tape.numAdj_ * sizeof(TapNode_));
    ASSERT_EQ(tape.RecordNode<0>()->Adjoint(7), 0.0);
    Clear(tape);
    ASSERT_EQ(MeasureTape(tape).capacityBytes_, initial);
}

TEST(AADTapeStatisticsTest, TestWideVectorRowsLimitWastedCapacity) {
    for (size_t width : {4097U, 8193U}) {
        Tape_ tape(false);
        tape.multi_ = true;
        tape.numAdj_ = width;
        for (size_t i = 0; i < 12; ++i)
            tape.RecordNode<0>()->Adjoint(width - 1) = 2.0;
        const size_t live = width * 12;
        ASSERT_LE(tape.adjointsMulti_.CapacitySlots(), live + 8192 + live / 8);
        ZeroAdjoints(tape);
        for (auto& node : tape.nodes_)
            ASSERT_EQ(node.Adjoint(width - 1), 0.0);
    }
}

TEST(AADTapeStatisticsTest, TestZeroSkipsTailOfReusedWideVectorBlock) {
    Tape_ tape(false);
    tape.multi_ = true;
    tape.numAdj_ = 8193;
    auto* unused = &tape.RecordNode<0>()->Adjoint(8192);
    *unused = 3.0;
    Rewind(tape);
    tape.numAdj_ = 2048;
    for (size_t i = 0; i < 9; ++i)
        tape.RecordNode<0>()->Adjoint(2047) = 1.0;
    ZeroAdjoints(tape);
    for (auto& node : tape.nodes_)
        ASSERT_EQ(node.Adjoint(2047), 0.0);
    ASSERT_EQ(*unused, 3.0);
}

TEST(AADTapeStatisticsTest, TestShortVectorRecordingBoundsRetainedEdgeStorage) {
    Tape_ tape(false);
    tape.multi_ = true;
    tape.numAdj_ = 8;
    for (size_t i = 0; i < 32; ++i)
        tape.RecordNode<3>();
    const auto graph = MeasureTape(tape);
    const size_t fixed = BLOCK_SIZE * sizeof(TapNode_) + ADJ_BLOCK_SIZE * sizeof(double);
    ASSERT_LE(graph.capacityBytes_, fixed + 8192 * sizeof(TapeEdge_));
    ASSERT_EQ(graph.liveBytes_, 32 * (sizeof(TapNode_) + 8 * sizeof(double) + 3 * sizeof(TapeEdge_)));
    ASSERT_EQ(graph.liveBytes_, graph.occupiedBytes_);
    Clear(tape);
    ASSERT_EQ(MeasureTape(tape).capacityBytes_, graph.capacityBytes_);
}

TEST(AADTapeStatisticsTest, TestLogicalStorageAndReusedCapacityAreDistinct) {
    Clear(*Tape());
    const auto empty = MeasureTape(*Tape());
    ASSERT_EQ(empty.nodes_, 0);
    ASSERT_EQ(empty.edges_, 0);
    ASSERT_EQ(empty.liveBytes_, 0);
    ASSERT_EQ(empty.occupiedBytes_, 0);
    ASSERT_EQ(empty.blocks_, 3);
    ASSERT_GT(empty.capacityBytes_, 0);
    {
        auto mode = SetNumResultsForAAD(true, 5);
        Number_ seed(1.0), factor(2.0);
        Number_ result = seed * factor + 0.25;
        ASSERT_DOUBLE_EQ(Value(result), 2.25);
        const auto graph = MeasureTape(*Tape());
        ASSERT_EQ(graph.nodes_, 3);
        ASSERT_EQ(graph.edges_, 2);
        ASSERT_EQ(graph.liveBytes_, 3 * sizeof(TapNode_) + 2 * (sizeof(double) + sizeof(double*)) + 15 * sizeof(double));
        ASSERT_EQ(graph.occupiedBytes_, graph.liveBytes_);
        ASSERT_GE(graph.capacityBytes_, graph.liveBytes_);
        const size_t capacity = graph.capacityBytes_;
        Rewind(*Tape());
        const auto rewound = MeasureTape(*Tape());
        ASSERT_EQ(rewound.nodes_, 0);
        ASSERT_EQ(rewound.edges_, 0);
        ASSERT_EQ(rewound.liveBytes_, 0);
        ASSERT_EQ(rewound.occupiedBytes_, 0);
        ASSERT_EQ(rewound.capacityBytes_, capacity);
    }
    Clear(*Tape());
}

TEST(AADTapeStatisticsTest, TestScalarRecordingBoundsUnusedNodeCapacity) {
    constexpr size_t streamBytes = 65536 * sizeof(TapeEdge_) + ADJ_BLOCK_SIZE * sizeof(double);
    for (const size_t count : {1U, 4097U, 50001U}) {
        Tape_ tape(false);
        tape.RecordNode<0>();
        for (size_t i = 1; i < count; ++i)
            tape.RecordNode<1>();
        const auto usage = MeasureTape(tape);
        ASSERT_EQ(usage.nodes_, count);
        ASSERT_EQ(usage.edges_, count - 1);
        ASSERT_LT(usage.capacityBytes_, streamBytes + (count + 2048) * sizeof(TapNode_));
        const size_t nodeBlocks = (count + BLOCK_SIZE - 1) / BLOCK_SIZE;
        const size_t edgeBlocks = std::max<size_t>(1, (count - 1 + DATA_SIZE - 1) / DATA_SIZE);
        ASSERT_EQ(usage.capacityBytes_,
                  nodeBlocks * BLOCK_SIZE * sizeof(TapNode_) + edgeBlocks * DATA_SIZE * sizeof(TapeEdge_) + ADJ_BLOCK_SIZE * sizeof(double));
    }
}

TEST(AADTapeStatisticsTest, TestFullNodeBlockWithoutAllocatingAnotherBlock) {
    Tape_ tape(false);
    for (size_t i = 0; i < BLOCK_SIZE; ++i)
        tape.RecordNode<0>();
    const auto usage = MeasureTape(tape);
    ASSERT_EQ(usage.nodes_, BLOCK_SIZE);
    ASSERT_EQ(usage.edges_, 0);
    ASSERT_EQ(usage.blocks_, 3);
    ASSERT_EQ(usage.liveBytes_, BLOCK_SIZE * sizeof(TapNode_));
    tape.RecordNode<0>();
    const auto rolled = MeasureTape(tape);
    ASSERT_EQ(rolled.nodes_, BLOCK_SIZE + 1);
    ASSERT_EQ(rolled.blocks_, 4);
    ASSERT_EQ(rolled.liveBytes_, (BLOCK_SIZE + 1) * sizeof(TapNode_));
}

TEST(AADTapeStatisticsTest, TestMarkAtFullStreamsDefersGrowthUntilSuffixRecording) {
    Tape_ tape(false);
    tape.multi_ = true;
    tape.numAdj_ = ADJ_BLOCK_SIZE / BLOCK_SIZE;
    for (size_t i = 0; i < BLOCK_SIZE; ++i)
        tape.RecordNode<DATA_SIZE / BLOCK_SIZE>();
    const auto prefix = MeasureTape(tape);
    ASSERT_EQ(prefix.blocks_, 3);
    ASSERT_EQ(prefix.occupiedBytes_, prefix.capacityBytes_);
    Mark(tape);
    ASSERT_EQ(MeasureTape(tape).capacityBytes_, prefix.capacityBytes_);
    for (int cycle = 0; cycle < 2; ++cycle) {
        auto* suffix = tape.RecordNode<1>();
        ASSERT_EQ(&*tape.nodes_.Mark(), suffix);
        ASSERT_EQ(MeasureTape(tape).blocks_, 6);
        RewindToMark(tape);
        ASSERT_TRUE(tape.nodes_.Mark() == tape.nodes_.End());
        ASSERT_EQ(MeasureTape(tape).occupiedBytes_, prefix.occupiedBytes_);
    }
}
