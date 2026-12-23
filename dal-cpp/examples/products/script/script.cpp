//
// Created by wegam on 2023/6/17.
//

#include <iostream>
#include <sstream>
#include <string>

#include <dal/platform/initall.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/event.hpp>
#include <dal/storage/globals.hpp>

#include "../../exampletable.hpp"

using namespace std;
using namespace Dal;
using namespace Dal::Script;

namespace {
    String_ DebugScriptProduct(const ScriptProduct_& product) {
        std::ostringstream out;
        product.Debug(out);
        String_ rtn(out.str());
        REQUIRE2(rtn.size() != 0, "empty script product description", ScriptError_);
        return rtn;
    }
} // namespace

int main() {
    Dal::RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

    Vector_<Cell_> eventDates;
    Vector_<String_> events;
    eventDates.emplace_back("BARRIER");
    events.emplace_back("150.00");
    eventDates.emplace_back("STRIKE");
    events.emplace_back("120.00");
    eventDates.emplace_back(Date_(2022, 9, 25));
    events.emplace_back("alive = 1");
    eventDates.emplace_back("START: 2022-09-25\nEND: 2025-09-25\nFREQ: 1W");
    events.emplace_back("IF spot() > BARRIER:0.1 THEN alive = 0 END");
    eventDates.emplace_back(Date_(2025, 9, 25));
    events.emplace_back("IF spot() > BARRIER:0.1 THEN alive = 0 END uoc pays alive * MAX(spot() - STRIKE, 0.0)");

    Examples::ScopedClock_ clock;
    ScriptProduct_ product(eventDates, events);
    const String_ debugText = DebugScriptProduct(product);
    const double parseMs = clock.ElapsedMs();
    std::cout << debugText << '\n';

    ScriptProduct_ basket({Cell_("STRIKES"), Cell_("WEIGHTS"), Cell_(Date_(2022, 12, 25))},
                          {"[80, 100, 120]", "[0.2, 0.3, 0.5]", "FOR(i, 0, 3) pay PAYS WEIGHTS[i] * MAX(SPOT() - STRIKES[i], 0) END"});
    basket.PreProcess(false, false);
    AAD::Scenario_<double> path(1);
    path[0].spot_ = 130.0;
    path[0].numeraire_ = 1.0;
    auto evaluator = basket.BuildEvaluator<double>();
    constexpr int REPS = 10000;
    double payoff = 0.0;
    const double evalMs = Examples::MeasureMedianMs(
        [&] {
            for (int i = 0; i < REPS; ++i) {
                basket.Evaluate(path, evaluator);
                payoff = evaluator.VarVals()[basket.PayOffIdx()];
            }
        },
        1, 3);
    REQUIRE(std::abs(payoff - 24.0) < 1e-12, "Unexpected basket script payoff");

    Examples::Table_ table("Script product evaluation summary",
                           {Examples::LeftCol("Product", 24), Examples::RightCol("Spot", 10), Examples::RightCol("Payoff", 12),
                            Examples::RightCol("Expected", 12)});
    table.AddRow({"FOR-loop call basket", "130.00", Examples::FmtFixed(payoff, 6), "24.000000"});
    table.Print(std::cout, true);

    Examples::PrintPerformanceTable({{"Parse + S-expression dump", "parser", "158 weekly events", parseMs, ""},
                                     {"Compiled script evaluate", "bytecode", std::to_string(REPS) + " paths", evalMs, "median of 3"}});
    return 0;
}
