#include <gtest/gtest.h>

#include <dal/math/aad/forwardoverreverse.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/math/aad/tapecapacity.hpp>

#include "bcg_allocation_probe.hpp"

using namespace Dal;
using namespace Dal::AAD;
using namespace Dal::BcgAllocationProbePrivate_;

TEST(AADTapeAllocationTest, TestModeSelectionDoesNotAllocateOnAnExistingTape) {
    if (MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators can allocate in noexcept STL operations";

    Clear(*Tape());
    const auto outer = SetNumResultsForAAD(false, 1);
    Reset_();
    Measurement_ measurement;
    {
        const auto vector = SetNumResultsForAAD(true, 8);
        const auto scalar = SetNumResultsForAAD(false, 1);
    }
    const auto snapshot = measurement.Finish_();
    ASSERT_TRUE(snapshot.balanced_);
    ASSERT_EQ(snapshot.allocationRequests_, 0U);
    ASSERT_FALSE(Tape()->multi_);
    ASSERT_EQ(Tape()->numAdj_, 1U);
}

TEST(AADTapeAllocationTest, TestClearReusesOneBlockAfterGrowthWithoutBudget) {
    if (MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators can allocate in noexcept STL operations";

    auto& tape = *Tape();
    Clear(tape);
    const auto mode = SetNumResultsForAAD(false, 1);
    for (size_t i = 0; i <= BLOCK_SIZE; ++i)
        tape.RecordNode<0>()->Adjoint() = 3.0;
    Mark(tape);
    Reset_();
    Measurement_ measurement;
    Clear(tape);
    const auto snapshot = measurement.Finish_();
    ASSERT_TRUE(snapshot.balanced_);
    ASSERT_EQ(snapshot.allocationRequests_, 0U);
    ASSERT_EQ(tape.nodes_.AllocatedBlocks(), 1U);
    ASSERT_TRUE(tape.nodes_.Mark() == tape.nodes_.Begin());
    ASSERT_TRUE(tape.nodes_.End() == tape.nodes_.Begin());
    ASSERT_EQ(tape.RecordNode<0>()->Adjoint(), 0.0);
    Clear(tape);
}

namespace {
    template <class Blocks_> void CheckWideGrowthFailure(Blocks_& blocks, size_t width, size_t bytes) {
        if (MSVC_CHECKED_ITERATORS)
            GTEST_SKIP() << "MSVC checked iterators can allocate in noexcept STL operations";

        auto& tape = *Tape();
        Clear(tape);
        const auto initial = MeasureTape(tape).capacityBytes_;
        TapeCapacityBudget_ budget(initial + bytes);
        TapeCapacityScope_ scope(&budget);
        const auto grow = [&] { blocks.EmplaceBackMulti(width); };
        Reset_();
        Measurement_ measurement;
        grow();
        const auto snapshot = measurement.Finish_();
        blocks.Clear();
        ASSERT_TRUE(snapshot.balanced_);
        ASSERT_GT(snapshot.allocationRequests_, 0U);
        for (size_t allocation = 0; allocation < snapshot.allocationRequests_; ++allocation) {
            SCOPED_TRACE(allocation);
            FailAfter_(allocation);
            bool failed = false;
            try {
                grow();
            } catch (const std::bad_alloc&) {
                failed = true;
            } catch (...) {
                CancelFailure_();
                throw;
            }
            CancelFailure_();
            ASSERT_TRUE(failed);
            ASSERT_EQ(budget.CapacityBytes(), initial);
            ASSERT_EQ(blocks.OccupiedSlots(), 0U);
            ASSERT_EQ(blocks.AllocatedBlocks(), 1U);
            grow();
            ASSERT_EQ(budget.CapacityBytes(), budget.LimitBytes());
            blocks.Clear();
        }
    }
} // namespace

TEST(AADTapeAllocationTest, TestFailedWideBlockGrowthPreservesCapacityAndCursor) {
    CheckWideGrowthFailure(Tape()->edges_, MAX_NODE_EDGES, MAX_NODE_EDGES * sizeof(TapeEdge_));
}

TEST(AADTapeAllocationTest, TestFailedWideAdjointGrowthPreservesCapacityAndCursor) {
    CheckWideGrowthFailure(Tape()->adjointsMulti_, ADJ_SIZE, ADJ_SIZE * sizeof(double));
}

TEST(AADForwardOverReverseAllocationTest, TestEveryRequestAllocationFailureRestoresModeAndRecovers) {
    if (MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators can allocate in noexcept STL operations";

    ForwardOverReverseRequest_ request;
    request.directions_ = Matrix_<>(1, 1, 1.0);
    const Vector_<> point{2.0};
    const NativeDirectionalFunction_ function = [](RecordingScope_*, const Vector_<ForwardOverReverseNumber_>& x) { return x[0] * x[0]; };
    const auto callerMode = SetNumResultsForAAD(true, 4);
    (void)EvaluateForwardOverReverse(function, point, request);
    Reset_();
    Measurement_ measurement;
    (void)EvaluateForwardOverReverse(function, point, request);
    const auto snapshot = measurement.Finish_();
    ASSERT_TRUE(snapshot.balanced_);
    ASSERT_GT(snapshot.allocationRequests_, 0);
    for (size_t allocation = 0; allocation < snapshot.allocationRequests_; ++allocation) {
        SCOPED_TRACE(allocation);
        FailAfter_(allocation);
        bool injected = false;
        try {
            (void)EvaluateForwardOverReverse(function, point, request);
        } catch (const std::bad_alloc&) {
            injected = true;
        } catch (...) {
            CancelFailure_();
            throw;
        }
        CancelFailure_();
        ASSERT_TRUE(injected);
        ASSERT_TRUE(Tape()->multi_);
        ASSERT_EQ(Tape()->numAdj_, 4);
        ASSERT_NEAR(EvaluateForwardOverReverse(function, point, request).HessianProducts()(0, 0), 2.0, 1e-10);
    }
}
