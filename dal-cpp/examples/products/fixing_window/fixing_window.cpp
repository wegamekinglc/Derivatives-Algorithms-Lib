#include <iostream>
#include <string>

#include <dal/indice/indexpath.hpp>
#include <dal/utilities/exceptions.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

int main() {
    const Date_ start(2026, 9, 21);
    const DateTime_ first(start, 10), second(start.AddDays(1), 10), end(start.AddDays(2), 10);
    IndexPathHistorical_ history({{first, 93.}, {DateTime_(start, 12), 140.}, {second, 108.}, {end, 60.}});

    double high = 0.0, low = 0.0, inside = 0.0;
    constexpr int REPS = 10000;
    double checksum = 0.0;
    const double ms = Examples::MeasureMedianMs(
        [&] {
            for (int i = 0; i < REPS; ++i) {
                high = history.Extremum(true, first, end, 1., {95., 105.});
                low = history.Extremum(false, first, end, 1., {95., 105.});
                inside = history.AllInRangeProb(first, end, {90., 110.}, 1., 0.);
                checksum += high + low + inside;
            }
        },
        1, 3);
    REQUIRE(high == 105. && low == 95. && inside == 1. && std::isfinite(checksum), "Unexpected monitored levels");

    history.fixings_.erase(second);
    std::string rejection;
    try {
        (void)history.Extremum(true, first, end, 1., {95., 105.});
    } catch (const Exception_& error) {
        rejection = error.what();
    }
    REQUIRE(!rejection.empty(), "A missing scheduled fixing must not be skipped");

    Examples::Table_ table("Scheduled fixing window monitoring",
                           {Examples::LeftCol("Check", 34), Examples::RightCol("Result", 14), Examples::LeftCol("Status", 18)});
    table.AddRow({"Collared low (95..105)", Examples::FmtFixed(low, 2), "OK"});
    table.AddRow({"Collared high (95..105)", Examples::FmtFixed(high, 2), "OK"});
    table.AddRow({"All raw observations in [90, 110]", Examples::FmtFixed(inside, 2), "OK"});
    table.AddRow({"Missing scheduled fixing", "rejected", "OK"});
    table.Print(std::cout, true);

    Examples::PrintPerformanceTable({{"Historical window queries", "scalar", std::to_string(REPS) + " x 3 ops", ms, "median of 3"}});
    return 0;
}
