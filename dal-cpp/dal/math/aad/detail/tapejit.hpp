#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <type_traits>

namespace Dal::AAD {
    class TapNode_;

    namespace Jit {
        using Sweep_ = void (*)(TapNode_*, TapNode_*, size_t);
        Sweep_ ResolveSweep(bool multi, size_t width);
        void CountSweep(bool jit);
        using Dual_ = std::uint64_t (*)(const void*, size_t, const void*, const std::uint32_t*, void*, const void*);
        Dual_ ResolveDual();

        using Operation_ = bool (*)(void*, size_t) noexcept;
        using Visit_ = void (*)(const void*, size_t, void*, const Operation_*);
        Visit_ ResolveVisit(bool shared);

        // Checked arithmetic can raise a retry. Never unwind through generated code.
        template <class F_> struct Visitors_ {
            const F_& fn_;
            std::exception_ptr error_;

            template <int Kind_> static bool Apply(void* opaque, size_t row) noexcept {
                auto& context = *static_cast<Visitors_*>(opaque);
                try {
                    context.fn_(row, std::integral_constant<int, Kind_>{});
                    return true;
                } catch (...) {
                    context.error_ = std::current_exception();
                    return false;
                }
            }

            void Run(Visit_ visit, const void* nodes, size_t count) {
                const Operation_ operations[]{&Apply<0>, &Apply<1>, &Apply<2>};
                visit(nodes, count, this, operations);
                if (error_)
                    std::rethrow_exception(error_);
            }
        };
    } // namespace Jit
} // namespace Dal::AAD
