//
// Local reporting helpers for this public-facade example.
//

#pragma once

#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal-public/src/types.hpp>

#include "../../../dal-cpp/examples/exampletable.hpp"

namespace Dal::Examples {
    inline void PrintReferenceHeader(const char* title) {
        std::cout << '\n'
                  << title << '\n'
                  << std::left << std::setw(36) << "Quantity" << "  " << std::right << std::setw(16) << "Native" << "  " << std::setw(16)
                  << "Reference" << "  " << std::setw(14) << "Absolute error" << '\n'
                  << std::string(88, '-') << '\n';
    }

    inline void PrintReferenceFooter() { std::cout << std::string(88, '-') << '\n'; }

    inline void Compare(const char* quantity, double actual, double reference, double tolerance = 1e-10) {
        const double error = std::abs(actual - reference);
        std::cout << std::left << std::setw(36) << quantity << "  " << std::right << std::setw(16) << FmtFixed(actual, 8) << "  " << std::setw(16)
                  << FmtFixed(reference, 8) << "  " << std::setw(14) << FmtSci(error, 3) << '\n';
        REQUIRE(std::isfinite(actual) && error <= tolerance, String_("AAD example: ") + quantity + " reference mismatch");
    }
} // namespace Dal::Examples
