#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

#include <dal/curve/survivaljacobian.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/operators.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        double SafeDiscount(const DiscountCurve_& curve, const Date_& from, const Date_& to) {
            const double df = curve(from, to);
            REQUIRE(std::isfinite(df) && df > 0.0, "Expected a finite positive discount factor");
            return df;
        }

        void ValidateCreditInputs(const CdsSchedule_& schedule, const Vector_<HazardPillar_>& hazards, double notional, double spread) {
            REQUIRE(std::isfinite(notional) && notional > 0. && std::isfinite(spread) && spread >= 0., "Invalid CDS notional or spread");
            ValidateHazardPillars(schedule.valuationDate_, hazards);
            REQUIRE(!schedule.premiumDates_.empty() && hazards.back().through_ >= schedule.premiumDates_.back(), "Missing hazard coverage");
        }

        struct Day_ {
            double defaultDf_;
            double accrual_;
            double scheduled_;
        };

        Vector_<Day_> Days(const CdsSchedule_& schedule, const DiscountCurve_& curve) {
            const auto today = schedule.valuationDate_;
            REQUIRE(today.IsValid() && !schedule.premiumDates_.empty(), "Expected valuation and premium dates");
            REQUIRE(schedule.recovery_ >= 0. && schedule.recovery_ < 1., "Recovery must be in [0, 1)");
            REQUIRE(schedule.settlementDays_ >= 0, "Negative settlement delay");
            Vector_<Day_> days;
            if (schedule.premiumDates_.back() > today)
                days.reserve(schedule.premiumDates_.back() - today);
            auto start = today;
            for (const auto& end : schedule.premiumDates_) {
                REQUIRE(end > start, "Premium dates must increase from valuation");
                const double couponDf = SafeDiscount(curve, today, end);
                for (int day = 1; day <= end - start; ++day) {
                    const auto settlement = start.AddDays(day).AddDays(schedule.settlementDays_);
                    const double df = SafeDiscount(curve, today, settlement);
                    const double fraction = day / 360.;
                    days.push_back({df, schedule.accrueOnDefault_ ? fraction : 0., day == end - start ? fraction * couponDf : 0.});
                }
                start = end;
            }
            return days;
        }

        template <class T_> struct Legs_ {
            T_ survival_ = T_(1.);
            T_ defaults_ = T_(0.);
            T_ scheduled_ = T_(0.);
            T_ accrued_ = T_(0.);
            T_ protection_ = T_(0.);

            [[nodiscard]] T_ Annuity() const { return scheduled_ + accrued_; }
        };

        template <class T_> T_ OneMinusExpNeg(const T_& x) {
            if constexpr (std::is_same_v<T_, double>)
                return -std::expm1(-x);
            else
                return T_(1.0) - Dal::exp(-x);
        }

        template <class T_> T_ ExpNeg(const T_& x) {
            if constexpr (std::is_same_v<T_, double>)
                return std::exp(-x);
            else
                return Dal::exp(-x);
        }

        template <class T_> Legs_<T_> Advance(Legs_<T_> legs, const Vector_<Day_>& days, int first, int last, const T_& hazard, double loss) {
            const T_ prob = OneMinusExpNeg(T_(hazard / 365.));
            const T_ survival = legs.survival_;
            for (int i = first; i < last; ++i) {
                const auto& day = days[i];
                const T_ mass = legs.survival_ * prob;
                const T_ discounted = mass * day.defaultDf_;
                legs.defaults_ += mass;
                legs.protection_ += discounted * loss;
                legs.accrued_ += discounted * day.accrual_;
                legs.survival_ -= mass;
                legs.scheduled_ += legs.survival_ * day.scheduled_;
            }
            legs.survival_ = survival * ExpNeg(T_(hazard * ((last - first) / 365.)));
            return legs;
        }

        template <class F_> double FitHazard(const F_& price, double spread) {
            const auto residual = [&](double hazard) {
                const auto legs = price(hazard);
                const double value = legs.protection_ - spread * legs.Annuity();
                REQUIRE(std::isfinite(value), "Non-finite CDS calibration residual");
                return value;
            };
            const auto floor = price(0.);
            const double scale = std::max(floor.protection_, spread * floor.Annuity());
            const double tolerance = 64. * std::numeric_limits<double>::epsilon() * scale;
            const double minimum = floor.protection_ - spread * floor.Annuity();
            REQUIRE(std::isfinite(minimum), "Non-finite CDS calibration residual");
            REQUIRE(minimum <= tolerance, "CDS quote requires negative hazard");
            if (minimum >= -tolerance)
                return 0.;

            double low = 0., high = 1.;
            // Stop when even the first day's conditional default probability rounds to one.
            while (residual(high) < 0.) {
                REQUIRE(-std::expm1(-high / 365.) < 1., "CDS quote exceeds attainable protection");
                high *= 2.;
            }
            for (int i = 0; i < 64; ++i) {
                const double mid = (low + high) * 0.5;
                if (mid == low || mid == high)
                    break;
                if (residual(mid) < 0.)
                    low = mid;
                else
                    high = mid;
            }
            return (low + high) * 0.5;
        }
    } // namespace

    CdsValue_ PriceCreditDefaultSwap(const CdsSchedule_& schedule,
                                     double notional,
                                     double spread,
                                     const Vector_<HazardPillar_>& hazards,
                                     const DiscountCurve_& discount) {
        ValidateCreditInputs(schedule, hazards, notional, spread);
        const auto days = Days(schedule, discount);
        CdsValue_ value{};
        value.periods_.reserve(schedule.premiumDates_.size());
        const auto today = schedule.valuationDate_;
        auto start = today;
        auto pillar = hazards.begin();
        double survival = 1.;
        for (const auto& end : schedule.premiumDates_) {
            Legs_<double> legs;
            legs.survival_ = survival;
            while (start < end) {
                const auto stop = std::min(end, pillar->through_);
                legs = Advance(legs, days, start - today, stop - today, pillar->hazard_, 1. - schedule.recovery_);
                start = stop;
                if (stop == pillar->through_)
                    ++pillar;
            }
            survival = legs.survival_;
            value.periods_.push_back(
                {end, survival, legs.defaults_, notional * legs.scheduled_, notional * legs.accrued_, notional * legs.protection_});
            value.premiumAnnuity_ += notional * legs.Annuity();
            value.protectionPv_ += notional * legs.protection_;
        }
        REQUIRE(value.premiumAnnuity_ > 0. && std::isfinite(value.premiumAnnuity_), "Invalid CDS premium annuity");
        value.fairSpread_ = value.protectionPv_ / value.premiumAnnuity_;
        value.spreadPv01_ = -value.premiumAnnuity_ * 1e-4;
        value.pv_ = value.protectionPv_ - spread * value.premiumAnnuity_;
        REQUIRE(std::isfinite(value.pv_) && std::isfinite(value.fairSpread_), "Non-finite CDS value");
        return value;
    }

    Vector_<HazardPillar_> BootstrapCdsHazards(const CdsSchedule_& schedule, const Vector_<CdsQuote_>& quotes, const DiscountCurve_& discount) {
        const auto days = Days(schedule, discount);
        const auto& dates = schedule.premiumDates_;
        REQUIRE(!quotes.empty() && quotes.back().maturity_ == dates.back(), "Last quote must cover the final premium");
        Vector_<HazardPillar_> curve;
        Legs_<double> fitted;
        int start = 0;
        for (const auto& quote : quotes) {
            const int end = quote.maturity_ - schedule.valuationDate_;
            REQUIRE(end > start && std::binary_search(dates.begin(), dates.end(), quote.maturity_), "Expected increasing quoted premium dates");
            REQUIRE(std::isfinite(quote.spread_) && quote.spread_ >= 0., "Invalid CDS par spread");
            const auto price = [&](double hazard) { return Advance(fitted, days, start, end, hazard, 1. - schedule.recovery_); };
            const double hazard = FitHazard(price, quote.spread_);
            fitted = price(hazard);
            REQUIRE(fitted.Annuity() > 0. && std::abs(fitted.protection_ / fitted.Annuity() - quote.spread_) <= 1e-12 * (1. + quote.spread_),
                    "Unable to reprice CDS quote");
            curve.push_back({quote.maturity_, hazard});
            start = end;
        }
        return curve;
    }

    CdsHazardJacobian_ BootstrapCdsHazardJacobian(const CdsSchedule_& schedule, const Vector_<CdsQuote_>& quotes, const DiscountCurve_& discount) {
        const auto hazards = BootstrapCdsHazards(schedule, quotes, discount);
        const auto days = Days(schedule, discount);
        const size_t m = quotes.size();
        const double loss = 1.0 - schedule.recovery_;

        // Compute lower-triangular J_lambda(i, j) = dF_i / d(hazard_j) via exact AAD, where
        // F_i(lambda) = Protection_i(lambda) - spread_i * Annuity_i(lambda) = 0,
        // and dF_i / d(spread_k) = -Annuity_i * delta_{ik}.
        Matrix_<> jLambda(static_cast<int>(m), static_cast<int>(m), 0.0);
        Vector_<> annuities(m, 0.0);

        for (size_t i = 0; i < m; ++i) {
            AAD::Clear(*AAD::Tape());
            Vector_<AAD::Number_> activeHazards;
            activeHazards.reserve(i + 1);
            for (size_t j = 0; j <= i; ++j)
                activeHazards.emplace_back(hazards[j].hazard_);
            AAD::PutOnTape(activeHazards.begin(), activeHazards.end());
            AAD::NewRecording(*AAD::Tape());

            Legs_<AAD::Number_> legs;
            int segStart = 0;
            for (size_t j = 0; j <= i; ++j) {
                const int segEnd = quotes[j].maturity_ - schedule.valuationDate_;
                legs = Advance(legs, days, segStart, segEnd, activeHazards[j], loss);
                segStart = segEnd;
            }
            const AAD::Number_ annuity = legs.Annuity();
            const AAD::Number_ residual = legs.protection_ - quotes[i].spread_ * annuity;
            annuities[i] = AAD::Value(annuity);

            AAD::Adjoint(residual) = 1.0;
            AAD::PropagateToStart(*AAD::Tape());
            for (size_t j = 0; j <= i; ++j)
                jLambda(static_cast<int>(i), static_cast<int>(j)) = AAD::Adjoint(activeHazards[j]);
        }

        // Solve J_lambda * (dHazard / dSpread) = diag(annuities) by lower-triangular forward substitution.
        Matrix_<> dHazardDSpread(static_cast<int>(m), static_cast<int>(m), 0.0);
        for (size_t col = 0; col < m; ++col) {
            for (size_t row = col; row < m; ++row) {
                double rhs = (row == col) ? annuities[row] : 0.0;
                for (size_t k = col; k < row; ++k)
                    rhs -= jLambda(static_cast<int>(row), static_cast<int>(k)) * dHazardDSpread(static_cast<int>(k), static_cast<int>(col));
                const double diag = jLambda(static_cast<int>(row), static_cast<int>(row));
                REQUIRE(std::isfinite(diag) && std::abs(diag) > 1e-14, "SingularCdsJacobian: zero diagonal sensitivity in CDS bootstrap");
                dHazardDSpread(static_cast<int>(row), static_cast<int>(col)) = rhs / diag;
            }
        }
        return {hazards, std::move(dHazardDSpread)};
    }
} // namespace Dal
