//
// Created by wegam on 2020/12/21.
//

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../exampletable.hpp"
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

    const double discounts = std::exp(-rate * t);
    const double fwd = std::exp((rate - div) * t) * spot;
    const double volStd = std::sqrt(t) * vol;
    const double benchmark = discounts * Distribution::BlackOpt(fwd, volStd, strike, OptionType_::Value_::CALL);

    const Handle_<ModelData_> modelData(new BSModelData_("bsmodel", spot, vol, rate, div));
    const ScriptProductData_ data("call", eventDates, events);

    MonteCarloSettings_ settings;
    settings.rsg_ = "sobol";
    settings.smooth_ = 0.25;
    settings.compiled_ = true;

    Examples::Table_ greeksTable("European call Monte Carlo whole-path JIT convergence",
                                 {Examples::RightCol("Paths", 9), Examples::RightCol("MC PV", 11), Examples::RightCol("Black PV", 11),
                                  Examples::RightCol("vs Black (bp)", 13), Examples::RightCol("dPV/dspot", 11), Examples::RightCol("dPV/dvol", 11),
                                  Examples::RightCol("dPV/drate", 11), Examples::RightCol("dPV/ddiv", 11), Examples::RightCol("dPV/dSTRIKE", 11),
                                  Examples::RightCol("JIT (ms)", 10), Examples::RightCol("M paths/s", 10)});

    std::vector<Examples::FirstOrderComparison_> comparisons;
    for (int i = 12; i <= 20; ++i) {
        const size_t paths = size_t{1} << i;
        const auto row = Examples::MeasureFirstOrder("European call", data, modelData, paths, {}, settings);
        const auto& r = row.result_;
        const double mPathsPerSec = row.jitMs_ > 0.0 ? (static_cast<double>(paths) / 1e6) / (row.jitMs_ / 1000.0) : 0.0;
        greeksTable.AddRow({std::to_string(paths), ExampleFloat(row.pv_, 6), ExampleFloat(benchmark, 6),
                            ExampleFloat((row.pv_ - benchmark) / benchmark * 10000.0, 4), ExampleFloat(r["spot"], 6), ExampleFloat(r["vol"], 6),
                            ExampleFloat(r["rate"], 6), ExampleFloat(r["div"], 6), ExampleFloat(r["STRIKE"], 6), Examples::FmtMs(row.jitMs_),
                            ExampleFloat(mPathsPerSec, 2)});
        comparisons.push_back(row);
    }

    // Also verify parity against the legacy raw ScriptProduct_ API at 65536 paths.
    ScriptProduct_ rawProduct(eventDates, events, "call");
    rawProduct.PreProcess(true, true);
    Examples::ScopedClock_ clock;
    settings.compiled_ = false;
    const auto rawTree = MCSimulation<AAD::Number_>(rawProduct, modelData, 65536, settings);
    const double rawTreeMs = clock.ElapsedMs();
    clock.Reset();
    settings.compiled_ = true;
    const auto rawCompiled = MCSimulation<AAD::Number_>(rawProduct, modelData, 65536, settings);
    const double rawCompiledMs = clock.ElapsedMs();
    Examples::CheckFirstOrder(rawTree, rawCompiled, 65536);
    Examples::CheckFirstOrder(rawCompiled, comparisons[4].result_, 65536);

    greeksTable.Print(std::cout, true);
    Examples::PrintFirstOrderComparisonTable(comparisons, "Whole-path JIT vs AADET scaling (ScriptProductData_, median of 4)");
    Examples::PrintPerformanceTable(
        {{"Legacy raw tree API", rawTree.aad_.engine_.c_str(), "65536 paths", rawTreeMs, Examples::Execution(rawTree.aad_)},
         {"Legacy raw compiled API", rawCompiled.aad_.engine_.c_str(), "65536 paths", rawCompiledMs, Examples::Execution(rawCompiled.aad_)},
         {"Optimal ScriptProductData_ JIT", comparisons[4].result_.aad_.engine_.c_str(), "65536 paths", comparisons[4].jitMs_,
          Examples::Execution(comparisons[4].result_.aad_) + "; " + Examples::FmtSpeedup(rawTreeMs / comparisons[4].jitMs_) + " vs raw tree"}},
        "API path comparison at 65536 paths");
    return 0;
}
