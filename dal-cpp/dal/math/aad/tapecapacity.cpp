#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include <dal/math/aad/blockallocation.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/tapecapacity.hpp>
#include <dal/platform/platform.hpp>

namespace Dal::AAD {
    namespace {
        constexpr size_t TAPE_LISTS = 4;
        thread_local TapeCapacityScope_* activeScope = nullptr;

        size_t PayloadBytes(size_t blocks, size_t blockBytes) {
            REQUIRE(blocks <= std::numeric_limits<size_t>::max() / blockBytes, "Tape capacity: payload extent overflow");
            return blocks * blockBytes;
        }

        size_t TotalBytes(const std::array<size_t, TAPE_LISTS>& sizes) {
            size_t result = 0;
            for (const auto size : sizes) {
                REQUIRE(size <= std::numeric_limits<size_t>::max() - result, "Tape capacity: payload sum overflow");
                result += size;
            }
            return result;
        }

        std::array<size_t, TAPE_LISTS> TapePayloads(const Tape_& tape) {
            return {PayloadBytes(tape.nodes_.AllocatedBlocks(), sizeof(std::array<TapNode_, BLOCK_SIZE>)),
                    PayloadBytes(tape.edges_.CapacitySlots(), sizeof(TapeEdge_)), PayloadBytes(tape.adjointsMulti_.CapacitySlots(), sizeof(double)),
                    tape.ReverseEventCapacityBytes()};
        }

        void RequireCapacity(size_t current, size_t extra, size_t limit) {
            if (current > limit || extra > limit - current) {
                const auto required =
                    extra <= std::numeric_limits<size_t>::max() - current ? std::to_string(current + extra) : std::string("above-size_t-range");
                THROW("Tape capacity budget exceeded [required=" + required + ", limit=" + std::to_string(limit) + "]");
            }
        }
    } // namespace

    TapeCapacityBudget_::TapeCapacityBudget_(size_t limitBytes) : limitBytes_(limitBytes) {}

    TapeCapacityBudget_::~TapeCapacityBudget_() noexcept {
        if (activeScopes_ != 0)
            std::terminate();
    }

    size_t TapeCapacityBudget_::LimitBytes() const { return limitBytes_; }

    size_t TapeCapacityBudget_::CapacityBytes() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return capacityBytes_;
    }

    size_t TapeCapacityBudget_::PeakCapacityBytes() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return peakBytes_;
    }

    // Edge and vector blocks keep their first allocation across Clear().
    size_t TapeCleanupCapacityBytes() { return sizeof(std::array<TapNode_, BLOCK_SIZE>); }

    TapeCapacityScope_::TapeCapacityScope_(TapeCapacityBudget_* budget) : TapeCapacityScope_(budget, false) {}

    TapeCapacityScope_::TapeCapacityScope_(TapeCapacityBudget_* budget, bool reserveCleanup) : budget_(budget) {
        REQUIRE(budget != nullptr, "Tape capacity scope: budget must not be null");
        RequireRecordingModeChangeAllowed();
        REQUIRE(activeScope == nullptr, "Tape capacity scope: nested capacity scope is unsupported");
        try {
            // A cold Tape() allocates under this scope. An existing tape can be charged and reserved atomically.
            const bool coldCleanup = reserveCleanup && !NativeThread::retainedTape;
            if (coldCleanup)
                ReserveCleanup();
            activeScope = this;
            AdmitTape(reserveCleanup && !coldCleanup);
        } catch (...) {
            CancelAdmission();
            throw;
        }
    }

    void TapeCapacityScope_::ReserveCleanup() {
        auto& ledger = *budget_;
        const std::lock_guard<std::mutex> lock(ledger.mutex_);
        const auto bytes = TapeCleanupCapacityBytes();
        RequireCapacity(ledger.capacityBytes_, ledger.cleanupBytes_, ledger.limitBytes_);
        RequireCapacity(ledger.capacityBytes_ + ledger.cleanupBytes_, bytes, ledger.limitBytes_);
        ledger.cleanupBytes_ += bytes;
        cleanupBytes_ = bytes;
    }

    void TapeCapacityScope_::AdmitTape(bool reserveCleanup) {
        auto* tape = Tape();
        const auto sizes = TapePayloads(*tape);
        const auto capacity = TotalBytes(sizes);
        auto& ledger = *budget_;
        {
            const std::lock_guard<std::mutex> lock(ledger.mutex_);
            const bool first = !ledger.firstTape_ || ledger.firstTape_ == tape;
            size_t prior = 0;
            if (first)
                prior = TotalBytes(ledger.firstSizes_);
            else if (const auto entry = ledger.otherTapes_.find(tape); entry != ledger.otherTapes_.end())
                prior = TotalBytes(entry->second);
            const auto otherTapes = ledger.capacityBytes_ - prior - TotalBytes(initialSizes_);
            const auto available = ledger.limitBytes_ - ledger.cleanupBytes_;
            RequireCapacity(otherTapes, capacity, available);
            const auto cleanup = reserveCleanup ? TapeCleanupCapacityBytes() : 0;
            if (cleanup)
                RequireCapacity(otherTapes + capacity, cleanup, available);
            if (first) {
                ledger.firstTape_ = tape;
                sizes_ = &ledger.firstSizes_;
            } else
                sizes_ = &ledger.otherTapes_[tape];
            *sizes_ = sizes;
            lists_ = {&tape->nodes_, &tape->edges_, &tape->adjointsMulti_, tape};
            ledger.capacityBytes_ = otherTapes + capacity;
            ledger.cleanupBytes_ += cleanup;
            cleanupBytes_ += cleanup;
            ledger.peakBytes_ = std::max(ledger.peakBytes_, ledger.capacityBytes_);
            ++ledger.activeScopes_;
        }
    }

    void TapeCapacityScope_::CancelAdmission() noexcept {
        auto& ledger = *budget_;
        {
            const std::lock_guard<std::mutex> lock(ledger.mutex_);
            for (const auto bytes : initialSizes_)
                ledger.capacityBytes_ -= bytes;
            ledger.cleanupBytes_ -= cleanupBytes_;
        }
        activeScope = nullptr;
        budget_ = nullptr;
    }

    TapeCapacityScope_::~TapeCapacityScope_() noexcept { Close(); }

    void TapeCapacityScope_::Close() {
        if (!budget_)
            return;
        REQUIRE(owner_ == std::this_thread::get_id(), "Tape capacity scope: close must run on the owning thread");
        RequireRecordingModeChangeAllowed();
        auto& ledger = *budget_;
        {
            const std::lock_guard<std::mutex> lock(ledger.mutex_);
            --ledger.activeScopes_;
            ledger.cleanupBytes_ -= cleanupBytes_;
        }
        activeScope = nullptr;
        budget_ = nullptr;
    }

    size_t TapeCapacityScope_::Slot(const void* list) {
        auto found = std::find(lists_.begin(), lists_.end(), list);
        if (found == lists_.end() && sizes_ == &initialSizes_) {
            found = std::find(lists_.begin(), lists_.end(), nullptr);
            if (found != lists_.end())
                *found = list;
        }
        return static_cast<size_t>(found - lists_.begin());
    }

    void TapeCapacityScope_::Reserve(size_t slot, size_t bytes, bool replacement) {
        auto& ledger = *budget_;
        const std::lock_guard<std::mutex> lock(ledger.mutex_);
        const bool cleanup = replacement && cleanupBytes_ != 0;
        if (cleanup)
            REQUIRE(bytes <= cleanupBytes_, "Tape capacity: replacement exceeds reserved cleanup payload");
        RequireCapacity(ledger.capacityBytes_, bytes, cleanup ? ledger.limitBytes_ : ledger.limitBytes_ - ledger.cleanupBytes_);
        (*sizes_)[slot] += bytes;
        ledger.capacityBytes_ += bytes;
        ledger.peakBytes_ = std::max(ledger.peakBytes_, ledger.capacityBytes_);
    }

    void TapeCapacityScope_::Release(size_t slot, size_t bytes) noexcept {
        auto& ledger = *budget_;
        const std::lock_guard<std::mutex> lock(ledger.mutex_);
        auto& capacity = (*sizes_)[slot];
        if (bytes > capacity || bytes > ledger.capacityBytes_)
            std::terminate();
        capacity -= bytes;
        ledger.capacityBytes_ -= bytes;
    }

    BlockAllocationTicket_::BlockAllocationTicket_(const void* list, size_t bytes) : BlockAllocationTicket_(list, bytes, false) {}

    BlockAllocationTicket_::BlockAllocationTicket_(const void* list, size_t bytes, bool replacement) {
        if (activeScope != nullptr) {
            const auto slot = activeScope->Slot(list);
            if (slot != TAPE_LISTS) {
                activeScope->Reserve(slot, bytes, replacement);
                scope_ = activeScope;
                slot_ = slot;
                bytes_ = bytes;
            }
        }
    }

    BlockAllocationTicket_::~BlockAllocationTicket_() noexcept {
        if (scope_ != nullptr)
            scope_->Release(slot_, bytes_);
    }

    bool TapeCapacityActive() noexcept { return activeScope != nullptr; }

    void ReleaseBlockAllocation(const void* list, size_t bytes) noexcept {
        if (activeScope != nullptr) {
            const auto slot = activeScope->Slot(list);
            if (slot != TAPE_LISTS)
                activeScope->Release(slot, bytes);
        }
    }
} // namespace Dal::AAD
