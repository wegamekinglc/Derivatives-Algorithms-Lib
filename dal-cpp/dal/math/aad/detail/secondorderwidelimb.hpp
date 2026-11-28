#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace Dal::AAD::SecondOrderDetail {
    // Supply the exponent range needed by the protected two-limb arithmetic
    // when long double has the range of binary64. Each limb has its own
    // exponent so TwoSum can keep a term far below the leading limb.
    struct WideLimb_ {
        double fraction_ = 0.0;
        std::int64_t exponent_ = 0;

        WideLimb_() = default;
        WideLimb_(double value) : WideLimb_(Normalize(value, 0)) {}

        static WideLimb_ Normalize(double fraction, std::int64_t exponent) {
            if (!std::isfinite(fraction) || fraction == 0.0)
                return {fraction, 0};
            int shift = 0;
            const double reduced = std::frexp(fraction, &shift);
            return {reduced, exponent + shift};
        }

        [[nodiscard]] double AtExponent(std::int64_t exponent) const {
            if (!std::isfinite(fraction_) || fraction_ == 0.0)
                return fraction_;
            const auto shift = exponent_ - exponent;
            if (shift < -1074)
                return std::copysign(0.0, fraction_);
            if (shift > 1024)
                return std::copysign(std::numeric_limits<double>::infinity(), fraction_);
            return std::scalbn(fraction_, static_cast<int>(shift));
        }

        friend bool operator==(const WideLimb_& a, const WideLimb_& b) {
            return a.exponent_ == b.exponent_ && a.fraction_ == b.fraction_;
        }

        friend WideLimb_ operator+(const WideLimb_& a, const WideLimb_& b) {
            if (a.fraction_ == 0.0)
                return b.fraction_ == 0.0 ? WideLimb_(a.fraction_ + b.fraction_) : b;
            if (b.fraction_ == 0.0)
                return a;
            const auto exponent = std::max(a.exponent_, b.exponent_);
            return Normalize(a.AtExponent(exponent) + b.AtExponent(exponent), exponent);
        }

        friend WideLimb_ operator-(const WideLimb_& a) { return {-a.fraction_, a.exponent_}; }
        friend WideLimb_ operator-(const WideLimb_& a, const WideLimb_& b) { return a + (-b); }

        friend WideLimb_ operator*(const WideLimb_& a, const WideLimb_& b) {
            return Normalize(a.fraction_ * b.fraction_, a.exponent_ + b.exponent_);
        }

        friend WideLimb_ operator/(const WideLimb_& a, const WideLimb_& b) {
            return Normalize(a.fraction_ / b.fraction_, a.exponent_ - b.exponent_);
        }

        friend WideLimb_ fma(const WideLimb_& a, const WideLimb_& b, const WideLimb_& roundedProduct) {
            // TwoProduct supplies the negated rounded product as the third
            // argument. Scaling by the product exponent keeps its residual
            // representable even when the original product is out of range.
            const auto exponent = a.exponent_ + b.exponent_;
            return Normalize(std::fma(a.fraction_, b.fraction_, roundedProduct.AtExponent(exponent)), exponent);
        }

        static WideLimb_ Exp(double x) {
            const double magnitude = std::abs(x);
            if (magnitude <= 700.0 || !(magnitude < 12000.0))
                return std::exp(x);
            // Reduce before exponentiating, then keep the power of two in the limb.
            constexpr double LOG_TWO_HIGH = 0x1.62e42fee00000p-1, LOG_TWO_LOW = 0x1.a39ef35793c76p-33;
            constexpr double INV_LOG_TWO = 0x1.71547652b82fep+0;
            const auto exponent = static_cast<int>(std::floor(x * INV_LOG_TWO));
            const double remainder = std::fma(-exponent, LOG_TWO_LOW, std::fma(-exponent, LOG_TWO_HIGH, x));
            return Normalize(std::exp(remainder), exponent);
        }

        static WideLimb_ Pow(double x, double exponent) {
            const auto value = std::pow(x, exponent);
            if (std::isnormal(value) || x == 0.0 || std::isnan(value))
                return value;
            const auto magnitude = Exp(exponent * std::log(std::abs(x)));
            return std::signbit(value) ? -magnitude : magnitude;
        }

    private:
        WideLimb_(double fraction, std::int64_t exponent) : fraction_(fraction), exponent_(exponent) {}
    };
} // namespace Dal::AAD::SecondOrderDetail
