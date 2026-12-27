#include <dal/platform/platform.hpp>

#include <algorithm>
#include <utility>

#include <dal/math/pde/sampledthetastepinternal.hpp>

namespace Dal::PDE::SampledThetaDetail {
    namespace {
        constexpr const char* FACTOR_RANGE = "Sampled theta-step tridiagonal factorization loses numerical range";
        constexpr const char* SOLVE_RANGE = "Sampled theta-step tridiagonal substitution loses numerical range";

        double MatrixScale(const Vector_<>& lower, const Vector_<>& diagonal, const Vector_<>& upper) {
            double scale = 0.0;
            for (const auto* values : {&lower, &diagonal, &upper})
                for (double value : *values) {
                    REQUIRE(std::isfinite(value), "Sampled theta-step tridiagonal entries must be finite");
                    scale = std::max(scale, std::abs(value));
                }
            REQUIRE(scale > 0.0, "Sampled theta-step tridiagonal matrix is singular");
            return scale;
        }

        bool SafeNormal(double value) noexcept {
            const double mag = std::abs(value);
            return mag == 0.0 || (mag >= 0x1p-450 && mag <= 0x1p450);
        }

        bool SafeQuad(double a, double b, double c, double d) noexcept { return SafeNormal(a) && SafeNormal(b) && SafeNormal(c) && SafeNormal(d); }

        template <class Values_> bool AllSafeNormal(const Values_& values) noexcept {
            for (double value : values)
                if (!SafeNormal(value))
                    return false;
            return true;
        }

        void ScaleAllRowsFast(int n, int cols, double invScale, Matrix_<>* result) noexcept {
            for (int row = 0; row < n; ++row) {
                double* r = &(*result)(row, 0);
                for (int c = 0; c < cols; ++c)
                    r[c] *= invScale;
            }
        }

        void ForwardBackSubNoSwap(int n, int cols, const double* diag, const double* upper, Matrix_<>* result) noexcept {
            double* last = &(*result)(n - 1, 0);
            const double invLast = 1.0 / diag[n - 1];
            for (int c = 0; c < cols; ++c)
                last[c] *= invLast;
            for (int row = n - 2; row >= 0; --row) {
                double* r0 = &(*result)(row, 0);
                const double* r1 = &(*result)(row + 1, 0);
                const double u1 = upper[row], invD = 1.0 / diag[row];
                for (int c = 0; c < cols; ++c)
                    r0[c] = (r0[c] - u1 * r1[c]) * invD;
            }
        }

        void ForwardEliminateNoSwap(int n, int cols, const double* lower, double invScale, Matrix_<>* result) noexcept {
            double* first = &(*result)(0, 0);
            for (int c = 0; c < cols; ++c)
                first[c] *= invScale;
            for (int row = 0; row < n - 1; ++row) {
                const double* r0 = &(*result)(row, 0);
                double* r1 = &(*result)(row + 1, 0);
                const double l = lower[row];
                for (int c = 0; c < cols; ++c)
                    r1[c] = r1[c] * invScale - l * r0[c];
            }
        }

        void TransposeNoSwap(
            int n, int cols, const double* lower, const double* diag, const double* upper, double invScale, Matrix_<>* result) noexcept {
            double* first = &(*result)(0, 0);
            const double inv0 = invScale / diag[0];
            for (int c = 0; c < cols; ++c)
                first[c] *= inv0;
            for (int row = 1; row < n; ++row) {
                double* r0 = &(*result)(row, 0);
                const double* r1 = &(*result)(row - 1, 0);
                const double u1 = upper[row - 1], invD = 1.0 / diag[row];
                for (int c = 0; c < cols; ++c)
                    r0[c] = (r0[c] * invScale - u1 * r1[c]) * invD;
            }
            for (int row = n - 2; row >= 0; --row) {
                double* r0 = &(*result)(row, 0);
                const double* r1 = &(*result)(row + 1, 0);
                const double l = lower[row];
                for (int c = 0; c < cols; ++c)
                    r0[c] -= l * r1[c];
            }
        }

        void SolveSingleColNoSwap(int n,
                                  int cols,
                                  int col,
                                  bool transpose,
                                  const double* lower,
                                  const double* diag,
                                  const double* upper,
                                  double invScale,
                                  Matrix_<>* result) noexcept {
            double* base = result->Data() + col;
            if (transpose) {
                base[0] *= invScale / diag[0];
                for (int row = 1; row < n; ++row)
                    base[row * cols] = (base[row * cols] * invScale - upper[row - 1] * base[(row - 1) * cols]) / diag[row];
                for (int row = n - 2; row >= 0; --row)
                    base[row * cols] -= lower[row] * base[(row + 1) * cols];
                return;
            }
            base[0] *= invScale;
            for (int row = 0; row < n - 1; ++row)
                base[(row + 1) * cols] = base[(row + 1) * cols] * invScale - lower[row] * base[row * cols];
            base[(n - 1) * cols] /= diag[n - 1];
            for (int row = n - 2; row >= 0; --row)
                base[row * cols] = (base[row * cols] - upper[row] * base[(row + 1) * cols]) / diag[row];
        }

        int SingleActiveColumn(int n, int cols, const Matrix_<>& rhs) noexcept {
            int active = -1;
            for (int c = 0; c < cols; ++c) {
                bool nonzero = false;
                for (int row = 0; row < n; ++row)
                    if (rhs(row, c) != 0.0) {
                        nonzero = true;
                        break;
                    }
                if (!nonzero)
                    continue;
                if (active >= 0)
                    return -2;
                active = c;
            }
            return active;
        }

        void ForwardEliminateFast(int n, int cols, const double* lower, const int* swaps, Matrix_<>* result) noexcept {
            for (int row = 0; row < n - 1; ++row) {
                double* r0 = &(*result)(row, 0);
                double* r1 = &(*result)(row + 1, 0);
                const double l = lower[row];
                if (swaps[row] != 0) {
                    for (int c = 0; c < cols; ++c) {
                        const double old = r0[c];
                        r0[c] = r1[c];
                        r1[c] = old - l * r0[c];
                    }
                } else {
                    for (int c = 0; c < cols; ++c)
                        r1[c] -= l * r0[c];
                }
            }
        }

        void ForwardBackSubFast(int n, int cols, const double* diag, const double* upper, const double* secUpper, Matrix_<>* result) noexcept {
            for (int row = n - 1; row >= 0; --row) {
                double* r0 = &(*result)(row, 0);
                const double d = diag[row];
                if (row + 2 < n) {
                    const double* r1 = &(*result)(row + 1, 0);
                    const double* r2 = &(*result)(row + 2, 0);
                    const double u1 = upper[row], u2 = secUpper[row];
                    for (int c = 0; c < cols; ++c)
                        r0[c] = (r0[c] - u1 * r1[c] - u2 * r2[c]) / d;
                } else if (row + 1 < n) {
                    const double* r1 = &(*result)(row + 1, 0);
                    const double u1 = upper[row];
                    for (int c = 0; c < cols; ++c)
                        r0[c] = (r0[c] - u1 * r1[c]) / d;
                } else {
                    for (int c = 0; c < cols; ++c)
                        r0[c] /= d;
                }
            }
        }

        void TransposeForwardFast(
            int n, int cols, const double* diag, const double* upper, const double* secUpper, double invScale, Matrix_<>* result) noexcept {
            for (int row = 0; row < n; ++row) {
                double* r0 = &(*result)(row, 0);
                const double d = diag[row];
                if (row > 1) {
                    const double* r1 = &(*result)(row - 1, 0);
                    const double* r2 = &(*result)(row - 2, 0);
                    const double u1 = upper[row - 1], u2 = secUpper[row - 2];
                    for (int c = 0; c < cols; ++c)
                        r0[c] = (r0[c] * invScale - u1 * r1[c] - u2 * r2[c]) / d;
                } else if (row > 0) {
                    const double* r1 = &(*result)(row - 1, 0);
                    const double u1 = upper[row - 1];
                    for (int c = 0; c < cols; ++c)
                        r0[c] = (r0[c] * invScale - u1 * r1[c]) / d;
                } else {
                    for (int c = 0; c < cols; ++c)
                        r0[c] = (r0[c] * invScale) / d;
                }
            }
        }

        void TransposeBackFast(int n, int cols, const double* lower, const int* swaps, Matrix_<>* result) noexcept {
            for (int row = n - 2; row >= 0; --row) {
                double* r0 = &(*result)(row, 0);
                double* r1 = &(*result)(row + 1, 0);
                const double l = lower[row];
                if (swaps[row] != 0) {
                    for (int c = 0; c < cols; ++c) {
                        const double lv = r1[c];
                        const double v = r0[c] - l * lv;
                        r0[c] = lv;
                        r1[c] = v;
                    }
                } else {
                    for (int c = 0; c < cols; ++c)
                        r0[c] -= l * r1[c];
                }
            }
        }

        bool CanSolveFast(double scale,
                          const Matrix_<>& rhs,
                          const Vector_<>& lower,
                          const Vector_<>& diag,
                          const Vector_<>& upper,
                          const Vector_<>& secUpper) noexcept {
            return SafeNormal(scale) && AllSafeNormal(rhs) && AllSafeNormal(lower) && AllSafeNormal(diag) && AllSafeNormal(upper) &&
                   AllSafeNormal(secUpper);
        }
        void ScaleBandFast(Vector_<>* band, double invScale) noexcept {
            for (double& value : *band)
                value *= invScale;
        }

        void ScaleBandChecked(Vector_<>* band, double scale) {
            for (double& value : *band)
                value = Quotient(value, scale, FACTOR_RANGE);
        }

        void NormalizeBands(double scale, Vector_<>* lower, Vector_<>* diagonal, Vector_<>* upper) {
            if (SafeNormal(scale) && AllSafeNormal(*lower) && AllSafeNormal(*diagonal) && AllSafeNormal(*upper)) {
                const double invScale = 1.0 / scale;
                ScaleBandFast(lower, invScale);
                ScaleBandFast(diagonal, invScale);
                ScaleBandFast(upper, invScale);
                return;
            }
            ScaleBandChecked(lower, scale);
            ScaleBandChecked(diagonal, scale);
            ScaleBandChecked(upper, scale);
        }
    } // namespace

    TridiagonalFactors_::TridiagonalFactors_(Vector_<> lower, Vector_<> diagonal, Vector_<> upper, double tolerance)
        : lower_(std::move(lower)), diagonal_(std::move(diagonal)), upper_(std::move(upper)) {
        REQUIRE(!diagonal_.empty() && diagonal_.size() <= static_cast<size_t>(std::numeric_limits<int>::max()),
                "Sampled theta-step tridiagonal size exceeds supported matrix dimensions");
        const int n = static_cast<int>(diagonal_.size());
        REQUIRE(lower_.size() == static_cast<size_t>(n - 1) && upper_.size() == static_cast<size_t>(n - 1),
                "Sampled theta-step tridiagonal shapes are inconsistent");
        REQUIRE(std::isfinite(tolerance) && tolerance > 0.0 && tolerance < 1.0,
                "Sampled theta-step relative pivot tolerance must be finite and strictly between zero and one");
        scale_ = MatrixScale(lower_, diagonal_, upper_);
        secondUpper_ = Vector_<>(std::max(0, n - 2), 0.0);
        swaps_ = Vector_<int>(n - 1, 0);
        NormalizeBands(scale_, &lower_, &diagonal_, &upper_);
        for (int row = 0; row < n - 1; ++row)
            if (!TryFactorNoSwapRow(row, tolerance))
                FactorColumn(row, tolerance);
        REQUIRE(std::abs(diagonal_.back()) > tolerance, "Sampled theta-step normalized final pivot is at or below tolerance");
    }

    bool TridiagonalFactors_::TryFactorNoSwapRow(int row, double tolerance) noexcept {
        const double d = diagonal_[row], l = lower_[row], u = upper_[row], dNext = diagonal_[row + 1];
        if (std::abs(d) < std::abs(l) || std::abs(d) <= tolerance || !SafeQuad(d, l, u, dNext))
            return false;
        const double mult = l / d;
        const double nextD = dNext - mult * u;
        if (!SafeNormal(mult) || (mult == 0.0 && l != 0.0) || !SafeNormal(nextD))
            return false;
        lower_[row] = mult;
        diagonal_[row + 1] = nextD;
        return true;
    }

    void TridiagonalFactors_::FactorColumn(int row, double tolerance) {
        REQUIRE(std::max(std::abs(diagonal_[row]), std::abs(lower_[row])) > tolerance,
                "Sampled theta-step normalized pivot is at or below tolerance");
        if (std::abs(diagonal_[row]) >= std::abs(lower_[row])) {
            lower_[row] = Quotient(lower_[row], diagonal_[row], FACTOR_RANGE);
            diagonal_[row + 1] = Sum(diagonal_[row + 1], -Product(lower_[row], upper_[row], FACTOR_RANGE), FACTOR_RANGE);
            return;
        }
        hasSwaps_ = true;
        const double multiplier = Quotient(diagonal_[row], lower_[row], FACTOR_RANGE);
        diagonal_[row] = lower_[row];
        lower_[row] = multiplier;
        const double oldUpper = upper_[row];
        upper_[row] = diagonal_[row + 1];
        diagonal_[row + 1] = Sum(oldUpper, -Product(multiplier, diagonal_[row + 1], FACTOR_RANGE), FACTOR_RANGE);
        swaps_[row] = 1;
        if (static_cast<size_t>(row) < secondUpper_.size()) {
            secondUpper_[row] = upper_[row + 1];
            upper_[row + 1] = -Product(multiplier, upper_[row + 1], FACTOR_RANGE);
        }
    }

    void TridiagonalFactors_::ForwardColumn(int column, Matrix_<>* result) const {
        const int n = diagonal_.size();
        for (int row = 0; row < n - 1; ++row) {
            if (swaps_[row] != 0) {
                const double old = (*result)(row, column);
                (*result)(row, column) = (*result)(row + 1, column);
                (*result)(row + 1, column) = Sum(old, -Product(lower_[row], (*result)(row, column), SOLVE_RANGE), SOLVE_RANGE);
            } else {
                (*result)(row + 1, column) = Sum((*result)(row + 1, column), -Product(lower_[row], (*result)(row, column), SOLVE_RANGE), SOLVE_RANGE);
            }
        }
        for (int row = n - 1; row >= 0; --row) {
            double value = (*result)(row, column);
            if (row + 1 < n)
                value = Sum(value, -Product(upper_[row], (*result)(row + 1, column), SOLVE_RANGE), SOLVE_RANGE);
            if (row + 2 < n)
                value = Sum(value, -Product(secondUpper_[row], (*result)(row + 2, column), SOLVE_RANGE), SOLVE_RANGE);
            (*result)(row, column) = Quotient(value, diagonal_[row], SOLVE_RANGE);
        }
    }

    void TridiagonalFactors_::TransposeColumn(int column, Matrix_<>* result) const {
        const int n = diagonal_.size();
        for (int row = 0; row < n; ++row) {
            double value = (*result)(row, column);
            if (row > 0)
                value = Sum(value, -Product(upper_[row - 1], (*result)(row - 1, column), SOLVE_RANGE), SOLVE_RANGE);
            if (row > 1)
                value = Sum(value, -Product(secondUpper_[row - 2], (*result)(row - 2, column), SOLVE_RANGE), SOLVE_RANGE);
            (*result)(row, column) = Quotient(value, diagonal_[row], SOLVE_RANGE);
        }
        for (int row = n - 2; row >= 0; --row) {
            const double lowerValue = (*result)(row + 1, column);
            const double value = Sum((*result)(row, column), -Product(lower_[row], lowerValue, SOLVE_RANGE), SOLVE_RANGE);
            if (swaps_[row] != 0) {
                (*result)(row, column) = lowerValue;
                (*result)(row + 1, column) = value;
            } else {
                (*result)(row, column) = value;
            }
        }
    }

    void TridiagonalFactors_::ScaleColumn(int column, Matrix_<>* result) const {
        for (int row = 0; row < result->Rows(); ++row)
            (*result)(row, column) = Quotient((*result)(row, column), scale_, "Sampled theta-step tridiagonal scaling loses numerical range");
    }

    bool TridiagonalFactors_::NeedsLateScaling(int column, const Matrix_<>& rhs) const {
        const double threshold = scale_ * std::numeric_limits<double>::min();
        return std::any_of(rhs.Col(column).begin(), rhs.Col(column).end(),
                           [threshold](double value) { return value != 0.0 && std::abs(value) < threshold; });
    }

    namespace {
        bool TrySolveNoSwapFast(int n,
                                int cols,
                                bool transpose,
                                double invScale,
                                const Vector_<>& lower,
                                const Vector_<>& diag,
                                const Vector_<>& upper,
                                const Matrix_<>& rhs,
                                Matrix_<>* result) noexcept {
            const int active = SingleActiveColumn(n, cols, rhs);
            if (active == -1)
                return true;
            if (active >= 0)
                SolveSingleColNoSwap(n, cols, active, transpose, lower.data(), diag.data(), upper.data(), invScale, result);
            else if (transpose)
                TransposeNoSwap(n, cols, lower.data(), diag.data(), upper.data(), invScale, result);
            else {
                ForwardEliminateNoSwap(n, cols, lower.data(), invScale, result);
                ForwardBackSubNoSwap(n, cols, diag.data(), upper.data(), result);
            }
            return AllSafeNormal(*result);
        }

        bool TrySolveFast(double scale,
                          bool transpose,
                          bool hasSwaps,
                          const Vector_<>& lower,
                          const Vector_<>& diag,
                          const Vector_<>& upper,
                          const Vector_<>& secUpper,
                          const Vector_<int>& swaps,
                          const Matrix_<>& rhs,
                          Matrix_<>* result) noexcept {
            if (!CanSolveFast(scale, rhs, lower, diag, upper, secUpper))
                return false;
            const int n = static_cast<int>(diag.size()), cols = rhs.Cols();
            const double invScale = 1.0 / scale;
            if (!hasSwaps)
                return TrySolveNoSwapFast(n, cols, transpose, invScale, lower, diag, upper, rhs, result);
            if (transpose) {
                TransposeForwardFast(n, cols, diag.data(), upper.data(), secUpper.data(), invScale, result);
                TransposeBackFast(n, cols, lower.data(), swaps.data(), result);
            } else {
                ScaleAllRowsFast(n, cols, invScale, result);
                ForwardEliminateFast(n, cols, lower.data(), swaps.data(), result);
                ForwardBackSubFast(n, cols, diag.data(), upper.data(), secUpper.data(), result);
            }
            return AllSafeNormal(*result);
        }
        void ValidateRhsFinite(const Matrix_<>& rhs, size_t expectedRows) {
            REQUIRE(static_cast<size_t>(rhs.Rows()) == expectedRows && rhs.Cols() > 0 && expectedRows > 0,
                    "Sampled theta-step tridiagonal RHS shape is inconsistent");
            for (double value : rhs)
                REQUIRE(std::isfinite(value), "Sampled theta-step tridiagonal RHS entries must be finite");
        }
    } // namespace

    Matrix_<> TridiagonalFactors_::Solve(const Matrix_<>& rhs, bool transpose) const {
        ValidateRhsFinite(rhs, diagonal_.size());
        Matrix_<> result(rhs);
        if (TrySolveFast(scale_, transpose, hasSwaps_, lower_, diagonal_, upper_, secondUpper_, swaps_, rhs, &result))
            return result;
        result = rhs;
        for (int column = 0; column < rhs.Cols(); ++column) {
            const bool lateScaling = NeedsLateScaling(column, rhs);
            if (!lateScaling)
                ScaleColumn(column, &result);
            if (transpose)
                TransposeColumn(column, &result);
            else
                ForwardColumn(column, &result);
            if (lateScaling)
                ScaleColumn(column, &result);
        }
        return result;
    }
} // namespace Dal::PDE::SampledThetaDetail
