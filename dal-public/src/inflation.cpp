#include <algorithm>
#include <map>

#include <dal-public/src/assetcashflowsinternal.hpp>

namespace Dal {
    namespace {
        void ValidateDates(const ZeroCouponInflationSwap_& deal, const DateTime_& valuation) {
            REQUIRE(valuation.IsValid() && deal.start_.IsValid() && deal.start_ < deal.end_ && deal.end_ <= deal.payment_ &&
                        valuation.Date() <= deal.payment_,
                    "Invalid inflation swap dates");
            REQUIRE(deal.lagMonths_ >= 0 && std::isfinite(deal.years_) && deal.years_ > 0., "Invalid CPI lag or compounding term");
        }

        void ValidateMonths(const Vector_<CpiMonth_>& months) {
            Date_ previous;
            for (const auto& row : months) {
                REQUIRE(row.month_ > previous && Date::Day(row.month_) == 1 && row.publication_.IsValid(), "Invalid or unordered CPI month");
                previous = row.month_;
            }
        }

        struct Weights_ {
            double start_ = 0.;
            double end_ = 0.;
        };

        std::map<Date_, Weights_> ObservationWeights(const ZeroCouponInflationSwap_& deal) {
            std::map<Date_, Weights_> weights;
            const auto add = [&](const Date_& date, double Weights_::*leg) {
                const auto year = Date::Year(date);
                const auto month = Date::Month(date);
                const auto first = Date::AddMonths(Date_(year, month, 1), -deal.lagMonths_);
                const double w = deal.interpolate_ ? (Date::Day(date) - 1.) / Date::DaysInMonth(year, month) : 0.;
                weights[first].*leg = 1. - w;
                if (w > 0.)
                    weights[Date::AddMonths(first, 1)].*leg = w;
            };
            add(deal.start_, &Weights_::start_);
            add(deal.end_, &Weights_::end_);
            return weights;
        }

        CpiContribution_ Resolve(const Vector_<CpiMonth_>& months, const Date_& month, const DateTime_& valuation) {
            const auto it = std::lower_bound(months.begin(), months.end(), month, [](const auto& row, const Date_& key) { return row.month_ < key; });
            REQUIRE(it != months.end() && it->month_ == month, "Missing reference CPI month");
            const bool published = it->publication_ <= valuation;
            const auto& level = published ? it->fixing_ : it->forecast_;
            REQUIRE(level.has_value(), published ? "Missing published CPI fixing" : "Missing unpublished CPI forecast");
            REQUIRE(std::isfinite(*level) && *level > 0., "Invalid CPI level");
            return {month, published, *level, 0.};
        }
    } // namespace

    InflationSwapValue_ PriceZeroCouponInflationSwap(const ZeroCouponInflationSwap_& deal,
                                                    const DateTime_& valuation,
                                                    const Vector_<CpiMonth_>& months,
                                                    const DiscountCurve_& discount) {
        ValidateDates(deal, valuation);
        ValidateMonths(months);
        REQUIRE(std::isfinite(deal.notional_) && deal.notional_ > 0. && std::isfinite(deal.fixedRate_) && deal.fixedRate_ > -1.,
                "Invalid inflation swap notional or rate");

        InflationSwapValue_ result{};
        const auto weights = ObservationWeights(deal);
        result.months_.reserve(weights.size());
        for (const auto& [month, entry] : weights) {
            const auto contribution = Resolve(months, month, valuation);
            result.months_.push_back(contribution);
            result.startIndex_ += entry.start_ * contribution.level_;
            result.endIndex_ += entry.end_ * contribution.level_;
        }
        const double scale = deal.notional_ * AssetCashflows::Discount(discount, valuation.Date(), deal.payment_);
        const double ratio = result.endIndex_ / result.startIndex_;
        const double growth = deal.years_ * std::log1p(deal.fixedRate_);
        result.pv_ = scale * ((result.endIndex_ - result.startIndex_) / result.startIndex_ - std::expm1(growth));
        result.fairRate_ = std::expm1(std::log(ratio) / deal.years_);
        result.fixedRatePv01_ = -scale * 1e-4 * deal.years_ * std::exp(growth) / (1. + deal.fixedRate_);
        REQUIRE(std::isfinite(result.pv_) && std::isfinite(result.fairRate_) && std::isfinite(result.fixedRatePv01_),
                "Non-finite inflation swap value");
        for (auto& row : result.months_) {
            const auto& w = weights.at(row.month_);
            row.sensitivity_ = scale / result.startIndex_ * (w.end_ - ratio * w.start_);
            REQUIRE(std::isfinite(row.sensitivity_), "Non-finite CPI sensitivity");
        }
        return result;
    }
} // namespace Dal
