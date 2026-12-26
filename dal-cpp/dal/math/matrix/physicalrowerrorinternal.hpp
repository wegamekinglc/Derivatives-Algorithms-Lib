#pragma once

#include <algorithm>
#include <cmath>
#include <dal/math/compensatedsum.hpp>
#include <limits>

namespace Dal::LinearSolveDetail {
    struct ScaledProduct_ {
        double fraction_ = 0.0;
        double roundoff_ = 0.0;
        int exponent_ = std::numeric_limits<int>::lowest();

        ScaledProduct_(double left, double right) {
            if (left != 0.0 && right != 0.0) {
                int leftExponent, rightExponent;
                const double leftFraction = std::frexp(left, &leftExponent);
                const double rightFraction = std::frexp(right, &rightExponent);
                fraction_ = leftFraction * rightFraction;
                roundoff_ = std::fma(leftFraction, rightFraction, -fraction_);
                exponent_ = leftExponent + rightExponent;
            }
        }

        [[nodiscard]] double AtExponent(int exponent) const { return fraction_ == 0.0 ? 0.0 : std::scalbn(fraction_, exponent_ - exponent); }
        [[nodiscard]] double RoundoffAtExponent(int exponent) const { return roundoff_ == 0.0 ? 0.0 : std::scalbn(roundoff_, exponent_ - exponent); }
    };

    template <class ProductAt_> double PhysicalRowBackwardError(double rhs, int entries, const ProductAt_& productAt) {
        const ScaledProduct_ rightHandSide(rhs, 1.0);
        int exponent = rightHandSide.exponent_;
        for (int entry = 0; entry < entries; ++entry)
            exponent = std::max(exponent, productAt(entry).exponent_);
        if (exponent == std::numeric_limits<int>::lowest())
            return 0.0;
        // Headroom retains representable tiny ratios until the final division.
        exponent -= std::numeric_limits<double>::digits;
        const double b = rightHandSide.AtExponent(exponent);
        Dal::Detail::CompensatedSum_ residual;
        residual.Add(-b);
        double denominator = std::abs(b);
        for (int entry = 0; entry < entries; ++entry) {
            const auto product = productAt(entry);
            const double value = product.AtExponent(exponent);
            residual.Add(value);
            residual.Add(product.RoundoffAtExponent(exponent));
            denominator += std::abs(value);
        }
        return std::min(1.0, std::abs(residual.Value()) / denominator);
    }
    inline bool IsSafeNormal(double value) noexcept {
        const double mag = std::abs(value);
        return mag == 0.0 || (mag >= 0x1p-450 && mag <= 0x1p450);
    }

    inline bool RowInSafeNormalRange(double rhs, int entries, const double* coeffs, const double* values) noexcept {
        if (!IsSafeNormal(rhs))
            return false;
        for (int i = 0; i < entries; ++i)
            if (!IsSafeNormal(coeffs[i]) || !IsSafeNormal(values[i]))
                return false;
        return true;
    }

    inline double PhysicalRowBackwardErrorFast(double rhs, int entries, const double* coeffs, const double* values) {
        if (RowInSafeNormalRange(rhs, entries, coeffs, values)) {
            Dal::Detail::CompensatedSum_ residual;
            residual.Add(-rhs);
            double denominator = std::abs(rhs);
            for (int i = 0; i < entries; ++i) {
                const double product = coeffs[i] * values[i];
                const double roundoff = std::fma(coeffs[i], values[i], -product);
                residual.Add(product);
                residual.Add(roundoff);
                denominator += std::abs(product);
            }
            if (denominator == 0.0)
                return 0.0;
            if (denominator >= 0x1p-400 && denominator <= 0x1p400)
                return std::min(1.0, std::abs(residual.Value()) / denominator);
        }
        return PhysicalRowBackwardError(rhs, entries, [&](int i) { return ScaledProduct_(coeffs[i], values[i]); });
    }
} // namespace Dal::LinearSolveDetail
