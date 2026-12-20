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
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include <dal/math/aad/blockallocation.hpp>
#include <dal/math/aad/profilinghooks.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::AAD {

    template <class T_, size_t BLOCK_SIZE_, bool Overwrite_ = false, size_t MaxReserve_ = BLOCK_SIZE_, size_t Increment_ = BLOCK_SIZE_>
    class BlockList_ {
    private:
        static constexpr bool VARIABLE = MaxReserve_ > BLOCK_SIZE_;
        static_assert(MaxReserve_ >= BLOCK_SIZE_ && (!VARIABLE || Overwrite_));
        static_assert(Increment_ > 0 && BLOCK_SIZE_ % Increment_ == 0);

        // The tape initializes live edges and vector lanes on append, including after a rewind.
        struct UninitializedBlock_ : std::array<T_, BLOCK_SIZE_> {
            UninitializedBlock_() noexcept {}
        };

        // An unusually wide node still needs a single contiguous range.
        class VariableBlock_ {
            static constexpr auto LANE_ALIGNMENT = std::align_val_t{64};
            struct DeleteLanes_ {
                void operator()(double* values) const noexcept { ::operator delete(values, LANE_ALIGNMENT); }
            };
            using Delete_ = std::conditional_t<std::is_same_v<T_, double>, DeleteLanes_, std::default_delete<T_[]>>;
            std::unique_ptr<T_[], Delete_> values_;
            size_t size_;

            static T_* Allocate(size_t size) {
                if constexpr (std::is_same_v<T_, double>) {
                    // Keep each eight-lane row on a single cache line, including after block rollover.
                    REQUIRE(size <= std::numeric_limits<size_t>::max() / sizeof(double), "BlockList: vector payload size overflow");
                    auto* values = static_cast<double*>(::operator new(size * sizeof(double), LANE_ALIGNMENT));
                    std::uninitialized_default_construct_n(values, size);
                    return values;
                } else
                    return new T_[size];
            }

        public:
            explicit VariableBlock_(size_t size) : values_(Allocate(size)), size_(size) {}
            [[nodiscard]] size_t size() const { return size_; }
            [[nodiscard]] const T_* data() const { return values_.get(); }
            T_* begin() { return values_.get(); }
            T_* end() { return begin() + size_; }
            const T_* begin() const { return data(); }
            const T_* end() const { return begin() + size_; }
        };

        using FixedBlock_ = std::conditional_t<Overwrite_, UninitializedBlock_, std::array<T_, BLOCK_SIZE_>>;
        using Block_ = std::conditional_t<VARIABLE, VariableBlock_, FixedBlock_>;
        static_assert(!Overwrite_ || std::is_trivial_v<T_>);
        std::list<Block_> data_;
        using iterator = typename std::list<Block_>::iterator;
        using const_iterator = typename std::list<Block_>::const_iterator;
        using block_iter = decltype(std::declval<Block_&>().begin());
        using const_block_iter = decltype(std::declval<const Block_&>().begin());

        iterator currBlock_;
        iterator lastBlock_;

        block_iter nextSpace_;
        block_iter lastSpace_;

        iterator markedBlock_;
        block_iter markedSpace_;

        void AppendBlock(size_t size) {
            if constexpr (VARIABLE)
                data_.emplace_back(size);
            else
                data_.emplace_back();
        }

        static size_t BlockSize(size_t count) {
            if constexpr (!VARIABLE)
                return BLOCK_SIZE_;
            if (count <= Increment_)
                return BLOCK_SIZE_;
            // Fit whole rows before rounding, so a row just over half a block does not waste the other half.
            if (count < BLOCK_SIZE_)
                count *= 1 + (BLOCK_SIZE_ - 1) / count;
            return (1 + (count - 1) / Increment_) * Increment_;
        }

        void NewBlock(size_t count = 1) {
            const size_t size = BlockSize(count);
            if (TapeCapacityActive())
                NewBudgetedBlock(size);
            else
                AppendBlock(size);
#if defined(DAL_ENABLE_AAD_PROFILING)
            RecordBlockAllocation(size * sizeof(T_));
#endif
            lastBlock_ = std::prev(data_.end());
        }

#if defined(__GNUC__) || defined(__clang__)
        __attribute__((cold, noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        void NewBudgetedBlock(size_t size) {
            BlockAllocationTicket_ allocation(this, size * sizeof(T_));
            AppendBlock(size);
            allocation.Commit();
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

#if defined(__GNUC__) || defined(__clang__)
        __attribute__((cold, noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        void NextBlock(size_t count = 1) {
            if (currBlock_ == lastBlock_)
                NewBlock(count);
            else if constexpr (VARIABLE) {
                if (count > BLOCK_SIZE_)
                    PrepareWideBlock(count);
            }
            ++currBlock_;
            nextSpace_ = currBlock_->begin();
            lastSpace_ = currBlock_->end();
        }

        void PrepareWideBlock(size_t count) {
            const auto first = std::next(currBlock_);
            auto next = first;
            while (next != data_.end() && next->size() < count)
                ++next;
            if (next == data_.end()) {
                NewBlock(count);
                next = lastBlock_;
            }
            // A mark at the previous end must point at the row, even after reusing a narrower suffix.
            if (first != next) {
                data_.splice(first, data_, next);
                lastBlock_ = std::prev(data_.end());
            }
        }

        [[nodiscard]] size_t SlotsBefore(const_iterator position) const {
            if constexpr (!VARIABLE)
                return static_cast<size_t>(std::distance(data_.cbegin(), position)) * BLOCK_SIZE_;
            size_t slots = 0;
            for (auto it = data_.cbegin(); it != position; ++it)
                slots += it->size();
            return slots;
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
            SetCurrentToLastBlock();
            ResetMark();
        }

        // The next append must initialize every live slot, including the first block.
        void ClearForOverwrite() {
            static_assert(std::is_trivially_destructible_v<T_>);
            if (data_.size() > 1) {
                const size_t released = (CapacitySlots() - BLOCK_SIZE_) * sizeof(T_);
                if constexpr (Overwrite_)
                    data_.erase(std::next(data_.begin()), data_.end());
                else
                    // Retain the newest node block so later blocks can use nearby addresses.
                    data_.erase(data_.begin(), lastBlock_);
                ReleaseBlockAllocation(this, released);
            }
            SetCurrentToLastBlock();
            ResetMark();
        }

        void Clear() {
            if constexpr (Overwrite_) {
                ClearForOverwrite();
            } else if (TapeCapacityActive()) {
                ClearBudgeted();
            } else {
                data_.clear();
                NewBlock();
                SetCurrentToLastBlock();
                ResetMark();
            }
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
        [[nodiscard]] size_t CapacitySlots() const { return VARIABLE ? SlotsBefore(data_.cend()) : data_.size() * BLOCK_SIZE_; }

        [[nodiscard]] bool Contains(const T_* element) const {
            const auto less = std::less<const T_*>();
            for (auto block = data_.cbegin();; ++block) {
                const bool current = block == const_iterator(currBlock_);
                const T_* first = block->data();
                const T_* last = current ? first + std::distance(currBlock_->begin(), nextSpace_) : first + block->size();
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
                const T_* last = current ? first + std::distance(currBlock_->begin(), nextSpace_) : first + block->size();
                if (first != last)
                    visit(first, last);
                if (current)
                    return;
            }
        }

        // Includes unused tails skipped when a contiguous allocation moves to the next block.
        [[nodiscard]] size_t OccupiedSlots() const {
            return SlotsBefore(currBlock_) + static_cast<size_t>(std::distance(currBlock_->begin(), nextSpace_));
        }

        void Memset(unsigned char val) {
            for (auto& arr : data_)
                std::memset(&*arr.begin(), val, arr.size() * sizeof(T_));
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
            static_assert(N_ > 0 && N_ <= MaxReserve_);
            if (std::distance(nextSpace_, lastSpace_) < static_cast<int>(N_))
                NextBlock(N_);
            auto old_next = nextSpace_;
            nextSpace_ += N_;
            return &*old_next;
        }

        T_* EmplaceBackMulti(const size_t& n) {
            REQUIRE(n > 0 && n <= MaxReserve_, "EmplaceBackMulti: n out of range");
            if (std::distance(nextSpace_, lastSpace_) < static_cast<int>(n))
                NextBlock(n);
            auto old_next = nextSpace_;
            nextSpace_ += n;
            return &*old_next;
        }

        void SetMark() { ResetMark(); }

        auto GetPosition() {
            if (nextSpace_ == lastSpace_)
                NextBlock();
            return End();
        }

        auto GetPosition() const { return End(); }

        auto GetZeroPosition() { return Begin(); }

        auto GetZeroPosition() const { return Begin(); }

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
                // The final live block need not have a successor, even at a mark.
                if (currSpace_ == lastSpace_) {
                    ++currBlock_;
                    firstSpace_ = currBlock_->begin();
                    lastSpace_ = currBlock_->end();
                    currSpace_ = firstSpace_;
                }
                ++currSpace_;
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

            reference operator*() const { return currSpace_ == lastSpace_ ? *std::next(currBlock_)->begin() : *currSpace_; }
            pointer operator->() const { return &operator*(); }

            bool operator==(const IteratorImpl_& rhs) {
                if (currBlock_ == rhs.currBlock_)
                    return currSpace_ == rhs.currSpace_;
                // The previous end and the next begin describe the same position.
                return (currSpace_ == lastSpace_ && rhs.currSpace_ == rhs.firstSpace_ && std::next(currBlock_) == rhs.currBlock_) ||
                       (rhs.currSpace_ == rhs.lastSpace_ && currSpace_ == firstSpace_ && std::next(rhs.currBlock_) == currBlock_);
            }

            bool operator!=(const IteratorImpl_& rhs) { return !(*this == rhs); }
        };

        using Iterator_ = IteratorImpl_<false>;
        using ConstIterator_ = IteratorImpl_<true>;

        // Visit [first, last) backwards, testing the block boundary only once per contiguous range.
        template <class F_> static void ForEachReverse(Iterator_ first, Iterator_ last, const F_& visit) {
            if (first == last)
                return;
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
