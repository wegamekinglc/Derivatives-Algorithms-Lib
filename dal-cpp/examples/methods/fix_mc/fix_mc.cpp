#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/indice/fixingsnapshot.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/script/settings.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/date.hpp>
#include <dal/time/datetime.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace std;
using namespace Dal;
using namespace Dal::Script;

namespace {
    const Date_ EVAL_DATE(2026, 9, 19);
    const Date_ PAST_FIXING(2026, 9, 11);
    const Date_ FUTURE_FIXING(2026, 10, 19);
    const Date_ MATURITY(2026, 11, 19);

    const String_ INDEX("EQ[STOCK]");

    const double SPOT = 100.0;
    const double VOL = 0.20;
    const double RATE = 0.05;
    const double PAST_VALUE = 95.0;
    const double SNAPSHOT_VALUE = 90.0;
    const double TODAY_VALUE = 99.5;

    const size_t N_PATHS = 1 << 16;

    double Discount(const Date_& payDate) { return std::exp(-RATE * (payDate - EVAL_DATE) / DAYS_PER_YEAR); }
    double Forward(const Date_& fixingDate) { return SPOT * std::exp(RATE * (fixingDate - EVAL_DATE) / DAYS_PER_YEAR); }

    ScriptProductData_ PayFixing(const Date_& fixingDate) {
        return {"", {Cell_(MATURITY)}, {"pay PAYS FIX(" + INDEX + ", " + Date::ToString(fixingDate) + ")"}};
    }

    void StoreFixing(const Date_& fixingDate, double value) {
        FixHistory_ history;
        history.vals_ = {{DateTime_(fixingDate, 0.0), value}};
        XGLOBAL::StoreFixings(INDEX, history, false);
    }

    void Run(const String_& scenario,
             const ScriptProductData_& product,
             const ScriptValuationSettings_& settings,
             const Handle_<MarketFixingSnapshot_>& snapshot,
             double expected,
             Examples::Table_* table) {
        const Handle_<ModelData_> modelData(new BSModelData_("bsmodel", SPOT, VOL, RATE));
        MonteCarloSettings_ simulation;
        simulation.compiled_ = true;
        simulation.secondOrderInputs_ = {"spot"};
        Examples::ScopedClock_ clock;
        const SimResults_ results = MCSimulation<AAD::Number_>(product, modelData, N_PATHS, settings, simulation, snapshot);
        const double ms = clock.ElapsedMs();
        const double price = results.aggregated_ / static_cast<double>(N_PATHS);
        REQUIRE(std::isfinite(price) && std::isfinite(results.SecondOrder("spot")), "fixing scenario must return finite PV and Gamma");
        table->AddRow({scenario.c_str(), Examples::FmtFixed(price, 6), Examples::FmtFixed(expected, 6),
                       Examples::FmtFixed((price - expected) / expected * 1.0e4, 4), Examples::FmtFixed(results["spot"], 6),
                       Examples::FmtFixed(results.SecondOrder("spot"), 6), Examples::FmtMs(ms)});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(EVAL_DATE);

    Examples::Table_ table("Fixing Monte Carlo scenarios (evaluation date " + std::string(Date::ToString(EVAL_DATE).c_str()) + ", " +
                               std::to_string(N_PATHS) + " Sobol paths)",
                           {Examples::LeftCol("Scenario", 44), Examples::RightCol("MC price", 12), Examples::RightCol("Expected", 12),
                            Examples::RightCol("Diff (bps)", 11), Examples::RightCol("Delta", 10), Examples::RightCol("Gamma", 10),
                            Examples::RightCol("Time (ms)", 11)});

    Run("future fixing (simulated model paths)", PayFixing(FUTURE_FIXING), ScriptValuationSettings_(), {}, Forward(FUTURE_FIXING) * Discount(MATURITY),
        &table);

    StoreFixing(PAST_FIXING, PAST_VALUE);
    Run("historical fixing (global fixings store)", PayFixing(PAST_FIXING), ScriptValuationSettings_(), {}, PAST_VALUE * Discount(MATURITY), &table);

    const ScriptProductData_ mixed(
        "", {Cell_(MATURITY)},
        {"pay PAYS 0.5 * (FIX(" + INDEX + ", " + Date::ToString(PAST_FIXING) + ") + FIX(" + INDEX + ", " + Date::ToString(FUTURE_FIXING) + "))"});
    Run("mixed historical + future fixings", mixed, ScriptValuationSettings_(), {}, 0.5 * (PAST_VALUE + Forward(FUTURE_FIXING)) * Discount(MATURITY),
        &table);

    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_({{INDEX, {{DateTime_(PAST_FIXING, 0.0), SNAPSHOT_VALUE}}}}));
    Run("historical fixing (explicit snapshot)", PayFixing(PAST_FIXING), ScriptValuationSettings_(), snapshot, SNAPSHOT_VALUE * Discount(MATURITY),
        &table);

    Run("today fixing, policy = MODEL (simulated)", PayFixing(EVAL_DATE), ScriptValuationSettings_(), {}, SPOT * Discount(MATURITY), &table);

    StoreFixing(EVAL_DATE, TODAY_VALUE);
    ScriptValuationSettings_ requireHistorical;
    requireHistorical.todayFixingPolicy_ = TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
    Run("today fixing, policy = REQUIREHISTORICAL", PayFixing(EVAL_DATE), requireHistorical, {}, TODAY_VALUE * Discount(MATURITY), &table);

    table.Print(std::cout, true);

    const Handle_<ModelData_> model(new BSModelData_("bsmodel", SPOT, VOL, RATE));
    ScriptValuationSettings_ valuation;
    valuation.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_({{INDEX, {{DateTime_(PAST_FIXING, 0.0), PAST_VALUE}}}}));
    Examples::PrintFirstOrderComparisonTable(
        {Examples::MeasureFirstOrder("Future fixing", PayFixing(FUTURE_FIXING), model, N_PATHS),
         Examples::MeasureFirstOrder("Mixed fixings", mixed, model, N_PATHS, valuation)});
    return 0;
}
