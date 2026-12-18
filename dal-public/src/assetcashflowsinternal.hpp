#pragma once

#include <cmath>

#include <dal-public/src/assetcashflows.hpp>
#include <dal/platform/platform.hpp>

namespace Dal::AssetCashflows {
    inline double Discount(const DiscountCurve_& curve, const Date_& from, const Date_& to) {
        const double df = curve(from, to);
        REQUIRE(std::isfinite(df) && df > 0.0, "Expected a finite positive discount factor");
        return df;
    }
} // namespace Dal::AssetCashflows
