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
        void CountCompile(size_t codeBytes, double compileSeconds);
        struct DualArgs_ {
            const void* statements_;
            size_t remaining_;
            const void* weights_;
            const std::uint32_t* targets_;
            void* adjoints_;
            const void* outputs_;
        };
        using Dual_ = std::uint64_t (*)(const DualArgs_*);
        Dual_ ResolveDual();

        using Operation_ = bool (*)(void*, size_t) noexcept;
        using Visit_ = void (*)(const void*, size_t, void*, const Operation_*);
        Visit_ ResolveVisit(bool shared);

        struct SharedSweepArgs_ {
            const void* nodes_;
            size_t inputs_;
            size_t size_;
            double* gradHigh_;
            double* gradLow_;
            double* tangHigh_;
            double* tangLow_;
            double* prodHigh_;
            double* prodLow_;
            size_t makeGradient_;
        };
        using SharedSweep_ = int (*)(const SharedSweepArgs_*);
        SharedSweep_ ResolveSharedForward(size_t lanes);
        SharedSweep_ ResolveSharedReverse(size_t lanes);

        // Checked arithmetic can raise a retry. Never unwind through generated code.
        template <class F_> struct Visitor_ {
            const F_& fn_;
            std::exception_ptr& error_;

            template <int Kind_> static bool Apply(void* opaque, size_t row) noexcept {
                auto& context = *static_cast<Visitor_*>(opaque);
                try {
                    context.fn_(row, std::integral_constant<int, Kind_>{});
                    return true;
                } catch (...) {
                    context.error_ = std::current_exception();
                    return false;
                }
            }
        };

        template <class F_> void RunVisit(Visit_ visit, const void* nodes, size_t count, const F_& fn) {
            using V_ = Visitor_<F_>;
            std::exception_ptr error;
            V_ context{fn, error};
            const Operation_ operations[]{&V_::template Apply<0>, &V_::template Apply<1>, &V_::template Apply<2>};
            visit(nodes, count, &context, operations);
            if (error)
                std::rethrow_exception(error);
        }
    } // namespace Jit
} // namespace Dal::AAD
