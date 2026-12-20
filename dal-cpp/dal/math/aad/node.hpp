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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <dal/platform/consts.hpp>
#include <iostream>
#include <limits>

#if defined(__GNUC__) || defined(__clang__) || defined(_MSC_VER)
#define DAL_AAD_RESTRICT_ __restrict
#else
#define DAL_AAD_RESTRICT_
#endif
namespace Dal::AAD {
    struct TapeEdge_ {
        double derivative_;
        union {
            double* destination_;
            double secondDerivative_;
        };
    };

    // Odd tags denote entirely inline scalar expressions. Untagged offsets are byte aligned.
    namespace NodeDetail {
        constexpr int SUM = 1;
        constexpr int VECTOR_UNIT_LAST = 2;
        constexpr int PAIR = 3;
        constexpr int UNIT_LAST = 5;
        constexpr int UNIT_FIRST = 7;
        constexpr int TAG_MASK = 7;

        constexpr bool PackedWidth(size_t width) { return width == 4 || width == 8 || width == 16; }
    } // namespace NodeDetail

    class TapNode_ {
        // Weighted pairs reuse the arity word for a second nonzero displacement.
        alignas(8) std::uint32_t countOrOffset_;
        std::int32_t firstOffset_ = 0;

        double adjoint_ = 0;
        union {
            TapeEdge_* edges_ = nullptr;
            double* secondDestination_;
            double secondDerivative_;
        };
        union {
            double* pAdjoints_ = nullptr;
            double inlineDerivative_;
        };

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        std::uint64_t lifetimeOrdinal_ = 0;
        std::uint64_t lifetimeGeneration_ = 0;
#endif

        friend class Tape_;
        friend class Number_;
        friend struct NativeOperations_;
        friend auto SetNumResultsForAAD(bool, size_t);
        friend struct NumResultsResetterForAAD_;

        template <bool IgnoreSign_> static bool HasBits(double value) {
            if constexpr (sizeof(double) == sizeof(std::uint64_t) && std::numeric_limits<double>::is_iec559) {
                // Inspect magnitude bits to retain NaN/Inf without an unordered floating-point comparison.
                std::uint64_t bits;
                std::memcpy(&bits, &value, sizeof(value));
                return IgnoreSign_ ? (bits << 1) != 0 : bits != 0;
            } else {
                return value != 0.0 || (!IgnoreSign_ && std::signbit(value));
            }
        }

        static bool IsNonZero(double value) { return HasBits<true>(value); }

        // A recorded edge targets an earlier node, whose result slots cannot overlap this node's slots.
        template <bool Z_>
        static void
        PropagateResults(double* DAL_AAD_RESTRICT_ destination, const double* DAL_AAD_RESTRICT_ source, double derivative, size_t numAdj) {
            for (size_t j = 0; j < numAdj; ++j) {
                if constexpr (Z_) {
                    if (!IsNonZero(source[j]))
                        continue;
                }
                destination[j] += derivative * source[j];
            }
        }

#if defined(__GNUC__) || defined(__clang__)
        __attribute__((cold, noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        static void PropagateNonFiniteResults(double* destination, const double* source, double derivative, size_t numAdj);

        // The three destinations may alias one another. Only the source is independent across all edges.
        template <size_t R_> static void PropagateThree(const TapeEdge_* edges, const double* DAL_AAD_RESTRICT_ source) {
            PropagateResults<false>(edges[0].destination_, source, edges[0].derivative_, R_);
            PropagateResults<false>(edges[1].destination_, source, edges[1].derivative_, R_);
            PropagateResults<false>(edges[2].destination_, source, edges[2].derivative_, R_);
        }

        [[nodiscard]] bool PackedVector() const { return (firstOffset_ & NodeDetail::TAG_MASK) == NodeDetail::VECTOR_UNIT_LAST; }

        static void PropagateWeight(double* destination, const double* source, double derivative, size_t width) {
            if (std::isfinite(derivative))
                PropagateResults<false>(destination, source, derivative, width);
            else
                PropagateNonFiniteResults(destination, source, derivative, width);
        }

        void PropagatePackedVector(size_t width) const {
            const auto base = reinterpret_cast<std::uintptr_t>(this);
            auto* first = reinterpret_cast<const TapNode_*>(base - sizeof(TapNode_));
            auto* second = reinterpret_cast<const TapNode_*>(base + (firstOffset_ - NodeDetail::VECTOR_UNIT_LAST));
            auto* unit = reinterpret_cast<const TapNode_*>(base + static_cast<std::int32_t>(countOrOffset_));
            PropagateWeight(first->pAdjoints_, pAdjoints_, edges_->derivative_, width);
            PropagateWeight(second->pAdjoints_, pAdjoints_, edges_->secondDerivative_, width);
            PropagateResults<false>(unit->pAdjoints_, pAdjoints_, 1.0, width);
        }

        void PropagateInline(double seed) const {
            const auto base = reinterpret_cast<std::uintptr_t>(&adjoint_);
            const auto tag = firstOffset_ & NodeDetail::TAG_MASK;
            auto* target = reinterpret_cast<double*>(base + (firstOffset_ - tag));
            if (tag == NodeDetail::SUM) {
                *target += seed;
                *secondDestination_ += seed * inlineDerivative_;
                return;
            }
            auto* other = reinterpret_cast<double*>(base + static_cast<std::int32_t>(countOrOffset_));
            if (tag == NodeDetail::UNIT_FIRST)
                *other += seed;
            // The first weighted operand in a three-input node is the adjacent predecessor.
            auto* first = tag == NodeDetail::PAIR ? other : reinterpret_cast<double*>(base - sizeof(TapNode_));
            *first += seed * inlineDerivative_;
            *target += seed * secondDerivative_;
            if (tag == NodeDetail::UNIT_LAST)
                *other += seed;
        }

        template <bool Vector_> void Scatter(double* seed, std::uint32_t count) const {
            const auto* edges = edges_;
            const auto scatter = [&](size_t i) { *edges[i].destination_ += Vector_ ? edges[i].derivative_ * *seed : *seed * edges[i].derivative_; };
            switch (count) {
            case 0:
                break;
            case 1:
                scatter(0);
                break;
            case 2:
                scatter(0);
                scatter(1);
                break;
            case 3:
                scatter(0);
                scatter(1);
                scatter(2);
                break;
            default:
                for (size_t i = 0; i < count; ++i)
                    scatter(i);
            }
        }

        bool PropagateSparse(size_t numAdj) const {
            if (numAdj < 32 || (IsNonZero(pAdjoints_[0]) && IsNonZero(pAdjoints_[1])))
                return false;
            // Only positive zeros can be left untouched when consuming a sparse seed.
            auto* end = pAdjoints_ + numAdj;
            auto* first = std::find_if(pAdjoints_, end, HasBits<false>);
            if (first == end)
                return true;
            if (IsNonZero(*first) && std::none_of(first + 1, end, HasBits<false>)) {
                const auto lane = first - pAdjoints_;
                for (size_t i = 0; i < countOrOffset_; ++i)
                    edges_[i].destination_[lane] += edges_[i].derivative_ * *first;
                *first = 0.0;
                return true;
            }
            return false;
        }

        bool ThreeFinite() const {
            return countOrOffset_ == 3 && std::isfinite(edges_[0].derivative_) && std::isfinite(edges_[1].derivative_) &&
                   std::isfinite(edges_[2].derivative_);
        }

        template <size_t R_> void PropagateDense(size_t numAdj) const {
            if constexpr (!R_ || NodeDetail::PackedWidth(R_)) {
                if (PackedVector())
                    return PropagatePackedVector(numAdj);
            }
            if constexpr (R_ >= 8 && R_ <= 16) {
                if (ThreeFinite())
                    return PropagateThree<R_>(edges_, pAdjoints_);
            }
            for (size_t i = 0; i < countOrOffset_; ++i)
                PropagateWeight(edges_[i].destination_, pAdjoints_, edges_[i].derivative_, numAdj);
        }

        template <bool Vector_> void PropagateSingle(double* seed) {
            if (IsNonZero(*seed)) {
                auto count = countOrOffset_;
                if constexpr (!Vector_) {
                    if (firstOffset_ & 1) {
                        PropagateInline(*seed);
                        *seed = 0.0;
                        return;
                    }
                    if (firstOffset_) {
                        const auto address = reinterpret_cast<std::uintptr_t>(seed) + firstOffset_;
                        *reinterpret_cast<double*>(address) += *seed * inlineDerivative_;
                        --count;
                    }
                }
                Scatter<Vector_>(seed, count);
            }
            *seed = 0.0;
        }

    public:
        explicit TapNode_(std::uint32_t n = 0) : countOrOffset_(n) {}

        [[nodiscard]] size_t NumArguments() const {
            if (firstOffset_ & 1)
                return (firstOffset_ & NodeDetail::TAG_MASK) >= NodeDetail::UNIT_LAST ? 3 : 2;
            return PackedVector() ? 3 : countOrOffset_;
        }
        [[nodiscard]] size_t StoredEdges() const {
            if (firstOffset_ & 1)
                return 0;
            return PackedVector() ? 1 : countOrOffset_ - (firstOffset_ != 0);
        }

        double& Adjoint() { return adjoint_; }

        double& Adjoint(size_t n) { return pAdjoints_[n]; }

        void PropagateOne() {
            if (countOrOffset_)
                PropagateSingle<false>(&adjoint_);
        }

        template <size_t R_ = 0> void PropagateAll(size_t numAdj) {
            if constexpr (R_ != 0)
                numAdj = R_;
            const auto count = countOrOffset_;
            if (!count)
                return;
            // One seed needs just one zero check, including for non-finite derivatives.
            if constexpr (R_ == 1)
                return PropagateSingle<true>(pAdjoints_);
            if (PropagateSparse(numAdj))
                return;
            if (std::any_of(pAdjoints_, pAdjoints_ + numAdj, IsNonZero))
                PropagateDense<R_>(numAdj);
            // Same consumed-adjoint zeroing as PropagateOne: repeated sweeps must
            // not re-propagate stale slots. Leaves retain theirs for harvest.
            if constexpr (R_ == 32) {
                // Fixed groups keep the dense clear inline alongside the vector updates.
                for (size_t j = 0; j < R_; j += 8)
                    std::fill_n(pAdjoints_ + j, 8, 0.0);
            } else
                std::fill_n(pAdjoints_, numAdj, 0.0);
        }
    };
} // namespace Dal::AAD
#undef DAL_AAD_RESTRICT_
