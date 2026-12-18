#pragma once

#include <cmath>
#include <iostream>

#include <dal/time/date.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Lab {
    inline const Dal::Date_ TODAY(2026, 9, 28), MID(2027, 3, 27), END(2027, 9, 28);

    inline void Report(const char* key, double value) {
        REQUIRE(std::isfinite(value), "Nonfinite valuation example result");
        std::cout << "LAB," << key << ',' << value << '\n';
    }

    inline void Check(const char* key, double value, double reference, double tolerance = 1e-10) {
        Report(key, value);
        REQUIRE(std::abs(value - reference) <= tolerance, Dal::String_("Unexpected result for ") + key);
    }

    void Settlement();
    void Engines();
    void Policy();
    void Portfolio();
    void Refit();
    void Delivery();
    void Currency();
    void Credit();
    void Inflation();
    void Dividends();
} // namespace Lab
