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
    class TapNode_ {
        const size_t n_;

        double adjoint_ = 0;
        double* pDerivatives_ = nullptr;
        double* pAdjoints_ = nullptr;
        double** pAdjPtrs_ = nullptr;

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
        template <size_t R_>
        static void PropagateThree(double** destinations, const double* derivatives, const double* DAL_AAD_RESTRICT_ source) {
            PropagateResults<false>(destinations[0], source, derivatives[0], R_);
            PropagateResults<false>(destinations[1], source, derivatives[1], R_);
            PropagateResults<false>(destinations[2], source, derivatives[2], R_);
        }

        template <bool Vector_> void PropagateSingle(double* seed) {
            if (IsNonZero(*seed)) {
                double** destinations = pAdjPtrs_;
                const double* derivatives = pDerivatives_;
                const auto scatter = [&](size_t i) { *destinations[i] += Vector_ ? derivatives[i] * *seed : *seed * derivatives[i]; };
                switch (n_) {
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
                    for (size_t i = 0; i < n_; ++i)
                        scatter(i);
                }
            }
            *seed = 0.0;
        }

    public:
        explicit TapNode_(size_t n = 0) : n_(n) {}

        [[nodiscard]] size_t NumArguments() const { return n_; }

        double& Adjoint() { return adjoint_; }

        double& Adjoint(size_t n) { return pAdjoints_[n]; }

        void PropagateOne() {
            if (n_)
                PropagateSingle<false>(&adjoint_);
        }

        template <size_t R_ = 0> void PropagateAll(size_t numAdj) {
            if constexpr (R_ != 0)
                numAdj = R_;
            if (!n_)
                return;
            // One seed needs just one zero check, including for non-finite derivatives.
            if constexpr (R_ == 1)
                return PropagateSingle<true>(pAdjoints_);
            if (numAdj >= 32 && !(IsNonZero(pAdjoints_[0]) && IsNonZero(pAdjoints_[1]))) {
                // Only positive zeros can be left untouched when consuming a sparse seed.
                auto* end = pAdjoints_ + numAdj;
                auto* first = std::find_if(pAdjoints_, end, HasBits<false>);
                if (first == end)
                    return;
                if (IsNonZero(*first) && std::none_of(first + 1, end, HasBits<false>)) {
                    const auto lane = first - pAdjoints_;
                    for (size_t i = 0; i < n_; ++i)
                        pAdjPtrs_[i][lane] += pDerivatives_[i] * *first;
                    *first = 0.0;
                    return;
                }
            }
            if (std::any_of(pAdjoints_, pAdjoints_ + numAdj, IsNonZero)) {
                double** destinations = pAdjPtrs_;
                const double* derivatives = pDerivatives_;
                const double* source = pAdjoints_;
                if constexpr (R_ >= 8 && R_ <= 16) {
                    if (n_ == 3 && std::isfinite(derivatives[0]) && std::isfinite(derivatives[1]) && std::isfinite(derivatives[2])) {
                        PropagateThree<R_>(destinations, derivatives, source);
                        std::fill_n(pAdjoints_, R_, 0.0);
                        return;
                    }
                }
                for (size_t i = 0; i < n_; ++i) {
                    const double derivative = derivatives[i];
                    if (std::isfinite(derivative))
                        PropagateResults<false>(destinations[i], source, derivative, numAdj);
                    else
                        PropagateNonFiniteResults(destinations[i], source, derivative, numAdj);
                }
            }
            // Same consumed-adjoint zeroing as PropagateOne: repeated sweeps must
            // not re-propagate stale slots. Leaves (n_ == 0) retain theirs for harvest.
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
