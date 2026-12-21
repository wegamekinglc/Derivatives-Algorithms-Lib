#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

int main() {
    RegisterAll_::Init(1);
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
    const double gamma = -std::exp(-rate * time) * d1 * density / (spot * spot * vol * vol * time);

    const ScriptProductData_ product(
        "digital-call", {Cell_("STRIKE"), Cell_(maturity)},
        {ToString(strike), "IF spot() >= STRIKE:2.0 THEN pay PAYS 1.0 ELSE pay PAYS 0.0 END"});
    const Handle_<ModelData_> model(new BSModelData_("bs", spot, vol, rate, div));
    constexpr size_t PATHS = size_t{1} << 16;
    const auto plain = MCSimulation<double>(product, model, PATHS);
    MonteCarloSettings_ settings;
    Examples::CompareFirstOrder("Digital call", product, model, PATHS, {}, settings);
    settings.secondOrderInputs_ = {"spot", "vol"};
    const auto risk = MCSimulation<AAD::Number_>(product, model, PATHS, {}, settings);
    const double pv = risk.aggregated_ / static_cast<double>(PATHS);
    REQUIRE(std::isfinite(pv) && std::isfinite(risk.SecondOrder("spot")) && std::isfinite(risk.SecondOrder("vol")),
            "digital second-order result must be finite");
    REQUIRE(std::abs(pv - reference) < 0.02 && std::abs(pv - plain.aggregated_ / static_cast<double>(PATHS)) < 0.02,
            "digital Monte Carlo value differs from its reference");

    std::cout << "\nDigital call: smoothed MC pricing with selected second-order risk\n"
              << std::left << std::setw(18) << "Measure" << std::right << std::setw(18) << "Monte Carlo" << std::setw(18) << "Analytic" << '\n'
              << std::string(54, '-') << '\n' << std::fixed << std::setprecision(8)
              << std::left << std::setw(18) << "PV" << std::right << std::setw(18) << pv << std::setw(18) << reference << '\n'
              << std::left << std::setw(18) << "Delta" << std::right << std::setw(18) << risk["spot"] << std::setw(18) << "-" << '\n'
              << std::left << std::setw(18) << "Vega" << std::right << std::setw(18) << risk["vol"] << std::setw(18) << "-" << '\n'
              << std::left << std::setw(18) << "Gamma" << std::right << std::setw(18) << risk.SecondOrder("spot") << std::setw(18) << gamma << '\n'
              << std::left << std::setw(18) << "Volga" << std::right << std::setw(18) << risk.SecondOrder("vol") << std::setw(18) << "-" << '\n';
    return 0;
}
