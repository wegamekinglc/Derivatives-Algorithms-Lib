#pragma once

#include <type_traits>

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/jitrecord.hpp>

namespace Dal::CompoundedOisInternal {
    struct LogOnePlus_ {
        static double Eval(double value, double) { return std::log1p(value); }
        static double Derivative(double value, double, double) { return 1. / (1. + value); }
    };
    struct ExpMinusOne_ {
        static double Eval(double value, double) { return std::expm1(value); }
        static double Derivative(double value, double, double) { return std::exp(value); }
    };
    template <class T_> T_ LogOnePlus(const T_& value) {
        if constexpr (std::is_same_v<T_, double>)
            return std::log1p(value);
        else if constexpr (std::is_same_v<T_, AAD::Jit::RecordNumber_>) {
            const T_ poly = value * (1. + value * (-.5 + value * ((1. / 3.) - .25 * value)));
            return AAD::Jit::Select(Dal::abs(value) < 1e-4, poly, Dal::log(1. + value));
        } else
            return AAD::UnaryExpression_<T_, LogOnePlus_>(value);
    }
    template <class T_> T_ ExpMinusOne(const T_& value) {
        if constexpr (std::is_same_v<T_, double>)
            return std::expm1(value);
        else if constexpr (std::is_same_v<T_, AAD::Jit::RecordNumber_>) {
            const T_ poly = value * (1. + value * (.5 + value * ((1. / 6.) + (1. / 24.) * value)));
            return AAD::Jit::Select(Dal::abs(value) < 1e-4, poly, Dal::exp(value) - 1.);
        } else
            return AAD::UnaryExpression_<T_, ExpMinusOne_>(value);
    }
} // namespace Dal::CompoundedOisInternal
