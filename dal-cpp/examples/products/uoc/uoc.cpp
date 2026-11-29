#include <charconv>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include <dal/model/hybriddata.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/utilities/algorithms.hpp>

using namespace Dal;
using namespace Dal::Script;

namespace {
    std::optional<int> ParsePaths(int argc, char* argv[]) {
        if (argc > 2)
            return std::nullopt;
        if (argc == 1)
            return 1 << 16;
        int paths = 0;
        const std::string_view text(argv[1]);
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), paths);
        if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() || paths <= 0)
            return std::nullopt;
        return paths;
    }
}

int main(int argc, char* argv[]) {
    const auto parsed = ParsePaths(argc, argv);
    if (!parsed) {
        std::cerr << "Usage: uoc [paths] (positive integer)\n";
        return 1;
    }
    RegisterAll_::Init(1);
    const Date_ today(2022, 9, 25);
    const Date_ maturity(2025, 9, 25);
    Global::Dates_::SetEvaluationDate(today);
    constexpr double spot = 100.0, vol = 0.15, rate = 0.0, div = 0.0, strike = 120.0, barrier = 150.0;
    const auto times = Vector::XRange(0.0, 5.0, 61);
    const auto spots = Vector::XRange(50.0, 200.0, 31);
    const auto model = MakeFlatRateLocalVolHybridModelData("local_vol", "EQ[UOC]", spot, rate, div, spots, times,
                                                            Matrix_<>(spots.size(), times.size(), vol));
    const ScriptProductData_ product(
        "up-and-out-call", {Cell_("STRIKE"), Cell_("BARRIER"), Cell_(today),
                            Cell_("START: " + Date::ToString(today) + " END: " + Date::ToString(maturity) + " FREQ: 1W"), Cell_(maturity)},
        {ToString(strike), ToString(barrier), "alive = 1", "if spot() >= BARRIER:0.1 then alive = 0 end",
         "pay PAYS alive * MAX(spot() - STRIKE, 0.0)"});
    const auto plain = MCSimulation<double>(product, model, *parsed);
    MonteCarloSettings_ settings;
    settings.smooth_ = 0.1;
    settings.secondOrderInputs_ = {"spot:EQ[UOC]", "STRIKE"};
    const auto risk = MCSimulation<AAD::Number_>(product, model, *parsed, {}, settings);
    const double pv = risk.aggregated_ / static_cast<double>(*parsed);
    REQUIRE(std::isfinite(pv) && std::isfinite(risk.SecondOrder("spot:EQ[UOC]")) && std::isfinite(risk.SecondOrder("STRIKE")),
            "UOC second-order result must be finite");
    std::cout << "\nUp-and-out call: smoothed local-vol MC with selected second-order risk\n"
              << std::fixed << std::setprecision(8) << "PV=" << pv << ", plain PV=" << plain.aggregated_ / static_cast<double>(*parsed)
              << "\nDelta=" << risk["spot:EQ[UOC]"] << ", dStrike=" << risk["STRIKE"]
              << "\nGamma=" << risk.SecondOrder("spot:EQ[UOC]") << ", d2_Strike=" << risk.SecondOrder("STRIKE") << '\n';
    return 0;
}
