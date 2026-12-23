#include <charconv>
#include <cmath>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include <dal/model/blackscholes.hpp>
#include <dal/model/hybriddata.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/utilities/algorithms.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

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
} // namespace

int main(int argc, char* argv[]) {
    const auto parsed = ParsePaths(argc, argv);
    if (!parsed) {
        std::cerr << "Usage: uoc [paths] (positive integer)\n";
        return 1;
    }
    RegisterAll_::Init();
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
    const size_t paths = static_cast<size_t>(*parsed);

    const auto bsModel = Handle_<ModelData_>(new BSModelData_("bs", spot, vol, rate, div));
    const auto [plain, plainMs] = Examples::TimedMedian([&] { return MCSimulation<double>(product, model, paths); }, 1, 3);
    MonteCarloSettings_ settings;
    settings.compiled_ = true;
    settings.smooth_ = 0.1;
    const auto bsFirstOrder = Examples::MeasureFirstOrder("BS UOC (156W)", product, bsModel, paths, {}, settings);
    const auto firstOrder = Examples::MeasureFirstOrder("Local-vol UOC (156W)", product, model, paths, {}, settings);
    settings.secondOrderInputs_ = {"spot:EQ[UOC]", "STRIKE"};
    const auto [risk, secondOrderMs] = Examples::TimedOnce([&] { return MCSimulation<AAD::Number_>(product, model, paths, {}, settings); });

    const double pv = risk.aggregated_ / static_cast<double>(paths);
    const double plainPv = plain.aggregated_ / static_cast<double>(paths);
    REQUIRE(std::isfinite(pv) && std::isfinite(risk.SecondOrder("spot:EQ[UOC]")) && std::isfinite(risk.SecondOrder("STRIKE")),
            "UOC second-order result must be finite");

    Examples::Table_ table("Up-and-out call: smoothed local-vol MC with selected second-order risk (" + std::to_string(paths) + " paths)",
                           {Examples::LeftCol("Measure", 22), Examples::RightCol("Value", 18)});
    table.AddRow({"plain PV", ExampleFloat(plainPv, 8)});
    table.AddRow({"PV", ExampleFloat(pv, 8)});
    table.AddRow({"Delta", ExampleFloat(risk["spot:EQ[UOC]"], 8)});
    table.AddRow({"dStrike", ExampleFloat(risk["STRIKE"], 8)});
    table.AddRow({"Gamma", ExampleFloat(risk.SecondOrder("spot:EQ[UOC]"), 8)});
    table.AddRow({"d2_Strike", ExampleFloat(risk.SecondOrder("STRIKE"), 8)});
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({bsFirstOrder, firstOrder});
    Examples::PrintPerformanceTable({{"Local-vol plain double", "scalar", std::to_string(paths) + " paths", plainMs, "median of 3"},
                                     {"BS UOC 1st-order AAD", Examples::EngineLabel(bsFirstOrder.result_.aad_), std::to_string(paths) + " paths",
                                      bsFirstOrder.jitMs_, Examples::Execution(bsFirstOrder.result_.aad_)},
                                     {"Local-vol 1st-order AAD", Examples::EngineLabel(firstOrder.result_.aad_), std::to_string(paths) + " paths",
                                      firstOrder.jitMs_, Examples::Execution(firstOrder.result_.aad_)},
                                     {"Local-vol 2nd-order AAD", Examples::EngineLabel(risk.aad_), std::to_string(paths) + " paths", secondOrderMs,
                                      "spot + STRIKE curvature"}});
    return 0;
}
