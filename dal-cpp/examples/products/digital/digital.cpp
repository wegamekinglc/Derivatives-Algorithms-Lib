#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

int main() {
    RegisterAll_::Init();
    const Date_ today(2022, 9, 25);
    const Date_ maturity(2025, 9, 25);
    Global::Dates_::SetEvaluationDate(today);
    constexpr double spot = 100.0, vol = 0.15, rate = 0.0, div = 0.0, strike = 120.0;
    const double time = (maturity - today) / DAYS_PER_YEAR;
    const double rootTime = std::sqrt(time);
    const double d1 = (std::log(spot / strike) + (rate - div + 0.5 * vol * vol) * time) / (vol * rootTime);
    const double d2 = d1 - vol * rootTime;
    const double density = std::exp(-0.5 * d2 * d2) / std::sqrt(2.0 * std::acos(-1.0));
    const double reference = std::exp(-rate * time) * 0.5 * std::erfc(-d2 / std::sqrt(2.0));
    const double delta = std::exp(-rate * time) * density / (spot * vol * rootTime);
    const double vega = -std::exp(-rate * time) * density * d1 / vol;
    const double gamma = -std::exp(-rate * time) * d1 * density / (spot * spot * vol * vol * time);

    const ScriptProductData_ product(
        "digital-call", {Cell_("STRIKE"), Cell_(maturity)},
        {ToString(strike), "IF spot() >= STRIKE:2.0 THEN pay PAYS 1.0 ELSE pay PAYS 0.0 END"});
    const Handle_<ModelData_> model(new BSModelData_("bs", spot, vol, rate, div));
    constexpr size_t PATHS = size_t{1} << 16;

    const auto [plain, plainMs] = Examples::TimedMedian([&] { return MCSimulation<double>(product, model, PATHS); }, 1, 3);
    MonteCarloSettings_ settings;
    settings.compiled_ = true;
    const auto firstOrder = Examples::MeasureFirstOrder("Digital call", product, model, PATHS, {}, settings);
    settings.secondOrderInputs_ = {"spot", "vol"};
    const auto [risk, secondOrderMs] = Examples::TimedMedian([&] { return MCSimulation<AAD::Number_>(product, model, PATHS, {}, settings); }, 1, 3);

    const double pv = risk.aggregated_ / static_cast<double>(PATHS);
    REQUIRE(std::isfinite(pv) && std::isfinite(risk.SecondOrder("spot")) && std::isfinite(risk.SecondOrder("vol")),
            "digital second-order result must be finite");
    REQUIRE(std::abs(pv - reference) < 0.02 && std::abs(pv - plain.aggregated_ / static_cast<double>(PATHS)) < 0.02,
            "digital Monte Carlo value differs from its reference");

    Examples::Table_ table("Digital call: smoothed MC pricing with selected second-order risk (" + std::to_string(PATHS) + " Sobol paths)",
                           {Examples::LeftCol("Measure", 14), Examples::RightCol("Monte Carlo", 16), Examples::RightCol("Analytic", 16),
                            Examples::RightCol("Difference", 14)});
    table.AddRow({"PV", ExampleFloat(pv, 8), ExampleFloat(reference, 8), Examples::FmtSignedFixed(pv - reference, 8)});
    table.AddRow({"Delta", ExampleFloat(risk["spot"], 8), ExampleFloat(delta, 8), Examples::FmtSignedFixed(risk["spot"] - delta, 8)});
    table.AddRow({"Vega", ExampleFloat(risk["vol"], 8), ExampleFloat(vega, 8), Examples::FmtSignedFixed(risk["vol"] - vega, 8)});
    table.AddRow({"Gamma", ExampleFloat(risk.SecondOrder("spot"), 8), ExampleFloat(gamma, 8),
                  Examples::FmtSignedFixed(risk.SecondOrder("spot") - gamma, 8)});
    table.AddRow({"Volga", ExampleFloat(risk.SecondOrder("vol"), 8), "-", "-"});
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({firstOrder});
    Examples::PrintPerformanceTable({{"MC plain double", "scalar", std::to_string(PATHS) + " paths", plainMs, "median of 3"},
                                     {"MC 1st-order AAD", firstOrder.result_.aad_.engine_.c_str(), std::to_string(PATHS) + " paths",
                                      firstOrder.jitMs_, Examples::Execution(firstOrder.result_.aad_)},
                                     {"MC 2nd-order AAD", Examples::EngineLabel(risk.aad_), std::to_string(PATHS) + " paths", secondOrderMs,
                                      "median of 3 (Gamma + Volga)"}});
    return 0;
}
