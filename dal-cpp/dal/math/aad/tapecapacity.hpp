#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>
#include <thread>

namespace Dal::AAD {
    class Tape_;
    class BlockAllocationTicket_;
    class TapeCapacityScope_;
    [[nodiscard]] size_t TapeCleanupCapacityBytes();

    class TapeCapacityBudget_ {
        using Sizes_ = std::array<size_t, 4>;
        const size_t limitBytes_;
        std::atomic<size_t> capacityBytes_{0};
        std::atomic<size_t> peakBytes_{0};
        size_t activeScopes_ = 0;
        size_t cleanupBytes_ = 0;
        std::mutex mutex_;
        void SetCapacity(size_t bytes) noexcept;
        // Keep the first worker inline. Additional entries need stable addresses during concurrent admission.
        const Tape_* firstTape_ = nullptr;
        Sizes_ firstSizes_{};
        std::map<const Tape_*, Sizes_> otherTapes_;
        friend class TapeCapacityScope_;

    public:
        explicit TapeCapacityBudget_(size_t limitBytes);
        ~TapeCapacityBudget_() noexcept;
        TapeCapacityBudget_(const TapeCapacityBudget_&) = delete;
        TapeCapacityBudget_& operator=(const TapeCapacityBudget_&) = delete;
        [[nodiscard]] size_t LimitBytes() const;
        [[nodiscard]] size_t CapacityBytes() const;
        [[nodiscard]] size_t PeakCapacityBytes() const;
    };

    // The request budget outlives all scopes; close recordings before closing their capacity scope.
    // Detached worker tapes remain charged until budget destruction or their next admission.
    class TapeCapacityScope_ {
        TapeCapacityBudget_* budget_;
        TapeCapacityBudget_::Sizes_ initialSizes_{};
        TapeCapacityBudget_::Sizes_* sizes_ = &initialSizes_;
        std::array<const void*, std::tuple_size_v<TapeCapacityBudget_::Sizes_>> lists_{};
        size_t cleanupBytes_ = 0;
        std::thread::id owner_ = std::this_thread::get_id();

        void AdmitTape(bool reserveCleanup);
        void ReserveCleanup();
        void CancelAdmission() noexcept;
        size_t Slot(const void* list);
        void Reserve(size_t slot, size_t bytes, bool replacement);
        void Release(size_t slot, size_t bytes) noexcept;
        friend class BlockAllocationTicket_;
        friend void ReleaseBlockAllocation(const void*, size_t) noexcept;

    public:
        explicit TapeCapacityScope_(TapeCapacityBudget_* budget);
        // Reserve the largest single replacement payload throughout this worker's execution.
        TapeCapacityScope_(TapeCapacityBudget_* budget, bool reserveCleanup);
        ~TapeCapacityScope_() noexcept;
        TapeCapacityScope_(const TapeCapacityScope_&) = delete;
        TapeCapacityScope_& operator=(const TapeCapacityScope_&) = delete;
        void Close();
    };
} // namespace Dal::AAD
