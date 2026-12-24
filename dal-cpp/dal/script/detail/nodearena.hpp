#pragma once

#include <cstddef>

namespace Dal::Script::Detail {
    // Allocation is local to one parse. Subtrees can be detached or rewritten after it ends.
    class NodeArena_ {
        struct Block_;
        NodeArena_* previous_;
        Block_* block_ = nullptr;
        size_t capacity_;
        size_t used_ = 0;
        size_t allocations_ = 0;

        void Seal() noexcept;
        void* Allocate(size_t bytes);

    public:
        explicit NodeArena_(size_t initialBytes) noexcept;
        ~NodeArena_();
        NodeArena_(const NodeArena_&) = delete;
        NodeArena_& operator=(const NodeArena_&) = delete;

        static constexpr size_t Storage(size_t bytes) noexcept {
            constexpr size_t ALIGNMENT = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
            return ((bytes + ALIGNMENT - 1) / ALIGNMENT + 1) * ALIGNMENT;
        }
        static void* New(size_t bytes);
        static void Delete(void* storage) noexcept;
    };
} // namespace Dal::Script::Detail
