//
// Created by wegam on 2020/12/21.
//

#include <iostream>
#include <string>
#include <dal/time/dateincrement.hpp>
#include <dal/script/event.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/storage/globals.hpp>
#include <dal/utilities/timer.hpp>
#include <dal/script/simulation.hpp>
#include <dal/math/distribution/black.hpp>
#include <iomanip>


using namespace std;
using namespace Dal;
using namespace Dal::Script;
using Dal::AAD::Model_;
using Dal::AAD::BlackScholes_;


namespace {
    Vector_<String_> SecondOrderInputs(bool compiled) {
        if (!compiled)
            return {};
        return {"spot", "vol"};
    }
} // namespace

int main() {
    RegisterAll_::Init();

    Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));
    Timer_ timer;

    using Real_ = Number_;

    const double spot = 100.0;
    const double vol = 0.15;
    const double rate = 0.05;
    const double div = 0.03;
    const double strike = 120.0;
    const String_ rsg = "sobol";
    const Date_ maturity(2025, 9, 24);
    const double t = (maturity - Global::Dates_::EvaluationDate()) / 365.0;

    timer.Reset();

    Vector_<Cell_> eventDates(1, Cell_("STRIKE"));
    Vector_<String_> events(1, ToString(strike));
    eventDates.push_back(Cell_(maturity));
    events.push_back("call pays MAX(spot() - STRIKE, 0.0)");

    Vector_<int> widths = {14, 20, 14, 14, 14, 14, 14, 14, 14, 14};
    double discounts = std::exp(-rate * t);
    double fwd = std::exp((rate - div) * t) * spot;
    double volStd = std::sqrt(t) * vol;
    const auto benchmark = discounts * Distribution::BlackOpt(fwd, volStd, strike, OptionType_::Value_::CALL);

    Handle_<ModelData_> modelData(new BSModelData_("bsmodel", spot, vol, rate, div));
    ScriptProduct_ product(eventDates, events, "call");
    product.PreProcess(true, true);
    const int tableWidth = 132 + 14 * static_cast<int>(modelData->parameterLabels_.size() + product.ConstVarNames().size());
    std::cout << '\n' << std::string(70, '=') << "\n  European call Monte Carlo comparison\n"
              << std::string(70, '=') << "\n\n";
    std::cout << std::setw(widths[0]) << std::left << "Method"
              << std::setw(widths[1]) << std::right << "# of pathes"
              << std::setw(widths[2]) << std::right << "spot"
              << std::setw(widths[3]) << std::right << "price"
              << std::setw(widths[4]) << std::right << "benchmark";

    for (const auto& s: modelData->parameterLabels_)
        std::cout << std::setw(widths[5]) << std::right << s;

    for (const auto& s: product.ConstVarNames())
        std::cout << std::setw(widths[5]) << std::right << s;
    std::cout << std::setw(widths[5]) << std::right << "gamma" << std::setw(widths[5]) << std::right << "volga";
    std::cout << std::setw(widths[6]) << std::right << "Diff (bps)"
              << std::setw(widths[7]) << std::right << "Elapsed (ms)"
              << std::endl;
    std::cout << std::string(tableWidth, '-') << '\n';

    for (int i = 12; i <= 20; ++i) {
        int numPaths = std::pow(2, i);
        for (int compiledFlag = 0; compiledFlag < 2; ++compiledFlag) {
            const bool compiled = compiledFlag != 0;
            timer.Reset();
            MonteCarloSettings_ settings;
            settings.rsg_ = rsg;
            settings.compiled_ = compiled;
            settings.smooth_ = 0.25;
            settings.secondOrderInputs_ = SecondOrderInputs(compiled);
            SimResults_ results = MCSimulation<Real_>(product, modelData, numPaths, settings);

            auto calculated = results.aggregated_ / static_cast<double>(numPaths);
            std::cout << std::setw(widths[0]) << std::left << (compiled ? "AAD Comp" : "AAD")
                      << std::setw(widths[1]) << std::right << numPaths
                      << std::fixed
                      << std::setprecision(6)
                      << std::setw(widths[2]) << std::right << spot
                      << std::setw(widths[3]) << std::right << calculated
                      << std::setw(widths[4]) << std::right << benchmark;
            for (const auto& s: results.names_)
                std::cout << std::setw(widths[5]) << std::right << results[s];
            if (compiled)
                std::cout << std::setw(widths[5]) << std::right << results.SecondOrder("spot") << std::setw(widths[5]) << std::right
                          << results.SecondOrder("vol");
            else
                std::cout << std::setw(widths[5]) << std::right << "-" << std::setw(widths[5]) << std::right << "-";
            std::cout << std::setw(widths[6]) << std::right << (calculated - benchmark) / benchmark * 10000
                      << std::setw(widths[7]) << std::right << int(timer.Elapsed<milliseconds>())
                      << std::endl;
        }
    }
    std::cout << std::string(tableWidth, '-') << "\n\n";
    return 0;
}
