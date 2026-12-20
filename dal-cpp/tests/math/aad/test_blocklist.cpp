//
// Created by wegam on 2022/4/18.
//

#include <gtest/gtest.h>

#include <iterator>
#include <utility>
#include <vector>

#include <dal/platform/platform.hpp>
#include <dal/math/aad/blocklist.hpp>

using namespace Dal::AAD;

TEST(AADTest, TestBlockListInit) {
    BlockList_<double, 10> blocks;
    ASSERT_EQ(blocks.Size(), 0);
}

TEST(AADTest, TestBlockListForwardVisitStopsAtLiveTailAfterRewind) {
    BlockList_<double, 3> blocks;
    std::vector<double> visited;
    const auto collect = [&](double& value) { visited.push_back(value); };
    for (int i = 1; i <= 3; ++i)
        *blocks.EmplaceBack() = i;
    blocks.ForEachForward(collect);
    ASSERT_EQ(visited, (std::vector<double>{1, 2, 3}));
    blocks.SetMark();
    for (int i = 4; i <= 7; ++i)
        *blocks.EmplaceBack() = i;
    visited.clear();
    blocks.ForEachForward(collect);
    ASSERT_EQ(visited, (std::vector<double>{1, 2, 3, 4, 5, 6, 7}));
    blocks.RewindToMark();
    visited.clear();
    blocks.ForEachForward(collect);
    ASSERT_EQ(visited, (std::vector<double>{1, 2, 3}));
    blocks.Rewind();
    visited.clear();
    blocks.ForEachForward(collect);
    ASSERT_TRUE(visited.empty());
}

TEST(AADTest, TestBlockListReverseWindowHonorsFullBlockMarkAndEmptySuffix) {
    BlockList_<double, 3> blocks;
    std::vector<double> visited;
    const auto collect = [&](double& element) { visited.push_back(element); };
    for (int i = 1; i <= 3; ++i)
        *blocks.EmplaceBack() = i;
    blocks.SetMark();
    blocks.ForEachReverse(blocks.Mark(), blocks.End(), collect);
    ASSERT_TRUE(visited.empty());
    for (int i = 4; i <= 10; ++i)
        *blocks.EmplaceBack() = i;
    blocks.ForEachReverse(blocks.Mark(), blocks.End(), collect);
    ASSERT_EQ(visited, (std::vector<double>{10, 9, 8, 7, 6, 5, 4}));
    visited.clear();
    blocks.ForEachReverse(std::next(blocks.Begin()), blocks.Mark(), collect);
    ASSERT_EQ(visited, (std::vector<double>{3, 2}));
}

TEST(AADTest, TestBlockListEmplaceBack) {
    BlockList_<double, 10> blocks;
    blocks.EmplaceBack();
    ASSERT_EQ(blocks.Size(), 1);
}

TEST(AADTest, TestBlockListEmplaceBackMulti) {
    BlockList_<double, 10> blocks;
    blocks.EmplaceBackMulti(5);
    ASSERT_EQ(blocks.Size(), 5);
}

TEST(AADTest, TestBlockListSizeAtFullFinalBlockDoesNotAllocateOrTraversePastEnd) {
    BlockList_<double, 4> blocks;
    blocks.EmplaceBackMulti(4);
    ASSERT_EQ(blocks.Size(), 4);
    ASSERT_EQ(blocks.AllocatedBlocks(), 1);
}

TEST(AADTest, TestBlockListSizeAtFullReusedBlockExcludesRetainedCapacity) {
    BlockList_<double, 4> blocks;
    blocks.EmplaceBackMulti(3);
    blocks.EmplaceBackMulti(2);
    ASSERT_EQ(blocks.Size(), 6);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    blocks.Rewind();
    blocks.EmplaceBackMulti(4);
    ASSERT_EQ(blocks.Size(), 4);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
}

TEST(AADTest, TestBlockListForwardIteratorStopsAtFullMarkAndFollowsAppends) {
    BlockList_<double, 2> blocks;
    for (int i = 1; i <= 4; ++i)
        *blocks.EmplaceBack() = i;
    blocks.SetMark();
    auto boundary = std::next(blocks.Begin(), 4);
    ASSERT_TRUE(boundary == blocks.Mark());
    ASSERT_TRUE(boundary == blocks.End());
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    auto event = blocks.GetPosition();
    ASSERT_TRUE(event == boundary);
    ASSERT_TRUE(boundary == event);
    blocks.ForEachReverse(event, boundary, [](double&) { FAIL() << "Empty reverse window visited a slot"; });
    *blocks.EmplaceBack() = 5.0;
    ASSERT_TRUE(boundary == blocks.Mark());
    ASSERT_DOUBLE_EQ(*boundary, 5.0);
    ASSERT_DOUBLE_EQ(*std::prev(boundary), 4.0);
    ASSERT_TRUE(std::next(boundary) == blocks.End());
    blocks.RewindTo(boundary);
    ASSERT_TRUE(blocks.End() == blocks.Mark());
    ASSERT_EQ(blocks.OccupiedSlots(), 4);
    blocks.Rewind();
    blocks.EmplaceBackMulti(2);
    ASSERT_TRUE(std::next(blocks.Begin(), 2) == blocks.End());
}

TEST(AADTest, TestBlockListConstPositionAtFullTailNeedsNoSuccessor) {
    BlockList_<double, 2> blocks;
    const auto& view = blocks;
    *blocks.EmplaceBack() = 1.0;
    *blocks.EmplaceBack() = 2.0;
    auto boundary = view.GetPosition();
    ASSERT_EQ(view.AllocatedBlocks(), 1);
    ASSERT_TRUE(boundary == view.End());
    ASSERT_TRUE(boundary == std::next(view.GetZeroPosition(), 2));
    ASSERT_DOUBLE_EQ(*std::prev(boundary), 2.0);
    *blocks.EmplaceBack() = 3.0;
    ASSERT_DOUBLE_EQ(*boundary, 3.0);
    ASSERT_TRUE(std::next(boundary) == view.End());
}

TEST(AADTest, TestBlockListRewind) {
    BlockList_<double, 10> blocks;
    blocks.EmplaceBackMulti(5);
    blocks.Rewind();
    ASSERT_EQ(blocks.Size(), 0);
}

TEST(AADTest, TestBlockListRewindToMark) {
    BlockList_<double, 10> blocks;
    blocks.EmplaceBackMulti(5);
    blocks.SetMark();
    blocks.EmplaceBackMulti(3);
    ASSERT_EQ(blocks.Size(), 8);
    blocks.RewindToMark();
    ASSERT_EQ(blocks.Size(), 5);
}

TEST(AADTest, TestBlockListEmplaceBackMultiRejectsOversizedN) {
    BlockList_<double, 10> blocks;
    ASSERT_THROW(blocks.EmplaceBackMulti(11), Dal::Exception_);
    ASSERT_THROW(blocks.EmplaceBackMulti(0), Dal::Exception_);
}

TEST(AADTest, TestBlockListReusesWideSuffixAcrossNearbyWidths) {
    BlockList_<double, 4, true, 16> blocks;
    blocks.EmplaceBackMulti(4);
    blocks.SetMark();
    auto* row = blocks.EmplaceBackMulti(5);
    ASSERT_EQ(blocks.CapacitySlots(), 12U);
    ASSERT_EQ(blocks.OccupiedSlots(), 9U);
    blocks.RewindToMark();
    ASSERT_EQ(blocks.EmplaceBackMulti<8>(), row);
    ASSERT_EQ(blocks.OccupiedSlots(), 12U);
    ASSERT_TRUE(blocks.Contains(row + 7));
    blocks.EmplaceBack();
    blocks.RewindToMark();
    auto* wider = blocks.EmplaceBackMulti(13);
    ASSERT_EQ(blocks.OccupiedSlots(), 17U);
    ASSERT_EQ(blocks.CapacitySlots(), 32U);
    ASSERT_EQ(&*blocks.Mark(), wider);
    blocks.RewindToMark();
    ASSERT_EQ(blocks.EmplaceBackMulti(16), wider);
    ASSERT_EQ(blocks.EmplaceBackMulti(7), row);
    ASSERT_EQ(blocks.CapacitySlots(), 32U);
    blocks.Clear();
    ASSERT_EQ(blocks.CapacitySlots(), 4U);
    ASSERT_TRUE(blocks.Begin() == blocks.Mark());
}

TEST(AADTest, TestBlockListMarkDefaultsToStart) {
    BlockList_<double, 4> blocks;
    ASSERT_TRUE(blocks.Mark() == blocks.Begin());
    blocks.EmplaceBackMulti(3);
    blocks.RewindToMark();
    ASSERT_EQ(blocks.Size(), 0);
}

TEST(AADTest, TestBlockListClearResetsMark) {
    BlockList_<double, 4> blocks;
    blocks.EmplaceBackMulti(4);
    blocks.EmplaceBackMulti(2);
    blocks.SetMark();
    blocks.Clear();
    ASSERT_TRUE(blocks.Mark() == blocks.Begin());
    blocks.EmplaceBackMulti(3);
    blocks.RewindToMark();
    ASSERT_EQ(blocks.Size(), 0);
}

TEST(AADTest, TestBlockListStorageIncludesPaddingAndRetainsCapacityAfterRewind) {
    BlockList_<double, 4> blocks;
    ASSERT_EQ(blocks.AllocatedBlocks(), 1);
    ASSERT_EQ(blocks.OccupiedSlots(), 0);
    blocks.EmplaceBackMulti(3);
    blocks.SetMark();
    blocks.EmplaceBackMulti(2);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    ASSERT_EQ(blocks.OccupiedSlots(), 6);
    blocks.RewindToMark();
    ASSERT_EQ(blocks.OccupiedSlots(), 3);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    blocks.Rewind();
    ASSERT_EQ(blocks.OccupiedSlots(), 0);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    blocks.EmplaceBackMulti(4);
    ASSERT_EQ(blocks.OccupiedSlots(), 4);
    blocks.SetMark();
    ASSERT_EQ(blocks.OccupiedSlots(), 4);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    blocks.Clear();
    ASSERT_EQ(blocks.OccupiedSlots(), 0);
    ASSERT_EQ(blocks.AllocatedBlocks(), 1);
}

TEST(AADTest, TestBlockListLiveRangesExcludeUnoccupiedAndRewoundStorage) {
    BlockList_<double, 4> blocks;
    std::vector<std::pair<const double*, const double*>> ranges;
    const auto collect = [&] {
        ranges.clear();
        blocks.ForEachLiveRange([&](const double* first, const double* last) { ranges.emplace_back(first, last); });
    };
    collect();
    ASSERT_TRUE(ranges.empty());
    const auto* first = blocks.EmplaceBackMulti(4);
    collect();
    ASSERT_EQ(ranges.size(), 1);
    ASSERT_EQ(ranges[0].first, first);
    ASSERT_EQ(ranges[0].second, first + 4);
    blocks.SetMark();
    const auto* second = blocks.EmplaceBackMulti(2);
    collect();
    ASSERT_EQ(ranges.size(), 2);
    ASSERT_EQ(ranges[1].first, second);
    ASSERT_EQ(ranges[1].second, second + 2);
    blocks.RewindToMark();
    collect();
    ASSERT_EQ(ranges.size(), 1);
    ASSERT_EQ(ranges[0].second, first + 4);
    ASSERT_EQ(blocks.AllocatedBlocks(), 2);
    blocks.Rewind();
    collect();
    ASSERT_TRUE(ranges.empty());
    blocks.EmplaceBack();
    collect();
    ASSERT_EQ(ranges.size(), 1);
    ASSERT_EQ(ranges[0].second, first + 1);
}
