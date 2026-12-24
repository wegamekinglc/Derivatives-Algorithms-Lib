#pragma once

#include <cstddef>
#include <dal/math/specialfunctions.hpp>

#if defined(_MSC_VER)
#include <intrin.h>
#define DAL_NORMAL_NOINLINE __declspec(noinline)
#else
#define DAL_NORMAL_NOINLINE __attribute__((noinline))
#endif

// Scalar and baseline SIMD units share these ISA flags and Horner rounding.
#if defined(__FMA__) || (defined(_MSC_VER) && defined(__AVX2__)) || defined(__ARM_FEATURE_FMA)
#define DAL_NORMAL_FMA
#endif

namespace Dal::Math::Detail {
    inline constexpr double NORMAL_A[] = {-3.969683028665376e+01, 2.209460984245205e+02,  -2.759285104469687e+02,
                                          1.383577518672690e+02,  -3.066479806614716e+01, 2.506628277459239e+00};
    inline constexpr double NORMAL_B[] = {-5.447609879822406e+01, 1.615858368580409e+02,  -1.556989798598866e+02,
                                          6.680131188771972e+01,  -1.328068155288572e+01, 1.0};

    // Expand the fixed Horner stages so scalar builds do not retain an indexed loop.
    template <class O_, size_t I_> typename O_::Vector_ CentralPolynomial(typename O_::Vector_ r, const double* coefficients) {
        if constexpr (I_ == 0)
            return O_::Broadcast(coefficients[0]);
        else
            return O_::MultiplyAdd(CentralPolynomial<O_, I_ - 1>(r, coefficients), r, O_::Broadcast(coefficients[I_]));
    }

    template <class O_> typename O_::Vector_ CentralInverse(typename O_::Vector_ x) {
        const auto z = O_::Subtract(x, O_::Broadcast(0.5));
        const auto r = O_::Multiply(z, z);
        const auto numerator = CentralPolynomial<O_, 5>(r, NORMAL_A);
        const auto denominator = CentralPolynomial<O_, 5>(r, NORMAL_B);
        return O_::Divide(O_::Multiply(numerator, z), denominator);
    }

    inline unsigned TrailingZero32(unsigned mask) {
#if defined(_MSC_VER)
        unsigned long index = 0;
        _BitScanForward(&index, mask);
        return static_cast<unsigned>(index);
#else
        return static_cast<unsigned>(__builtin_ctz(mask));
#endif
    }

    template <class O_>
    DAL_NORMAL_NOINLINE void PatchTailLanes(double* dst, typename O_::Vector_ x, typename O_::Vector_ central, unsigned mask) {
        double orig[O_::WIDTH];
        O_::Store(orig, x);
        if (mask != 0U)
            O_::StoreMasked(dst, mask, central);
        unsigned tail = (~mask) & ((1U << O_::WIDTH) - 1U);
        while (tail != 0U) {
            const unsigned lane = TrailingZero32(tail);
            dst[lane] = InverseNCDF(orig[lane], false, false);
            tail &= tail - 1U;
        }
    }

    template <class O_> void InverseNormalVector(double* values, size_t n) {
        constexpr unsigned FULL_MASK = (1U << O_::WIDTH) - 1U;
        size_t i = 0;
        for (; i + O_::WIDTH <= n; i += O_::WIDTH) {
            const auto x = O_::Load(values + i);
            const unsigned mask = O_::CentralMask(x);
            const auto central = CentralInverse<O_>(x);
            if (mask == FULL_MASK)
                O_::Store(values + i, central);
            else
                PatchTailLanes<O_>(values + i, x, central, mask);
        }
        for (; i < n; ++i)
            values[i] = InverseNCDF(values[i], false, false);
    }

    void InverseNormalAvx2(double* values, size_t n);
    void InverseNormalAvx2Fma(double* values, size_t n);
    void InverseNormalAvx512(double* values, size_t n);
    void InverseNormalAvx512Fma(double* values, size_t n);
} // namespace Dal::Math::Detail
