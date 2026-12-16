#pragma once

#include <algorithm>

#include <dal/protocol/rateconvention.hpp>

namespace Dal::OvernightInternal {
    struct Interval_ {
        Date_ start_, end_, rateStart_, rateEnd_;
    };

    template <class F_> void ForEach(const Date_& first, const Date_& last, const RateIndexConvention_& index, const F_& visit) {
        REQUIRE(index.fixingLag_ >= 0, "Overnight fixing lag must be nonnegative");
        const auto& calendar = index.fixingHolidays_;
        auto start = Holidays::PrevBus(calendar, first);
        auto rateStart = start;
        for (int i = 0; i < index.fixingLag_; ++i)
            rateStart = Holidays::PrevBus(calendar, rateStart.AddDays(-1));
        while (start < last) {
            const auto end = Holidays::NextBus(calendar, start.AddDays(1));
            const auto rateEnd = index.fixingLag_ == 0 ? end : Holidays::NextBus(calendar, rateStart.AddDays(1));
            // Only the coupon weight is clipped. An overnight fixing always spans a full business interval.
            visit(Interval_{std::max(first, start), std::min(last, end), rateStart, rateEnd});
            start = end;
            rateStart = rateEnd;
        }
    }
} // namespace Dal::OvernightInternal
