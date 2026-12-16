#pragma once

#include <dal/curve/overnightfuture.hpp>
#include <dal/math/operators.hpp>

namespace Dal::OvernightFutureDetail {
    struct Row_ {
        Date_ start_, end_;
        double weight_, accrual_;
        std::optional<double> historical_;
    };

    template <class T_> T_ ExpRatioSeries(const T_& x) { return 1. + x * (.5 + x * (1. / 6. + x * (1. / 24. + x / 120.))); }

    template <class T_> T_ Loading(const T_& a, double t) {
        const T_ x = -t * a;
        // The constant term alone would lose the mean-reversion derivative at zero.
        if (std::abs(AAD::Value(x)) < .001)
            return t * ExpRatioSeries(x);
        return (1. - Dal::exp(x)) / a;
    }

    inline double GrowthExcess(double x) { return std::expm1(x); }

    inline AAD::Number_ GrowthExcess(const AAD::Number_& x) {
        if (std::abs(AAD::Value(x)) < .001)
            return x * ExpRatioSeries(x);
        return Dal::exp(x) - 1.;
    }

    template <class T_> T_ Kernel(const T_& a, const Date_& previous, const Date_& start, const Date_& end) {
        const double dt = (start - previous) / 365.;
        const T_ elapsed = Loading(a, dt);
        const T_ remaining = Loading(a, (end - start) / 365.);
        const T_ twice = Loading<T_>(2. * a, dt);
        return remaining * (.5 * elapsed * elapsed + remaining * twice);
    }

    template <class T_> struct Convexity_ {
        const Vector_<Row_>& rows_;
        const Vector_<T_>& rates_;
        const Date_& today_;
        const T_& a_;
        T_ variance_;

        [[nodiscard]] T_ Arithmetic(size_t first) const {
            T_ excess(0.);
            for (size_t i = first; i < rows_.size(); ++i) {
                const auto& row = rows_[i];
                const T_ k = Kernel(a_, today_, row.start_, row.end_);
                excess += (row.weight_ / row.accrual_) * (1. + row.accrual_ * rates_[i]) * GrowthExcess(T_(variance_ * k));
            }
            return excess;
        }

        [[nodiscard]] T_ Block(size_t first, size_t end) const {
            if (first == end)
                return T_(0.);
            T_ total(0.), growth(1.);
            auto previous = today_;
            const auto maturity = rows_[end - 1].end_;
            for (size_t i = first; i < end; ++i) {
                total += Kernel(a_, previous, rows_[i].start_, maturity);
                previous = rows_[i].start_;
                growth *= 1. + rows_[i].accrual_ * rates_[i];
            }
            return growth * GrowthExcess(T_(variance_ * total));
        }

        [[nodiscard]] T_ Compound(size_t first) const {
            T_ prefix(1.);
            for (size_t i = 0; i < first; ++i)
                prefix *= 1. + rows_[i].weight_ * rates_[i];
            // A clipped factor is (1 - p) + p * Z. Only the two boundary factors can be clipped.
            const size_t end = rows_.size();
            const double p = rows_[first].weight_ / rows_[first].accrual_;
            const double q = first + 1 == end ? 1. : rows_.back().weight_ / rows_.back().accrual_;
            T_ excess = (p * q) * Block(first, end);
            if (p < 1.)
                excess += ((1. - p) * q) * Block(first + 1, end);
            if (q < 1.)
                excess += (p * (1. - q)) * Block(first, end - 1);
            if (p < 1. && q < 1.)
                excess += ((1. - p) * (1. - q)) * Block(first + 1, end - 1);
            return prefix * excess;
        }
    };

    template <class T_>
    T_ Adjustment(const Vector_<Row_>& rows,
                  const Vector_<T_>& rates,
                  const Date_& today,
                  double delta,
                  bool compound,
                  const OvernightFutureHullWhite_<T_>& model) {
        const double a = AAD::Value(model.meanReversion_), sigma = AAD::Value(model.volatility_);
        REQUIRE(std::isfinite(a) && a >= 0., "Expected finite nonnegative Hull-White mean reversion");
        REQUIRE(std::isfinite(sigma) && sigma >= 0., "Expected finite nonnegative Hull-White volatility");
        size_t first = 0;
        while (first < rows.size() && rows[first].start_ <= today)
            ++first;
        if (first == rows.size() || sigma == 0.)
            return T_(0.);
        const Convexity_<T_> calc{rows, rates, today, model.meanReversion_, model.volatility_ * model.volatility_};
        const T_ excess = compound ? calc.Compound(first) : calc.Arithmetic(first);
        return -excess / delta;
    }
} // namespace Dal::OvernightFutureDetail
