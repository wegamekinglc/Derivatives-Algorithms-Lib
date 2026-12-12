//
// Created by wegam on 2022/4/3.
//

#include <algorithm>
#include <cmath>

#include <dal/platform/strict.hpp>
#include <dal/math/smooth.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        void ValidateFit(const Vector_<>& x, const Vector_<>& y, const Vector_<>& weight, double lambda) {
            const size_t n = x.size();
            REQUIRE(n >= 2 && y.size() == n, "Smoothing requires at least two paired x and y values");
            REQUIRE(std::isfinite(lambda) && lambda >= 0.0, "smoothing must be finite and non-negative");
            REQUIRE(weight.empty() || weight.size() == n, "fitWeights must be empty or have one weight per x value");

            for (size_t i = 0; i < n; ++i)
                REQUIRE(std::isfinite(x[i]) && std::isfinite(y[i]), "Smoothing requires finite x and y values");
            for (double w : weight)
                REQUIRE(std::isfinite(w) && w >= 0.0, "fitWeights must be finite and non-negative");
        }

        template <bool Adjacent_> Vector_<> Couplings(const Vector_<>& x, double lambda) {
            const size_t n = x.size();
            Vector_<> coupling(n, 0.0);
            for (size_t i = 1; i < n; ++i) {
                const double width = x[i] - x[i - 1];
                REQUIRE(std::isfinite(width) && width >= 0.0, "Smoothing requires non-decreasing x with finite spacings");
                if constexpr (Adjacent_) {
                    REQUIRE(width > 0.0, "Adjacent smoothing requires strictly increasing x");
                    coupling[i - 1] = lambda / width;
                } else if (i + 1 < n) {
                    // Legacy fits isolate the first point and use the preceding interval's width.
                    coupling[i] = lambda / std::max(width, 1.e-9);
                }
            }
            return coupling;
        }

        Vector_<> SolveFit(const Vector_<>& y, const Vector_<>& weight, Vector_<> coupling) {
            // Eliminate each point as an extra observation on its successor. This avoids subtracting nearly equal pivots.
            const size_t n = y.size();
            Vector_<> fit(n);
            double carriedWeight = 0.0;
            double mean = 0.0;
            for (size_t i = 0; i < n; ++i) {
                const double w = weight.empty() ? 1.0 : weight[i];
                const double total = w + carriedWeight;
                const double edge = coupling[i];
                const double pivot = total + edge;
                REQUIRE(std::isfinite(pivot) && pivot > 0.0, "Smoothing needs a finite pivot and a positive fit weight in every connected group");
                if (total > 0.0)
                    mean = (w / total) * y[i] + (carriedWeight / total) * mean;
                fit[i] = (total / pivot) * mean;
                coupling[i] = edge / pivot;
                carriedWeight = std::min(edge, total) * (std::max(edge, total) / pivot);
            }
            for (size_t i = n - 1; i > 0; --i)
                fit[i - 1] += coupling[i - 1] * fit[i];
            for (double value : fit)
                REQUIRE(std::isfinite(value), "Smoothing produced a non-finite fitted value");
            return fit;
        }
    } // namespace

    Vector_<> SmoothedVals(const Vector_<>& x, const Vector_<>& y, const Vector_<>& weight, double lambda) {
        ValidateFit(x, y, weight, lambda);
        return SolveFit(y, weight, Couplings<false>(x, lambda));
    }

    Vector_<> SmoothedAdjacentVals(const Vector_<>& x, const Vector_<>& y, const Vector_<>& weight, double lambda) {
        ValidateFit(x, y, weight, lambda);
        return SolveFit(y, weight, Couplings<true>(x, lambda));
    }
} // namespace Dal
