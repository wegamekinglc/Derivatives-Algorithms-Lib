//
// Created by wegam on 2020/12/21.
//

#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

#include <dal/math/distribution/black.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../floatformat.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

int main() {
    RegisterAll_::Init();

    Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

    const double spot = 100.0;
    const double vol = 0.15;
    const double rate = 0.05;
    const double div = 0.03;
    const double strike = 120.0;
    const Date_ maturity(2025, 9, 24);
    const double t = (maturity - Global::Dates_::EvaluationDate()) / 365.0;

    Vector_<Cell_> eventDates(1, Cell_("STRIKE"));
    Vector_<String_> events(1, ToString(strike));
    eventDates.push_back(Cell_(maturity));
    events.push_back("call pays MAX(spot() - STRIKE, 0.0)");

    double discounts = std::exp(-rate * t);
    double fwd = std::exp((rate - div) * t) * spot;
    double volStd = std::sqrt(t) * vol;
    const auto benchmark = discounts * Distribution::BlackOpt(fwd, volStd, strike, OptionType_::Value_::CALL);

    Handle_<ModelData_> modelData(new BSModelData_("bsmodel", spot, vol, rate, div));
    const ScriptProductData_ data("call", eventDates, events);
    ScriptProduct_ product(eventDates, events, "call");
    product.PreProcess(true, true);

    constexpr int WIDTH = 14;
    std::ostringstream header;
    header << std::left << std::setw(WIDTH) << "Method" << std::right << std::setw(WIDTH) << "Paths"
           << std::setw(WIDTH) << "Initial spot" << std::setw(WIDTH) << "MC PV" << std::setw(WIDTH) << "Black PV";
    for (const auto& name : Vector::Join(modelData->parameterLabels_, product.ConstVarNames()))
        header << std::setw(WIDTH) << "dPV/d" + name;
    header << std::setw(WIDTH) << "vs Black (bp)" << std::setw(WIDTH) << "Elapsed (ms)";
    const std::string separator(header.str().size(), '-');
    std::cout << '\n' << std::string(70, '=') << "\n  European call Monte Carlo comparison\n"
              << std::string(70, '=') << "\n\n" << header.str() << '\n' << separator << '\n';

    MonteCarloSettings_ settings;
    settings.rsg_ = "sobol";
    settings.smooth_ = 0.25;
    Vector_<SimResults_> raw;
    std::ostringstream execution;
    for (int i = 12; i <= 20; ++i) {
        const int numPaths = 1 << i;
        for (const bool compiled : {false, true}) {
            settings.compiled_ = compiled;
            const auto start = std::chrono::steady_clock::now();
            const auto results = MCSimulation<AAD::Number_>(product, modelData, numPaths, settings);
            const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;

            const double calculated = results.aggregated_ / numPaths;
            std::cout << std::left << std::setw(WIDTH) << (compiled ? "AAD Comp" : "AAD") << std::right << std::setw(WIDTH) << numPaths
                      << std::setw(WIDTH) << ExampleFloat(spot, 6) << std::setw(WIDTH) << ExampleFloat(calculated, 6)
                      << std::setw(WIDTH) << ExampleFloat(benchmark, 6);
            for (const auto& name : results.names_)
                std::cout << std::setw(WIDTH) << ExampleFloat(results[name], 6);
            std::cout << std::setw(WIDTH) << ExampleFloat((calculated - benchmark) / benchmark * 10000, 6)
                      << std::setw(WIDTH) << ExampleFloat(elapsed.count(), 3) << '\n';
            if (compiled)
                Examples::CheckFirstOrder(raw.back(), results, numPaths);
            else
                raw.push_back(results);
            if (i == 12)
                execution << "Raw " << (compiled ? "compiled" : "tree") << " | " << Examples::Execution(results.aad_) << '\n';
        }
    }
    std::cout << separator << "\n\n";
    std::cout << execution.str() << "\nCompiled script, including preparation in both timings\n";
    for (int i = 12; i <= 20; ++i) {
        const int paths = 1 << i;
        const auto result = Examples::CompareFirstOrder("European call", data, modelData, paths, {}, settings);
        Examples::CheckFirstOrder(raw[i - 12], result, paths);
    }
    return 0;
}
