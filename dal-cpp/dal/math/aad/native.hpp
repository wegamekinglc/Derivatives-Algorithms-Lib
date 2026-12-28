#pragma once

#include <algorithm>
#include <cstddef>
#include <dal/math/aad/aad.hpp>
#include <dal/utilities/exceptions.hpp>
#include <functional>

namespace Dal::AAD {
    struct NativeCapabilities_ {
        bool scalarReverse_ = true;
        bool repeatedFixedGraphReverse_ = true;
        bool intervalReverse_ = true;
        bool prefixAccumulation_ = true;
        bool vectorAdjoints_ = true;
        size_t maxAdjointWidth_ = ADJ_SIZE;
        bool scopedLifecycleValidation_ = true;
        bool numberLifetimeDiagnosticsAvailable_ = true;
        bool numberLifetimeDiagnosticsEnabled_ = false;
        bool independentNesting_ = false;
        bool reverseEvents_ = true;
        bool higherOrder_ = false;
    };

    struct NativeOperations_ {
        struct NodeLayout_ {
            size_t count_, scalar_, edges_, vector_, offset_, derivative_;
        };

        static constexpr NodeLayout_ NodeLayout() {
            static_assert(std::is_standard_layout_v<TapNode_>);
            return {offsetof(TapNode_, countOrOffset_), offsetof(TapNode_, adjoint_), offsetof(TapNode_, edges_), offsetof(TapNode_, pAdjoints_),
                    offsetof(TapNode_, firstOffset_), offsetof(TapNode_, inlineDerivative_)};
        }

        // Segmented replay registers all inputs as a contiguous prefix. A later leaf is
        // independent of these inputs unless a reverse event supplies its pullback.
        static FORCE_INLINE bool IsUnconnectedZero(const Number_& value, const TapNode_* first, size_t inputs) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            value.ValidateOperands(Tape(), "NativeAAD.IsUnconnectedZero");
#endif
            if (Value(value) != 0.0 || !value.node_ || value.node_->NumArguments() != 0 || Tape()->HasReverseEventState() || inputs > BLOCK_SIZE)
                return false;
            const std::less<const TapNode_*> less;
            return less(value.node_, first) || !less(value.node_, first + inputs);
        }

        [[nodiscard]] static constexpr NativeCapabilities_ Capabilities() {
            NativeCapabilities_ result;
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            result.numberLifetimeDiagnosticsEnabled_ = true;
#endif
            return result;
        }

        [[nodiscard]] static FORCE_INLINE Number_ ActiveRoot(const Number_& payoff, const Number_& activeZero) {
            return PayoffRoot(payoff, activeZero);
        }

        static void ValidateAdjointMode(bool multi, size_t width) { RequireMode(multi, width, "NativeAAD.ValidateAdjointMode"); }
        static FORCE_INLINE void SetSeed(Number_& number, double seed, size_t channel = 0) { Channel(number, channel, "NativeAAD.SetSeed") = seed; }
        static FORCE_INLINE void AddSeed(Number_& number, double seed, size_t channel = 0) { Channel(number, channel, "NativeAAD.AddSeed") += seed; }
        static FORCE_INLINE void ClearSeeds(const Number_& number) {
            auto* adjoints = &Channel(number, 0, "NativeAAD.ClearSeeds");
            const auto* tape = Tape();
            std::fill_n(adjoints, tape->multi_ ? tape->numAdj_ : 1, 0.0);
        }
        [[nodiscard]] static FORCE_INLINE double ReadAdjoint(const Number_& number, size_t channel = 0) {
            return Channel(number, channel, "NativeAAD.ReadAdjoint");
        }

        // Validated once per reverse-event batch to avoid repeated TLS and state checks per scalar slot.
        struct AdjointChannel_ {
            Tape_* tape_;
            size_t channel_;
            bool multi_;
            const char* operation_;

            FORCE_INLINE void RequireValidNode(const Number_& number) const {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
                number.ValidateOperands(tape_, operation_);
#endif
                if (number.node_ == nullptr)
                    Reject(operation_, "number has no tape node");
                if (number.IsPassive())
                    Reject(operation_, "passive constant requires explicit independent registration");
            }

            [[nodiscard]] FORCE_INLINE double& At(const Number_& number) const {
                RequireValidNode(number);
                if (multi_ && ((number.node_->firstOffset_ && !number.node_->PackedVector()) || number.node_->pAdjoints_ == nullptr))
                    Reject(operation_, "number has no vector adjoint storage");
                return multi_ ? number.node_->Adjoint(channel_) : number.node_->Adjoint();
            }
        };

        [[nodiscard]] static FORCE_INLINE AdjointChannel_ OpenChannel(size_t channel, const char* operation) {
            auto* tape = Tape();
            if (tape->HasReverseEventState())
                tape->RequireReverseEventState(operation);
            RequireMode(tape->multi_, tape->numAdj_, operation);
            if (channel >= (tape->multi_ ? tape->numAdj_ : 1))
                Reject(operation, "channel must be below the current adjoint width");
            return {tape, channel, tape->multi_, operation};
        }

    private:
        friend struct CurveJacobianAccess_;

        [[noreturn]] static void Reject(const char* operation, const char* constraint) { THROW(String_(operation) + " [Native]: " + constraint); }

        static FORCE_INLINE void RequireMode(bool multi, size_t width, const char* operation) {
            if (width == 0 || width > ADJ_SIZE)
                Reject(operation, "adjoint width must be positive and at most ADJ_SIZE");
            if (!multi && width != 1)
                Reject(operation, "scalar adjoint width must be one");
        }

        static FORCE_INLINE double& Channel(const Number_& number, size_t channel, const char* operation) {
            auto* tape = Tape();
            if (tape->HasReverseEventState())
                tape->RequireReverseEventState(operation);
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            number.ValidateOperands(tape, operation);
#endif
            if (number.node_ == nullptr)
                Reject(operation, "number has no tape node");
            if (number.IsPassive())
                Reject(operation, "passive constant requires explicit independent registration");
            RequireMode(tape->multi_, tape->numAdj_, operation);
            if (channel >= (tape->multi_ ? tape->numAdj_ : 1))
                Reject(operation, "channel must be below the current adjoint width");
            if (tape->multi_ && ((number.node_->firstOffset_ && !number.node_->PackedVector()) || number.node_->pAdjoints_ == nullptr))
                Reject(operation, "number has no vector adjoint storage");
            return tape->multi_ ? number.node_->Adjoint(channel) : number.node_->Adjoint();
        }
    };
} // namespace Dal::AAD
