#ifdef DAL_AAD_JIT_X64
#include <cmath>
#ifndef _WIN32
#include <immintrin.h>
#endif

#include <dal/math/aad/detail/jit.hpp>

namespace Dal::AAD::Jit {
    namespace {
#ifdef _WIN32
        // Win64 passes a pointer to four stack-spilled lanes in RCX to avoid vector ABI variance.
        template <bool LOG_> void Unary(double* values) {
            for (size_t i = 0; i < 4; ++i)
                values[i] = LOG_ ? std::log(values[i]) : std::exp(values[i]);
        }
#else
        // The generated System V call passes and returns all four lanes in YMM0.
        template <bool LOG_> __m256d Unary(__m256d x) {
            Pack_ values;
            _mm256_storeu_pd(values.data(), x);
            for (auto& v : values)
                v = LOG_ ? std::log(v) : std::exp(v);
            return _mm256_loadu_pd(values.data());
        }
#endif
    } // namespace

    std::uintptr_t UnaryAddress(Op_ op) { return reinterpret_cast<std::uintptr_t>(op == Op_::EXP ? &Unary<false> : &Unary<true>); }
} // namespace Dal::AAD::Jit
#endif
