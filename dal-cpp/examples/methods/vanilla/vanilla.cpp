#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/distribution/black.hpp>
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
    const Date_ maturity(2025, 9, 24);
    Global::Dates_::SetEvaluationDate(today);
    constexpr double spot = 100.0, vol = 0.15, rate = 0.05, div = 0.03, strike = 120.0;
    const double time = (maturity - today) / DAYS_PER_YEAR;
    const double rootTime = std::sqrt(time);
    const double d1 = (std::log(spot / strike) + (rate - div + 0.5 * vol * vol) * time) / (vol * rootTime);
    const double d2 = d1 - vol * rootTime;
    const double density = std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * std::acos(-1.0));
    const double reference = std::exp(-rate * time) *
                             Distribution::BlackOpt(spot * std::exp((rate - div) * time), vol * rootTime, strike, OptionType_("CALL"));
    const double delta = std::exp(-div * time) * 0.5 * std::erfc(-d1 / std::sqrt(2.0));
    const double vega = spot * std::exp(-div * time) * density * rootTime;
    const double gamma = std::exp(-div * time) * density / (spot * vol * rootTime);
    const double volga = vega * d1 * d2 / vol;

    const ScriptProductData_ product("vanilla-call", {Cell_("STRIKE"), Cell_(maturity)}, {ToString(strike), "pay PAYS MAX(spot() - STRIKE, 0)"});
    const Handle_<ModelData_> model(new BSModelData_("bs", spot, vol, rate, div));
    constexpr size_t PATHS = size_t{1} << 16;

    const auto [plain, plainMs] = Examples::TimedMedian([&] { return MCSimulation<double>(product, model, PATHS); }, 1, 3);
    MonteCarloSettings_ settings;
    settings.smooth_ = 0.25;
    settings.compiled_ = true;
    const auto firstOrder = Examples::MeasureFirstOrder("Vanilla call", product, model, PATHS, {}, settings);
    settings.secondOrderInputs_ = {"spot", "vol"};
    const auto [risk, secondOrderMs] = Examples::TimedMedian([&] { return MCSimulation<AAD::Number_>(product, model, PATHS, {}, settings); }, 1, 3);

    const double pv = risk.aggregated_ / static_cast<double>(PATHS);
    REQUIRE(std::isfinite(pv) && std::abs(pv - plain.aggregated_ / static_cast<double>(PATHS)) < 0.02,
            "plain and second-order Monte Carlo values disagree");
    REQUIRE(std::abs(risk.SecondOrder("spot") - gamma) < 5e-4, "Monte Carlo Gamma differs from Black-Scholes");

    Examples::Table_ table("European call: Monte Carlo vs Black-Scholes analytic (" + std::to_string(PATHS) + " Sobol paths)",
                           {Examples::LeftCol("Measure", 14), Examples::RightCol("Monte Carlo", 16), Examples::RightCol("Analytic", 16),
                            Examples::RightCol("Difference", 14)});
    const auto add = [&](const char* name, double mc, double exact) {
        table.AddRow({name, ExampleFloat(mc, 8), ExampleFloat(exact, 8), Examples::FmtSignedFixed(mc - exact, 8)});
    };
    add("PV", pv, reference);
    add("Delta", risk["spot"], delta);
    add("Vega", risk["vol"], vega);
    add("Gamma", risk.SecondOrder("spot"), gamma);
    add("Volga", risk.SecondOrder("vol"), volga);
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({firstOrder});
    Examples::PrintPerformanceTable({{"MC plain double", "scalar", std::to_string(PATHS) + " paths", plainMs, "median of 3"},
                                     {"MC 1st-order AAD", firstOrder.result_.aad_.engine_.c_str(), std::to_string(PATHS) + " paths",
                                      firstOrder.jitMs_, Examples::Execution(firstOrder.result_.aad_)},
                                     {"MC 2nd-order AAD", Examples::EngineLabel(risk.aad_), std::to_string(PATHS) + " paths", secondOrderMs,
                                      "median of 3 (Gamma + Volga)"}});
    return 0;
}
