#include <algorithm>
#include <limits>

#include <dal-public/src/assetcashflowsinternal.hpp>

namespace Dal {
    namespace {
        void ValidateCreditInputs(const CdsSchedule_& schedule, const Vector_<HazardPillar_>& hazards, double notional, double spread) {
            REQUIRE(std::isfinite(notional) && notional > 0. && std::isfinite(spread) && spread >= 0., "Invalid CDS notional or spread");
            auto previous = schedule.valuationDate_;
            for (const auto& pillar : hazards) {
                REQUIRE(pillar.through_ > previous && std::isfinite(pillar.hazard_) && pillar.hazard_ >= 0., "Invalid hazard pillar");
                previous = pillar.through_;
            }
            REQUIRE(!schedule.premiumDates_.empty() && previous >= schedule.premiumDates_.back(), "Missing hazard coverage");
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
                const double couponDf = AssetCashflows::Discount(curve, today, end);
                for (int day = 1; day <= end - start; ++day) {
                    const auto settlement = start.AddDays(day).AddDays(schedule.settlementDays_);
                    const double df = AssetCashflows::Discount(curve, today, settlement);
                    const double fraction = day / 360.;
                    days.push_back({df, schedule.accrueOnDefault_ ? fraction : 0., day == end - start ? fraction * couponDf : 0.});
                }
                start = end;
            }
            return days;
        }

        struct Legs_ {
            double survival_ = 1.;
            double defaults_ = 0.;
            double scheduled_ = 0.;
            double accrued_ = 0.;
            double protection_ = 0.;

            double Annuity() const { return scheduled_ + accrued_; }
        };

        Legs_ Advance(Legs_ legs, const Vector_<Day_>& days, int first, int last, double hazard, double loss) {
            const double prob = -std::expm1(-hazard / 365.);
            const double survival = legs.survival_;
            for (int i = first; i < last; ++i) {
                const auto& day = days[i];
                const double mass = legs.survival_ * prob;
                const double discounted = mass * day.defaultDf_;
                legs.defaults_ += mass;
                legs.protection_ += discounted * loss;
                legs.accrued_ += discounted * day.accrual_;
                legs.survival_ -= mass;
                legs.scheduled_ += legs.survival_ * day.scheduled_;
            }
            legs.survival_ = survival * std::exp(-hazard * ((last - first) / 365.));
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
            Legs_ legs;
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
        Legs_ fitted;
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
} // namespace Dal
