#include <iostream>

#include <dal/indice/indexpath.hpp>
#include <dal/utilities/exceptions.hpp>

using namespace Dal;

int main() {
    const Date_ start(2026, 9, 21);
    const DateTime_ first(start, 10), second(start.AddDays(1), 10), end(start.AddDays(2), 10);
    IndexPathHistorical_ history({{first, 93.}, {DateTime_(start, 12), 140.}, {second, 108.}, {end, 60.}});

    // Sample once a day at 10:00. The noon print and the closing boundary are outside the grid.
    const auto high = history.Extremum(true, first, end, 1., {95., 105.});
    const auto low = history.Extremum(false, first, end, 1., {95., 105.});
    const auto inside = history.AllInRangeProb(first, end, {90., 110.}, 1., 0.);
    REQUIRE(high == 105. && low == 95. && inside == 1., "Unexpected monitored levels");
    std::cout << "Collared range [" << low << ", " << high << "], all raw observations in [90, 110] = " << inside << '\n';

    history.fixings_.erase(second);
    try {
        (void)history.Extremum(true, first, end, 1., {95., 105.});
    } catch (const Exception_& error) {
        std::cout << "Missing second observation correctly rejected\n" << error.what() << '\n';
        return 0;
    }
    THROW("A missing scheduled fixing must not be skipped");
}
