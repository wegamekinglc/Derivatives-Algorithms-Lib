#include <algorithm>
#include <atomic>
#include <limits>
#include <typeinfo>
#include <utility>

#include <dal/platform/platform.hpp>
#include <dal/script/detail/nodearena.hpp>
#include <dal/script/node.hpp>
#include <dal/script/visitor/all.hpp>

namespace Dal::Script::Detail {
    namespace {
        thread_local NodeArena_* currentArena = nullptr;
        constexpr size_t ALIGNMENT = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
        constexpr size_t MAX_BLOCK = 16384;
    } // namespace

    struct alignas(ALIGNMENT) NodeArena_::Block_ {
        // Reserve one reference per possible slot up front. Closing the block returns unused
        // references, including the arena's own. Detached nodes may die on separate threads.
        std::atomic<size_t> references_;

        struct alignas(ALIGNMENT) Slot_ {
            Block_* owner_;
        };

        void Release(size_t count) noexcept {
            if (references_.fetch_sub(count, std::memory_order_acq_rel) == count)
                ::operator delete(this);
        }
    };

    NodeArena_::NodeArena_(size_t initialBytes) noexcept : previous_(currentArena), capacity_(std::min(initialBytes, MAX_BLOCK)) {
        currentArena = this;
    }

    NodeArena_::~NodeArena_() {
        currentArena = previous_;
        Seal();
    }

    void NodeArena_::Seal() noexcept {
        if (block_) {
            block_->Release(capacity_ / ALIGNMENT + 1 - allocations_);
            block_ = nullptr;
        }
    }

    void* NodeArena_::Allocate(size_t bytes) {
        static_assert(sizeof(Block_::Slot_) == ALIGNMENT);
        const size_t rounded = Storage(bytes);
        if (!block_ || rounded > capacity_ - used_) {
            if (block_) {
                Seal();
                capacity_ = std::min(2 * capacity_, MAX_BLOCK);
            }
            capacity_ = std::max(capacity_, rounded);
            block_ = new (::operator new(sizeof(Block_) + capacity_)) Block_{capacity_ / ALIGNMENT + 1};
            used_ = 0;
            allocations_ = 0;
        }
        auto* slot = new (reinterpret_cast<std::byte*>(block_ + 1) + used_) Block_::Slot_{block_};
        used_ += rounded;
        ++allocations_;
        return slot + 1;
    }

    void* NodeArena_::New(size_t bytes) {
        if (currentArena && bytes <= MAX_BLOCK - sizeof(Block_::Slot_))
            return currentArena->Allocate(bytes);
        if (bytes > std::numeric_limits<size_t>::max() - sizeof(Block_::Slot_))
            throw std::bad_alloc();
        auto* slot = new (::operator new(sizeof(Block_::Slot_) + bytes)) Block_::Slot_{nullptr};
        return slot + 1;
    }

    void NodeArena_::Delete(void* storage) noexcept {
        if (!storage)
            return;
        auto* slot = static_cast<Block_::Slot_*>(storage) - 1;
        if (slot->owner_)
            slot->owner_->Release(1);
        else
            ::operator delete(slot);
    }
} // namespace Dal::Script::Detail

namespace Dal::Script {
    void* Node_::operator new(size_t bytes) { return Detail::NodeArena_::New(bytes); }

    void Node_::operator delete(void* storage) noexcept { Detail::NodeArena_::Delete(storage); }

    void* Node_::operator new(size_t bytes, const std::nothrow_t&) noexcept {
        try {
            return Node_::operator new(bytes);
        } catch (...) {
            return nullptr;
        }
    }

    namespace {
        template <class Extremum_> void ReleaseFoldedArguments(Extremum_& node) {
            if (node.arguments_.empty())
                return;

            // A variadic extremum can own a long chain of binary left operands.
            auto& left = node.arguments_.front();
            while (left && typeid(*left) == typeid(Extremum_) && !left->arguments_.empty()) {
                auto released = std::move(left);
                left = std::move(released->arguments_.front());
            }
        }
    } // namespace

    NodeMax_::~NodeMax_() { ReleaseFoldedArguments(*this); }
    NodeMin_::~NodeMin_() { ReleaseFoldedArguments(*this); }
} // namespace Dal::Script
