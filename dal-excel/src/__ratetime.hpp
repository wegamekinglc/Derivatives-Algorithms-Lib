#pragma once

#include <climits>
#include <cmath>

#include <dal-public/src/types.hpp>

namespace Dal::Excel {
    inline DateTime_ RateTime(const Cell_& value, const char* field) {
        if (Cell::IsDate(value))
            return DateTime_(Cell::ToDate(value));
        if (!Cell::IsDouble(value))
            return Cell::ToDateTime(value);

        const double serial = Cell::ToDouble(value);
        REQUIRE(std::isfinite(serial), String_(field) + " must be a finite Excel serial date");
        const double day = std::floor(serial);
        REQUIRE(day >= INT_MIN && day <= INT_MAX, String_(field) + " is outside the Excel serial date range");
        const double fraction = serial - day;
        // Recover a publication minute only if Excel would emit this exact serial. Keep adjacent serials distinct.
        const double minuteFraction = std::round(fraction * 1440.0) / 1440.0;
        return DateTime_(Date::FromExcel(static_cast<int>(day)), day + minuteFraction == serial ? minuteFraction : fraction);
    }
} // namespace Dal::Excel
