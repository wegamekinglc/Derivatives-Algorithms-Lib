#ifdef DAL_AAD_JIT_X64
#include <cmath>
#include <limits>
#ifndef _WIN32
#include <immintrin.h>
#endif

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/specialfunctions.hpp>

namespace Dal::AAD::Jit {
    namespace {
        template <Op_ OP_> double EvalUnary(double x) {
            if constexpr (OP_ == Op_::EXP)
                return std::exp(x);
            else if constexpr (OP_ == Op_::LOG)
                return std::log(x);
            else if constexpr (OP_ == Op_::NCDF)
                return Dal::NCDF(x);
            else if constexpr (OP_ == Op_::NPDF)
                return Dal::NPDF(x);
            else
                return std::erfc(x);
        }

        double PowLeftDerivScalar(double base, double exponent, double value) {
            if (base != 0.0)
                return exponent * value / base;
            if (!std::isfinite(exponent) || exponent < 0.0 || std::trunc(exponent) != exponent)
                return std::numeric_limits<double>::quiet_NaN();
            return exponent == 1.0 ? 1.0 : 0.0;
        }

        double PowRightDerivScalar(double base, double exponent, double value) {
            if (base == 0.0)
                return exponent > 0.0 && std::isfinite(exponent) ? 0.0 : std::numeric_limits<double>::quiet_NaN();
            return std::log(base) * value;
        }

#ifdef _WIN32
        // Win64 passes pointers to four stack-spilled lanes in RCX/RDX to avoid vector ABI variance.
        template <Op_ OP_> void UnaryKernel(double* values) {
            for (size_t i = 0; i < 4; ++i)
                values[i] = EvalUnary<OP_>(values[i]);
        }

        void BinaryPow(double* lhs, const double* rhs) {
            for (size_t i = 0; i < 4; ++i)
                lhs[i] = std::pow(lhs[i], rhs[i]);
        }
#else
        // The generated System V call passes and returns four lanes in YMM0 (and YMM1 for binary ops).
        template <Op_ OP_> __m256d UnaryKernel(__m256d x) {
            Pack_ values;
            _mm256_storeu_pd(values.data(), x);
            for (auto& v : values)
                v = EvalUnary<OP_>(v);
            return _mm256_loadu_pd(values.data());
        }

        __m256d BinaryPow(__m256d a, __m256d b) {
            Pack_ lhs, rhs;
            _mm256_storeu_pd(lhs.data(), a);
            _mm256_storeu_pd(rhs.data(), b);
            for (size_t i = 0; i < 4; ++i)
                lhs[i] = std::pow(lhs[i], rhs[i]);
            return _mm256_loadu_pd(lhs.data());
        }
#endif

        template <Op_ OP_> void UnaryKernel8(double* values) {
            for (size_t i = 0; i < 8; ++i)
                values[i] = EvalUnary<OP_>(values[i]);
        }

        void BinaryPow8(double* lhs, const double* rhs) {
            for (size_t i = 0; i < 8; ++i)
                lhs[i] = std::pow(lhs[i], rhs[i]);
        }

        void PowLeftDeriv(double* valueAndOut, const double* base, const double* exponent) {
            for (size_t i = 0; i < 4; ++i)
                valueAndOut[i] = PowLeftDerivScalar(base[i], exponent[i], valueAndOut[i]);
        }

        void PowRightDeriv(double* valueAndOut, const double* base, const double* exponent) {
            for (size_t i = 0; i < 4; ++i)
                valueAndOut[i] = PowRightDerivScalar(base[i], exponent[i], valueAndOut[i]);
        }

        void PowLeftDeriv8(double* valueAndOut, const double* base, const double* exponent) {
            for (size_t i = 0; i < 8; ++i)
                valueAndOut[i] = PowLeftDerivScalar(base[i], exponent[i], valueAndOut[i]);
        }

        void PowRightDeriv8(double* valueAndOut, const double* base, const double* exponent) {
            for (size_t i = 0; i < 8; ++i)
                valueAndOut[i] = PowRightDerivScalar(base[i], exponent[i], valueAndOut[i]);
        }
    } // namespace

    std::uintptr_t UnaryAddress(Op_ op) {
        switch (op) {
        case Op_::EXP:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel<Op_::EXP>);
        case Op_::LOG:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel<Op_::LOG>);
        case Op_::NCDF:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel<Op_::NCDF>);
        case Op_::NPDF:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel<Op_::NPDF>);
        case Op_::ERFC:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel<Op_::ERFC>);
        default:
            throw Unsupported_{"Unsupported JIT unary fallback"};
        }
    }

    std::uintptr_t BinaryAddress(Op_ op) {
        Admit(op == Op_::POW, "Unsupported JIT binary fallback");
        return reinterpret_cast<std::uintptr_t>(&BinaryPow);
    }

    std::uintptr_t PowDerivAddress(bool right) { return reinterpret_cast<std::uintptr_t>(right ? &PowRightDeriv : &PowLeftDeriv); }

    std::uintptr_t UnaryAddress8(Op_ op) {
        switch (op) {
        case Op_::EXP:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel8<Op_::EXP>);
        case Op_::LOG:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel8<Op_::LOG>);
        case Op_::NCDF:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel8<Op_::NCDF>);
        case Op_::NPDF:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel8<Op_::NPDF>);
        case Op_::ERFC:
            return reinterpret_cast<std::uintptr_t>(&UnaryKernel8<Op_::ERFC>);
        default:
            throw Unsupported_{"Unsupported JIT unary fallback"};
        }
    }

    std::uintptr_t BinaryAddress8(Op_ op) {
        Admit(op == Op_::POW, "Unsupported JIT binary fallback");
        return reinterpret_cast<std::uintptr_t>(&BinaryPow8);
    }

    std::uintptr_t PowDerivAddress8(bool right) { return reinterpret_cast<std::uintptr_t>(right ? &PowRightDeriv8 : &PowLeftDeriv8); }
} // namespace Dal::AAD::Jit
#endif
