#include <iostream>
#include <string>

#include <dal/platform/platform.hpp>

#include <dal/model/blackscholes.hpp>
#include <dal/model/factory.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/diagnostics.hpp>
#include <dal/script/event.hpp>
#include <dal/script/preparation.hpp>
#include <dal/script/settings.hpp>
#include <dal/script/simulation.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

int main() {
    using namespace Dal;
    RegisterAll_::Init();
    Script::ScriptProductSettings_ contract;
    contract.defaultIndex_ = "EQ[DAL196_TEST]";
    const Script::ScriptProductData_ product("historical-observation", {Cell_("SCALE"), Cell_(Date_(2026, 9, 11)), Cell_(Date_(2026, 9, 22))},
                                             {"2.0", "x = SCALE * FIX(EQ[DAL196_TEST])", "pay PAYS x"}, contract);
    Script::ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = Date_(2026, 9, 12);
    valuation.fixings_ =
        Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_({{"EQ[DAL196_TEST]", {{DateTime_(Date_(2026, 9, 11), 0.0), 80.0}}}}));
    const Handle_<ModelData_> model(new BSModelData_("fixture", 100.0, 0.0, 0.0, 0.0));
    Script::MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    simulation.compiled_ = true;
    constexpr size_t PATHS = 4096;

    const auto firstOrder = Examples::MeasureFirstOrder("Historical observation", product, model, PATHS, valuation, simulation);
    simulation.secondOrderInputs_ = {"spot", "SCALE"};
    const auto [result, secondOrderMs] =
        Examples::TimedMedian([&] { return Script::MCSimulation<AAD::Number_>(product, model, PATHS, valuation, simulation); }, 1, 3);
    const double pv = result.aggregated_ / PATHS;
    REQUIRE(pv == 160.0 && result["SCALE"] == 80.0 && result.SecondOrder("spot") == 0.0 && result.SecondOrder("SCALE") == 0.0,
            "historical price/risk example failed");

    auto diagnosticModel = CreateModel<double>(model);
    const auto [prepared, prepareMs] = Examples::TimedMedian([&] { return Script::PrepareScript(product, diagnosticModel.get(), valuation, {}); }, 1, 3);

    Examples::Table_ table("Historical fixing contract settings (" + std::to_string(PATHS) + " paths)",
                           {Examples::LeftCol("Measure", 18), Examples::RightCol("Value", 14), Examples::RightCol("Expected", 14)});
    table.AddRow({"PV", Examples::FmtFixed(pv, 4), "160.0000"});
    table.AddRow({"d_SCALE", Examples::FmtFixed(result["SCALE"], 4), "80.0000"});
    table.AddRow({"d2_spot", Examples::FmtFixed(result.SecondOrder("spot"), 4), "0.0000"});
    table.AddRow({"d2_SCALE", Examples::FmtFixed(result.SecondOrder("SCALE"), 4), "0.0000"});
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({firstOrder});
    Examples::PrintPerformanceTable({{"PrepareScript", "scalar", "1 contract", prepareMs, "median of 3"},
                                     {"MC 1st-order AAD", firstOrder.result_.aad_.engine_.c_str(), std::to_string(PATHS) + " paths",
                                      firstOrder.jitMs_, Examples::Execution(firstOrder.result_.aad_)},
                                     {"MC 2nd-order AAD", Examples::EngineLabel(result.aad_), std::to_string(PATHS) + " paths", secondOrderMs,
                                      "median of 3"}});
    std::cout << '\n' << Script::DescribeScriptProductData(product) << '\n' << Script::ExplainPreparedScript(prepared) << '\n';
    return 0;
}
