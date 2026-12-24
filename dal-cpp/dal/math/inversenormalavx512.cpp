#if defined(DAL_NORMAL_AVX512)
#if defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include <immintrin.h>

#include <dal/math/normalcentral.hpp>

namespace Dal::Math::Detail {
    namespace {
        template <bool FUSED_> struct Avx512_ {
            using Vector_ = __m512d;
            static constexpr size_t WIDTH = 8;
            static Vector_ Load(const double* values) { return _mm512_loadu_pd(values); }
            static void Store(double* values, Vector_ x) { _mm512_storeu_pd(values, x); }
            static void StoreMasked(double* values, unsigned mask, Vector_ x) {
                _mm512_mask_storeu_pd(values, static_cast<__mmask8>(mask), x);
            }
            static unsigned CentralMask(Vector_ x) {
                const __mmask8 lo = _mm512_cmp_pd_mask(x, _mm512_set1_pd(0.02425), _CMP_GE_OQ);
                const __mmask8 hi = _mm512_cmp_pd_mask(x, _mm512_set1_pd(1.0 - 0.02425), _CMP_LE_OQ);
                return static_cast<unsigned>(lo & hi);
            }
            static Vector_ Broadcast(double value) { return _mm512_set1_pd(value); }
            static Vector_ MultiplyAdd(Vector_ a, Vector_ b, Vector_ c) {
                if constexpr (FUSED_)
                    return _mm512_fmadd_pd(a, b, c);
                else
                    return _mm512_add_pd(_mm512_mul_pd(a, b), c);
            }
            static Vector_ Subtract(Vector_ a, Vector_ b) { return _mm512_sub_pd(a, b); }
            static Vector_ Multiply(Vector_ a, Vector_ b) { return _mm512_mul_pd(a, b); }
            static Vector_ Divide(Vector_ a, Vector_ b) { return _mm512_div_pd(a, b); }
        };
    } // namespace

    void InverseNormalAvx512(double* values, size_t n) { InverseNormalVector<Avx512_<false>>(values, n); }
    void InverseNormalAvx512Fma(double* values, size_t n) { InverseNormalVector<Avx512_<true>>(values, n); }
} // namespace Dal::Math::Detail
#endif
