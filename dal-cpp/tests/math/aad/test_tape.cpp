//
// Created by wegam on 2026/5/2.
//

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/platform/platform.hpp>
#include <gtest/gtest.h>
#include <limits>
#include <utility>

using Dal::AAD::Adjoint;
using Dal::AAD::Number_;
using Dal::AAD::PutOnTape;
using Dal::AAD::Tape_;

TEST(AADTapeTest, TestPropagateToMark) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    Number_ x0 = 1.0;
    Number_ x1 = 2.0;
    PutOnTape(x0);
    PutOnTape(x1);
    Mark(*tape);

    Number_ y = x0 * x1;
    Adjoint(y) = 1.0;
    PropagateToMark(*tape);

    ASSERT_NEAR(Adjoint(x0), 2.0, 1e-10);
    ASSERT_NEAR(Adjoint(x1), 1.0, 1e-10);

    Clear(*tape);
}

TEST(AADTapeTest, TestMultipleMarkCycles) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    Number_ x0 = 1.0;
    PutOnTape(x0);
    Mark(*tape);

    {
        Number_ y = x0 * 3.0;
        Adjoint(y) = 1.0;
        PropagateToMark(*tape);
        ASSERT_NEAR(Adjoint(x0), 3.0, 1e-10);
    }

    RewindToMark(*tape);

    {
        Number_ y = x0 * 5.0;
        Adjoint(y) = 1.0;
        PropagateToMark(*tape);
        ASSERT_NEAR(Adjoint(x0), 8.0, 1e-10);
    }

    Clear(*tape);
}

TEST(AADTapeTest, TestUnbudgetedClearKeepsNewestNodeBlockEvenAfterRewind) {
    Tape_ tape(false);
    for (size_t i = 0; i < 2 * Dal::AAD::BLOCK_SIZE; ++i)
        tape.RecordNode<0>();
    auto* newest = tape.RecordNode<1>();
    newest->Adjoint() = 19.0;
    const auto address = reinterpret_cast<std::uintptr_t>(newest);
    Mark(tape);
    Rewind(tape);
    Clear(tape);
    ASSERT_EQ(tape.nodes_.AllocatedBlocks(), 1U);
    ASSERT_TRUE(tape.nodes_.Mark() == tape.nodes_.Begin());
    auto* node = tape.RecordNode<0>();
    ASSERT_EQ(reinterpret_cast<std::uintptr_t>(node), address);
    ASSERT_EQ(node->Adjoint(), 0.0);
    ASSERT_EQ(node->NumArguments(), 0U);
    ASSERT_EQ(node->StoredEdges(), 0U);
}

TEST(AADTapeTest, TestRepeatedClearAndRecord) {
    auto* tape = Dal::AAD::Tape();

    for (int i = 0; i < 3; ++i) {
        Clear(*tape);
        Number_ x = 1.0;
        PutOnTape(x);
        Mark(*tape);
        Number_ y = x * 2.0;
        Adjoint(y) = 1.0;
        PropagateToMark(*tape);
        ASSERT_NEAR(Adjoint(x), 2.0, 1e-10);
    }
    Clear(*tape);
}

TEST(AADTapeTest, TestModeGuardTransfersRestorationAndResetsOnlyOnce) {
    auto& tape = *Dal::AAD::Tape();
    Clear(tape);
    const auto outer = Dal::AAD::SetNumResultsForAAD(true, 3);
    auto inner = Dal::AAD::SetNumResultsForAAD(true, 8);
    auto owner = std::move(inner);
    inner.reset();
    ASSERT_TRUE(tape.multi_);
    ASSERT_EQ(tape.numAdj_, 8U);
    owner.reset();
    ASSERT_TRUE(tape.multi_);
    ASSERT_EQ(tape.numAdj_, 3U);
    const auto scalar = Dal::AAD::SetNumResultsForAAD(false, 1);
    owner.reset();
    ASSERT_FALSE(tape.multi_);
    ASSERT_EQ(tape.numAdj_, 1U);
}

TEST(AADTapeTest, TestModeGuardRestoresCallerAfterException) {
    auto& tape = *Dal::AAD::Tape();
    Clear(tape);
    const auto outer = Dal::AAD::SetNumResultsForAAD(true, 4);
    const auto selectInvalidWidth = [] {
        const auto scalar = Dal::AAD::SetNumResultsForAAD(false, 1);
        const auto invalid = Dal::AAD::SetNumResultsForAAD(true, 0);
    };
    ASSERT_THROW(selectInvalidWidth(), Dal::Exception_);
    ASSERT_TRUE(tape.multi_);
    ASSERT_EQ(tape.numAdj_, 4U);
}

TEST(AADTapeTest, TestModeChangeRejectsLiveNodes) {
    auto* tape = Dal::AAD::Tape();
    Dal::AAD::Clear(*tape);
    const auto mode = Dal::AAD::SetNumResultsForAAD(false, 1);

    Number_ x = 1.0;
    PutOnTape(x);
    ASSERT_THROW(static_cast<void>(Dal::AAD::SetNumResultsForAAD(true, 2)), Dal::Exception_);
    ASSERT_THROW(static_cast<void>(Dal::AAD::SetNumResultsForAAD(false, 2)), Dal::Exception_);
    ASSERT_NO_THROW(static_cast<void>(Dal::AAD::SetNumResultsForAAD(false, 1)));

    Dal::AAD::Clear(*tape);
}

TEST(AADTapeTest, TestZeroAdjointsAcrossFullBlocksAndPartialTail) {
    for (const bool multi : {false, true}) {
        Tape_ tape(false);
        tape.multi_ = multi;
        tape.numAdj_ = 5;
        for (size_t i = 0; i < 2 * Dal::AAD::BLOCK_SIZE + 1; ++i) {
            auto* node = tape.RecordNode<0>();
            node->Adjoint() = 1.0;
            if (multi)
                std::fill_n(&node->Adjoint(0), tape.numAdj_, 2.0);
        }
        ZeroAdjoints(tape);
        ASSERT_EQ(tape.nodes_.AllocatedBlocks(), 3);
        for (auto& node : tape.nodes_) {
            ASSERT_DOUBLE_EQ(node.Adjoint(), 0.0);
            if (multi)
                for (size_t channel = 0; channel < tape.numAdj_; ++channel)
                    ASSERT_DOUBLE_EQ(node.Adjoint(channel), 0.0);
        }
    }
}

TEST(AADTapeTest, TestEightLaneAdjointsStayCacheLineAlignedAcrossBlocksAndRewind) {
    Tape_ tape(false);
    tape.multi_ = true;
    tape.numAdj_ = 8;
    const auto rows = tape.adjointsMulti_.CapacitySlots() / tape.numAdj_;
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i <= rows; ++i) {
            auto* node = tape.RecordNode<0>();
            ASSERT_EQ(reinterpret_cast<std::uintptr_t>(&node->Adjoint(0)) % 64, 0U);
            ASSERT_EQ(node->Adjoint(7), 0.0);
            node->Adjoint(7) = 1.0;
        }
        ASSERT_EQ(tape.adjointsMulti_.AllocatedBlocks(), 2U);
        Rewind(tape);
    }
}

TEST(AADTapeTest, TestMaximumWidthPreservesAllLanesAcrossSweeps) {
    auto& tape = *Dal::AAD::Tape();
    Clear(tape);
    constexpr size_t width = 32768;
    const auto mode = Dal::AAD::SetNumResultsForAAD(true, width);
    Number_ x = 3.0;
    NewRecording(tape);
    Number_ root = x * x;
    for (const auto* name : {"JIT", "AADET"}) {
        const Dal::AAD::EngineScope_ engine(name);
        ZeroAdjoints(tape);
        for (size_t i = 0; i < width; ++i)
            Dal::AAD::NativeOperations_::SetSeed(root, i + 1.0, i);
        PropagateToStart(tape);
        for (size_t i = 0; i < width; ++i) {
            ASSERT_DOUBLE_EQ(Dal::AAD::NativeOperations_::ReadAdjoint(x, i), 6.0 * (i + 1.0));
            ASSERT_EQ(Dal::AAD::NativeOperations_::ReadAdjoint(root, i), 0.0);
        }
    }
    Clear(tape);
}

TEST(AADTapeTest, TestClearEightLanesStopsAtRewoundCursor) {
    Tape_ tape(false);
    tape.multi_ = true;
    tape.numAdj_ = 8;
    for (size_t i = 0; i < Dal::AAD::ADJ_SIZE / tape.numAdj_ + 3; ++i) {
        auto* node = tape.RecordNode<0>();
        node->Adjoint() = -1.0;
        std::fill_n(&node->Adjoint(0), tape.numAdj_, -0.0);
        node->Adjoint(7) = 4.0;
    }
    Mark(tape);
    auto* unused = &tape.RecordNode<0>()->Adjoint(0);
    unused[0] = 17.0;
    RewindToMark(tape);
    ZeroAdjoints(tape);
    for (auto& node : tape.nodes_) {
        ASSERT_EQ(node.Adjoint(), 0.0);
        for (size_t lane = 0; lane < tape.numAdj_; ++lane) {
            ASSERT_EQ(node.Adjoint(lane), 0.0);
            ASSERT_FALSE(std::signbit(node.Adjoint(lane)));
        }
    }
    ASSERT_EQ(unused[0], 17.0);
}

TEST(AADTapeTest, TestGradientCapacityGrowsAfterSeeding) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    Number_ x0 = 2.0;
    PutOnTape(x0);
    Mark(*tape);

    // The first sweep seeds with few live variables, sizing backend gradient storage.
    Number_ y0 = x0 * 3.0;
    Adjoint(y0) = 1.0;
    PropagateToMark(*tape);
    ASSERT_NEAR(Adjoint(x0), 3.0, 1e-10);

    RewindToMark(*tape);

    // A later window with many more simultaneously live variables must still
    // accumulate every adjoint instead of overrunning the frozen storage.
    const size_t n = 64;
    Number_ vars[n];
    for (size_t j = 0; j < n; ++j)
        vars[j] = x0 * static_cast<double>(j + 1);
    Number_ y1 = vars[0];
    for (size_t j = 1; j < n; ++j)
        y1 = y1 + vars[j];
    Adjoint(y1) = 1.0;
    PropagateToMark(*tape);

    ASSERT_NEAR(Adjoint(x0), 3.0 + 2080.0, 1e-10);

    Clear(*tape);
}

namespace {
    void ExhaustAllocationStream(Tape_* tape, int stream) {
        if (stream == 0) {
            for (size_t i = 0; i < Dal::AAD::BLOCK_SIZE; ++i)
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
                tape->RecordNode<0>();
#else
                tape->nodes_.EmplaceBack(0);
#endif
        } else if (stream == 1) {
            tape->edges_.EmplaceBackMulti<Dal::AAD::DATA_SIZE - 2>();
        } else {
            tape->adjointsMulti_.EmplaceBackMulti<Dal::AAD::ADJ_BLOCK_SIZE - 2>();
        }
    }

    void CheckThreeInputAllocation(Tape_* tape) {
        auto* node = tape->RecordNode<3>();
        double gradients[3][3] = {};
        auto edge = std::prev(tape->edges_.End(), 3);
        for (int input = 0; input != 3; ++input) {
            edge->derivative_ = input + 2.0;
            edge->destination_ = gradients[input];
            ++edge;
            ASSERT_DOUBLE_EQ(node->Adjoint(input), 0.0);
            node->Adjoint(input) = input + 1.0;
        }
        node->PropagateAll(3);
        for (int input = 0; input != 3; ++input) {
            ASSERT_DOUBLE_EQ(node->Adjoint(input), 0.0);
            for (int result = 0; result != 3; ++result)
                ASSERT_DOUBLE_EQ(gradients[input][result], (input + 2.0) * (result + 1.0));
        }
        node->Adjoint(2) = 99.0;
    }
} // namespace

TEST(AADTapeTest, TestThreeInputMultipleResultsAndAliasedOperands) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);
    {
        auto resetter = Dal::AAD::SetNumResultsForAAD(true, 2);
        Number_ x = 2.0;
        Number_ y = 3.0;
        Number_ z = 5.0;
        auto* xNode = &*tape->nodes_.Begin();
        auto* yNode = &*std::next(tape->nodes_.Begin());
        auto* zNode = &*std::prev(tape->nodes_.End());
        Mark(*tape);
        for (int cycle = 1; cycle <= 3; ++cycle) {
            RewindToMark(*tape);
            Number_ first = x + y * z;
            auto* firstNode = &*std::prev(tape->nodes_.End());
            Number_ second = x * x + x;
            auto* secondNode = &*std::prev(tape->nodes_.End());
            ASSERT_DOUBLE_EQ(Value(first), 17.0);
            ASSERT_DOUBLE_EQ(Value(second), 6.0);
            ASSERT_EQ(tape->nodes_.Size(), 5);
            firstNode->Adjoint(0) = 1.0;
            secondNode->Adjoint(1) = 1.0;
            PropagateToMark(*tape);
            ASSERT_DOUBLE_EQ(xNode->Adjoint(0), cycle);
            ASSERT_DOUBLE_EQ(yNode->Adjoint(0), 5.0 * cycle);
            ASSERT_DOUBLE_EQ(zNode->Adjoint(0), 3.0 * cycle);
            ASSERT_DOUBLE_EQ(xNode->Adjoint(1), 5.0 * cycle);
            ASSERT_DOUBLE_EQ(yNode->Adjoint(1), 0.0);
            ASSERT_DOUBLE_EQ(zNode->Adjoint(1), 0.0);
        }
        RewindToMark(*tape);
        x += x + y;
        ASSERT_DOUBLE_EQ(Value(x), 7.0);
        ASSERT_EQ(tape->nodes_.Size(), 4);
        auto* result = &*std::prev(tape->nodes_.End());
        result->Adjoint(0) = 2.0;
        result->Adjoint(1) = 3.0;
        PropagateToMark(*tape);
        ASSERT_DOUBLE_EQ(xNode->Adjoint(0), 7.0);
        ASSERT_DOUBLE_EQ(yNode->Adjoint(0), 17.0);
        ASSERT_DOUBLE_EQ(xNode->Adjoint(1), 21.0);
        ASSERT_DOUBLE_EQ(yNode->Adjoint(1), 3.0);
    }
    Clear(*tape);
}

TEST(AADTapeTest, TestThreeInputIndependentAllocationRolloverAndReuse) {
    for (int stream = 0; stream != 3; ++stream) {
        SCOPED_TRACE(stream);
        Tape_ tape;
        tape.multi_ = true;
        tape.numAdj_ = 3;
        Mark(tape);
        for (int cycle = 0; cycle != 3; ++cycle) {
            RewindToMark(tape);
            // Exhaust one storage stream at a time without coupling the other cursors.
            ExhaustAllocationStream(&tape, stream);
            ASSERT_NO_FATAL_FAILURE(CheckThreeInputAllocation(&tape));
        }
        Rewind(tape);
        NewRecording(tape);
        auto* fresh = tape.RecordNode<3>();
        ASSERT_EQ(tape.nodes_.Size(), 1);
        for (size_t result = 0; result != 3; ++result)
            ASSERT_DOUBLE_EQ(fresh->Adjoint(result), 0.0);
    }
}

TEST(AADTapeTest, TestCallerOwnedTapeRetainsGenericArities) {
    Tape_ tape;
    tape.RecordNode<0>();
    ASSERT_EQ(tape.edges_.Size(), 0);
    ASSERT_EQ(tape.adjointsMulti_.Size(), 0);
    tape.RecordNode<1>();
    tape.RecordNode<3>();
    auto* node = tape.RecordNode<5>();
    ASSERT_EQ(tape.nodes_.Size(), 4);
    ASSERT_EQ(tape.edges_.Size(), 9);
    double gradients[5] = {};
    auto edge = std::prev(tape.edges_.End(), 5);
    for (int input = 0; input != 5; ++input) {
        edge->derivative_ = input + 1.0;
        edge->destination_ = &gradients[input];
        ++edge;
    }
    node->Adjoint() = 2.0;
    node->PropagateOne();
    for (int input = 0; input != 5; ++input)
        ASSERT_DOUBLE_EQ(gradients[input], 2.0 * (input + 1.0));
}

TEST(AADTapeTest, TestWideRawArityRetainsContiguousEdgesAcrossRewind) {
    Tape_ tape;
    constexpr size_t WIDTH = 65536;
    auto* input = tape.RecordNode<0>();
    tape.edges_.EmplaceBackMulti<Dal::AAD::DATA_SIZE>();
    Mark(tape);
    tape.edges_.EmplaceBack();
    RewindToMark(tape);
    for (const auto* engine : {"AADET", "JIT"}) {
        const Dal::AAD::EngineScope_ scope(engine);
        auto* result = tape.RecordNode<WIDTH>();
        auto first = std::prev(tape.edges_.End(), WIDTH);
        ASSERT_TRUE(first == tape.edges_.Mark());
        ASSERT_EQ(result->StoredEdges(), WIDTH);
        for (size_t i = 0; i < WIDTH; ++i) {
            auto& edge = (&*first)[i];
            edge.destination_ = &input->Adjoint();
            edge.derivative_ = 0.5;
        }
        input->Adjoint() = 0.0;
        result->Adjoint() = 2.0;
        PropagateToMark(tape);
        ASSERT_EQ(input->Adjoint(), static_cast<double>(WIDTH));
        RewindToMark(tape);
    }
}

TEST(AADTapeTest, TestSingleVectorLanePreservesScalarAndSkipsZeroSeed) {
    Tape_ tape;
    tape.multi_ = true;
    auto* input = tape.RecordNode<0>();
    auto* result = tape.RecordNode<3>();
    input->Adjoint() = 7.0;
    result->Adjoint() = 9.0;
    auto edge = tape.edges_.Begin();
    for (auto& inputEdge : tape.edges_)
        inputEdge.destination_ = &input->Adjoint(0);
    edge->derivative_ = 3.0;
    (++edge)->derivative_ = -1.0;
    (++edge)->derivative_ = 2.0;
    result->Adjoint(0) = 2.0;
    PropagateToStart(tape);
    ASSERT_DOUBLE_EQ(input->Adjoint(0), 8.0);
    ASSERT_DOUBLE_EQ(result->Adjoint(0), 0.0);
    edge->derivative_ = std::numeric_limits<double>::infinity();
    result->Adjoint(0) = -0.0;
    PropagateToStart(tape);
    ASSERT_DOUBLE_EQ(input->Adjoint(0), 8.0);
    ASSERT_FALSE(std::signbit(result->Adjoint(0)));
    result->Adjoint(0) = 1.0;
    PropagateToStart(tape);
    ASSERT_EQ(input->Adjoint(0), std::numeric_limits<double>::infinity());
    ASSERT_DOUBLE_EQ(input->Adjoint(), 7.0);
    ASSERT_DOUBLE_EQ(result->Adjoint(), 9.0);
}

TEST(AADTapeTest, TestMultiModePropagateToStartFillsAllResultSlots) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    {
        auto resetter = Dal::AAD::SetNumResultsForAAD(true, 2);
        Number_ x0 = 1.0;
        Number_ x1 = 2.0;
        PutOnTape(x0);
        PutOnTape(x1);

        Number_ y0 = x0 * x1;
        Number_ y1 = x0 + x1;

        auto y1Node = std::prev(tape->nodes_.End());
        auto y0Node = std::prev(y1Node);
        auto x1Node = std::prev(y0Node);
        auto x0Node = std::prev(x1Node);

        y0Node->Adjoint(0) = 1.0;
        y1Node->Adjoint(1) = 1.0;
        PropagateToStart(*tape);

        ASSERT_NEAR(x0Node->Adjoint(0), 2.0, 1e-10);
        ASSERT_NEAR(x1Node->Adjoint(0), 1.0, 1e-10);
        ASSERT_NEAR(x0Node->Adjoint(1), 1.0, 1e-10);
        ASSERT_NEAR(x1Node->Adjoint(1), 1.0, 1e-10);
    }

    Clear(*tape);
}

TEST(AADTapeTest, TestMultiModeRepeatedSweepDoesNotAccumulateStaleAdjoints) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    {
        auto resetter = Dal::AAD::SetNumResultsForAAD(true, 2);
        Number_ x0 = 1.0;
        Number_ x1 = 2.0;
        PutOnTape(x0);
        PutOnTape(x1);

        Number_ y = x0 * x1;

        auto yNode = std::prev(tape->nodes_.End());
        auto x1Node = std::prev(yNode);
        auto x0Node = std::prev(x1Node);

        yNode->Adjoint(0) = 1.0;
        yNode->Adjoint(1) = 1.0;
        PropagateToStart(*tape);

        ASSERT_NEAR(x0Node->Adjoint(0), 2.0, 1e-10);
        ASSERT_NEAR(x0Node->Adjoint(1), 2.0, 1e-10);
        ASSERT_NEAR(x1Node->Adjoint(0), 1.0, 1e-10);
        ASSERT_NEAR(x1Node->Adjoint(1), 1.0, 1e-10);

        PropagateToStart(*tape);

        ASSERT_NEAR(x0Node->Adjoint(0), 2.0, 1e-10);
        ASSERT_NEAR(x0Node->Adjoint(1), 2.0, 1e-10);
        ASSERT_NEAR(x1Node->Adjoint(0), 1.0, 1e-10);
        ASSERT_NEAR(x1Node->Adjoint(1), 1.0, 1e-10);
    }

    Clear(*tape);
}

TEST(AADTapeTest, TestNestedSetNumResultsForAADRestoresOuterScope) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    ASSERT_FALSE(tape->multi_);
    ASSERT_EQ(tape->numAdj_, size_t(1));
    {
        auto outer = Dal::AAD::SetNumResultsForAAD(true, 3);
        ASSERT_TRUE(tape->multi_);
        ASSERT_EQ(tape->numAdj_, size_t(3));
        {
            auto inner = Dal::AAD::SetNumResultsForAAD(true, 5);
            ASSERT_TRUE(tape->multi_);
            ASSERT_EQ(tape->numAdj_, size_t(5));
        }
        ASSERT_TRUE(tape->multi_);
        ASSERT_EQ(tape->numAdj_, size_t(3));
    }
    ASSERT_FALSE(tape->multi_);
    ASSERT_EQ(tape->numAdj_, size_t(1));

    Clear(*tape);
}

TEST(AADTapeTest, TestClearEmptiesAdjointsMultiAfterMultiToNonMultiToggle) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);

    {
        auto resetter = Dal::AAD::SetNumResultsForAAD(true, 2);
        Number_ x0 = 1.0;
        Number_ x1 = 2.0;
        PutOnTape(x0);
        PutOnTape(x1);
        ASSERT_GT(tape->adjointsMulti_.Size(), 0);
    }

    ASSERT_FALSE(tape->multi_);
    Clear(*tape);
    ASSERT_EQ(tape->adjointsMulti_.Size(), 0);

    Clear(*tape);
}

TEST(AADTapeTest, TestEmptyPropagationWindowsAreNoOps) {
    auto* tape = Dal::AAD::Tape();
    Clear(*tape);
    PropagateToStart(*tape);
    PropagateToMark(*tape);
    PropagateMarkToStart(*tape);
    RewindToMark(*tape);

    Number_ x = 2.0;
    PutOnTape(x);
    Number_ y = x * 3.0;
    Mark(*tape);
    Adjoint(y) = 1.0;
    PropagateToMark(*tape);
    ASSERT_DOUBLE_EQ(Adjoint(x), 0.0);
    ASSERT_DOUBLE_EQ(Adjoint(y), 1.0);

    PropagateMarkToStart(*tape);
    ASSERT_DOUBLE_EQ(Adjoint(x), 3.0);

    Clear(*tape);
}

TEST(AADTapeTest, TestSetNumResultsForAADRejectsOutOfRange) {
    ASSERT_THROW(Dal::AAD::SetNumResultsForAAD(true, 0), Dal::Exception_);
    ASSERT_THROW(Dal::AAD::SetNumResultsForAAD(true, Dal::AAD::ADJ_SIZE + 1), Dal::Exception_);
}
