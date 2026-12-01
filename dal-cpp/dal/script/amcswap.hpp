#pragma once

#include <optional>

#include <dal/currency/currency.hpp>
#include <dal/math/vectors.hpp>
#include <dal/time/date.hpp>

namespace Dal::Script {
    struct AmcSwapTemplate_ {
        Ccy_ currency_;
        Date_ start_, maturity_;
        bool payFixed_;
        String_ notional_, strike_;
        size_t sourceRow_;
    };

    std::optional<AmcSwapTemplate_> ParseAmcSwapTemplate(const String_& text, size_t sourceRow);
    Vector_<std::pair<Date_, String_>> AmcSwapCouponRows(const String_& stream, const AmcSwapTemplate_& spec);
} // namespace Dal::Script
