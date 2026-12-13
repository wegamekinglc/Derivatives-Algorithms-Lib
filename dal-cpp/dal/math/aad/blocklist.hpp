/*
 * Modified by wegamekinglc on 2020/12/13.
 * Written by Antoine Savine in 2018
 * This code is the strict IP of Antoine Savine
 * License to use and alter this code for personal and commercial applications
 * is freely granted to any person or company who purchased a copy of the book
 * Modern Computational Finance: AAD and Parallel Simulations
 * Antoine Savine
 * Wiley, 2018
 * As long as this comment is preserved at the top of the file
 */

#pragma once

#include <array>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <type_traits>

#include <dal/math/aad/blockallocation.hpp>
#include <dal/math/aad/profilinghooks.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::AAD {

    template <class T_, size_t BLOCK_SIZE_> class BlockList_ {
    private:
        std::list<std::array<T_, BLOCK_SIZE_>> data_;
        using iterator = typename std::list<std::array<T_, BLOCK_SIZE_>>::iterator;
        using const_iterator = typename std::list<std::array<T_, BLOCK_SIZE_>>::const_iterator;
        using block_iter = typename std::array<T_, BLOCK_SIZE_>::iterator;
        using const_block_iter = typename std::array<T_, BLOCK_SIZE_>::const_iterator;

        iterator currBlock_;
        iterator lastBlock_;

        block_iter nextSpace_;
        block_iter lastSpace_;

        iterator markedBlock_;
        block_iter markedSpace_;

        void NewBlock() {
            if (TapeCapacityActive()) {
                NewBudgetedBlock();
                return;
            }
            data_.emplace_back();
            FinishNewBlock();
        }

#if defined(__GNUC__) || defined(__clang__)
        __attribute__((cold, noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        void NewBudgetedBlock() {
            BlockAllocationTicket_ allocation(this, sizeof(std::array<T_, BLOCK_SIZE_>));
            data_.emplace_back();
            allocation.Commit();
            FinishNewBlock();
        }

        void FinishNewBlock() {
#if defined(DAL_ENABLE_AAD_PROFILING)
            RecordBlockAllocation(sizeof(std::array<T_, BLOCK_SIZE_>));
#endif
            SetCurrentToLastBlock();
        }

        void SetCurrentToLastBlock() {
            currBlock_ = lastBlock_ = std::prev(data_.end());
            nextSpace_ = currBlock_->begin();
            lastSpace_ = currBlock_->end();
        }

        void ResetMark() {
            markedBlock_ = currBlock_;
            markedSpace_ = nextSpace_;
        }

#if defined(__GNUC__) || defined(__clang__)
        __attribute__((cold, noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        void ClearBudgeted() {
            const size_t releasedBytes = data_.size() * sizeof(std::array<T_, BLOCK_SIZE_>);
            BlockAllocationTicket_ allocation(this, sizeof(std::array<T_, BLOCK_SIZE_>), true);
            decltype(data_) replacement;
            replacement.emplace_back();
            allocation.Commit();
#if defined(DAL_ENABLE_AAD_PROFILING)
            RecordBlockAllocation(sizeof(std::array<T_, BLOCK_SIZE_>));
#endif
            data_.swap(replacement);
            replacement.clear();
            ReleaseBlockAllocation(this, releasedBytes);
            SetCurrentToLastBlock();
            ResetMark();
        }

        void NextBlock() {
            if (currBlock_ == lastBlock_)
                NewBlock();
            else {
                ++currBlock_;
                nextSpace_ = currBlock_->begin();
                lastSpace_ = currBlock_->end();
            }
        }

    public:
        struct BlockPosition_ {
            iterator currBlock_;
            block_iter nextSpace_;

            BlockPosition_() = default;
            BlockPosition_(iterator curr_block, block_iter next_space) : currBlock_(curr_block), nextSpace_(next_space) {}
        };

        BlockList_() {
            NewBlock();
            ResetMark();
        }

        void Clear() {
            if (TapeCapacityActive()) {
                ClearBudgeted();
                return;
            }
            data_.clear();
            NewBlock();
            ResetMark();
        }

        void Rewind() {
            currBlock_ = data_.begin();
            nextSpace_ = currBlock_->begin();
            lastSpace_ = currBlock_->end();
        }

        [[nodiscard]] int Size() const {
            const size_t count = OccupiedSlots();
            REQUIRE(count <= static_cast<size_t>(std::numeric_limits<int>::max()), "BlockList.Size: occupied count exceeds int range");
            return static_cast<int>(count);
        }

        [[nodiscard]] size_t AllocatedBlocks() const { return data_.size(); }

        [[nodiscard]] bool Contains(const T_* element) const {
            const auto less = std::less<const T_*>();
            for (auto block = data_.cbegin();; ++block) {
                const bool current = block == const_iterator(currBlock_);
                const T_* first = block->data();
                const T_* last = current ? first + std::distance(currBlock_->begin(), nextSpace_) : first + BLOCK_SIZE_;
                if (!less(element, first) && less(element, last))
                    return true;
                if (current)
                    return false;
            }
        }

        template <class F_> void ForEachForward(const F_& visit) {
            for (auto block = data_.begin(); block != currBlock_; ++block)
                for (auto& value : *block)
                    visit(value);
            for (auto it = currBlock_->begin(); it != nextSpace_; ++it)
                visit(*it);
        }

        template <class F_> void ForEachLiveRange(const F_& visit) const {
            for (auto block = data_.cbegin();; ++block) {
                const bool current = block == const_iterator(currBlock_);
                const T_* first = block->data();
                const T_* last = current ? first + std::distance(currBlock_->begin(), nextSpace_) : first + BLOCK_SIZE_;
                if (first != last)
                    visit(first, last);
                if (current)
                    return;
            }
        }

        // Includes unused tails skipped when a contiguous allocation moves to the next block.
        [[nodiscard]] size_t OccupiedSlots() const {
            const size_t precedingBlocks = static_cast<size_t>(std::distance(data_.cbegin(), const_iterator(currBlock_)));
            return precedingBlocks * BLOCK_SIZE_ + static_cast<size_t>(std::distance(currBlock_->begin(), nextSpace_));
        }

        void Memset(unsigned char val) {
            for (auto& arr : data_)
                std::memset(&arr[0], val, BLOCK_SIZE_ * sizeof(T_));
        }

        template <typename... Args_> T_* EmplaceBack(Args_&&... args) {
            if (nextSpace_ == lastSpace_)
                NextBlock();
            T_* emplaced = new (&*nextSpace_) T_(std::forward<Args_>(args)...);
            ++nextSpace_;
            return emplaced;
        }

        T_* EmplaceBack() {
            if (nextSpace_ == lastSpace_)
                NextBlock();
            auto old_next = nextSpace_;
            ++nextSpace_;
            return &*old_next;
        }

        template <size_t N_> T_* EmplaceBackMulti() {
            static_assert(N_ > 0 && N_ <= BLOCK_SIZE_);
            if (std::distance(nextSpace_, lastSpace_) < static_cast<int>(N_))
                NextBlock();
            auto old_next = nextSpace_;
            nextSpace_ += N_;
            return &*old_next;
        }

        T_* EmplaceBackMulti(const size_t& n) {
            REQUIRE(n > 0 && n <= BLOCK_SIZE_, "EmplaceBackMulti: n out of range");
            if (std::distance(nextSpace_, lastSpace_) < static_cast<int>(n))
                NextBlock();
            auto old_next = nextSpace_;
            nextSpace_ += n;
            return &*old_next;
        }

        void SetMark() {
            if (nextSpace_ == lastSpace_)
                NextBlock();
            ResetMark();
        }

        auto GetPosition() {
            if (nextSpace_ == lastSpace_)
                NextBlock();
            return Iterator_(currBlock_, nextSpace_, currBlock_->begin(), currBlock_->end());
        }

        auto GetPosition() const {
            if (nextSpace_ == lastSpace_)
                NextBlock();
            return ConstIterator_(currBlock_, nextSpace_, currBlock_->begin(), currBlock_->end());
        }

        auto GetZeroPosition() {
            return Iterator_(data_.begin(), data_.begin()->begin(), data_.begin()->begin(), data_.begin()->end());
        }

        auto GetZeroPosition() const {
            return ConstIterator_(data_.begin(), data_.begin()->begin(), data_.begin()->begin(), data_.begin()->end());
        }

        void RewindToMark() {
            currBlock_ = markedBlock_;
            nextSpace_ = markedSpace_;
            lastSpace_ = currBlock_->end();
        }



        template <bool Const_> class IteratorImpl_ {
        public:
            using block_iterator = std::conditional_t<Const_, const_iterator, iterator>;
            using space_iterator = std::conditional_t<Const_, const_block_iter, block_iter>;

            block_iterator currBlock_;
            space_iterator currSpace_;
            space_iterator firstSpace_;
            space_iterator lastSpace_;

            using difference_type = std::ptrdiff_t;
            using reference = std::conditional_t<Const_, const T_&, T_&>;
            using pointer = std::conditional_t<Const_, const T_*, T_*>;
            using value_type = T_;
            using iterator_category = std::bidirectional_iterator_tag;

            IteratorImpl_() = default;
            IteratorImpl_(block_iterator cb, space_iterator cs, space_iterator fs, space_iterator ls)
                : currBlock_(cb), currSpace_(cs), firstSpace_(fs), lastSpace_(ls) {}

            IteratorImpl_& operator++() {
                ++currSpace_;
                if (currSpace_ == lastSpace_) {
                    ++currBlock_;
                    firstSpace_ = currBlock_->begin();
                    lastSpace_ = currBlock_->end();
                    currSpace_ = firstSpace_;
                }
                return *this;
            }

            IteratorImpl_& operator--() {
                if (currSpace_ == firstSpace_) {
                    --currBlock_;
                    firstSpace_ = currBlock_->begin();
                    lastSpace_ = currBlock_->end();
                    currSpace_ = lastSpace_;
                }
                --currSpace_;
                return *this;
            }

            reference operator*() const { return *currSpace_; }
            pointer operator->() const { return &*currSpace_; }

            bool operator==(const IteratorImpl_& rhs) {
                return currBlock_ == rhs.currBlock_ && currSpace_ == rhs.currSpace_;
            }

            bool operator!=(const IteratorImpl_& rhs) {
                return currBlock_ != rhs.currBlock_ || currSpace_ != rhs.currSpace_;
            }
        };

        using Iterator_ = IteratorImpl_<false>;
        using ConstIterator_ = IteratorImpl_<true>;

        // Visit [first, last) backwards, testing the block boundary only once per contiguous range.
        template <class F_> static void ForEachReverse(Iterator_ first, Iterator_ last, const F_& visit) {
            auto block = last.currBlock_;
            auto end = last.currSpace_;
            for (;;) {
                const bool final = block == first.currBlock_;
                const auto begin = final ? first.currSpace_ : block->begin();
                while (end != begin)
                    visit(*--end);
                if (final)
                    return;
                end = (--block)->end();
            }
        }

        Iterator_ Begin() {
            return Iterator_(data_.begin(), data_.begin()->begin(), data_.begin()->begin(), data_.begin()->end());
        }

        inline Iterator_ begin() {
            return Begin();
        }

        Iterator_ End() { return Iterator_(currBlock_, nextSpace_, currBlock_->begin(), currBlock_->end()); }

        inline Iterator_ end() {
            return End();
        }

        ConstIterator_ Begin() const {
            return ConstIterator_(data_.begin(), data_.begin()->begin(), data_.begin()->begin(), data_.begin()->end());
        }

        inline ConstIterator_ begin() const {
            return Begin();
        }

        ConstIterator_ End() const {
            return ConstIterator_(currBlock_, nextSpace_, currBlock_->begin(), currBlock_->end());
        }

        inline ConstIterator_ end() const {
            return End();
        }

        Iterator_ Mark() {
            return Iterator_(markedBlock_, markedSpace_, markedBlock_->begin(), markedBlock_->end());
        }

        Iterator_ Find(const T_* const element) {
            Iterator_ it = End();
            Iterator_ b = Begin();

            while (it != b) {
                --it;
                if (&*it == element)
                    return it;
            }

            if (&*it == element)
                return it;

            return End();
        }

        void RewindTo(const Iterator_& position) {
            currBlock_ = position.currBlock_;
            nextSpace_ = position.currSpace_;
            lastSpace_ = currBlock_->end();
        }
    };
} // namespace Dal::AAD
