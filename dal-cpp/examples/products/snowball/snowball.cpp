#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/schedules.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

int main() {
    RegisterAll_::Init();
    const Date_ today(2023, 3, 1);
    const Date_ maturity(2025, 3, 1);
    Global::Dates_::SetEvaluationDate(today);
    constexpr double spot = 1.0, vol = 0.15, rate = 0.0, div = 0.0, knockOut = 1.0, knockIn = 0.88, coupon = 0.069;
    const String_ dcf = "DCF(ACT365F, " + Date::ToString(today) + ", PeriodEnd)";
    const ScriptProductData_ product(
        "snowball", {Cell_("KI"), Cell_("KO"), Cell_("STRIKE"), Cell_("COUPON"), Cell_(today),
                     Cell_("START: 2023-06-01 END: 2025-02-01 FREQ: 1M"), Cell_(maturity)},
        {ToString(knockIn), ToString(knockOut), ToString(spot), ToString(coupon), "alive = 1 is_ki = 0",
         "if spot() < KI:0.001 then is_ki = 1 end\n"
         "if spot() > KO:0.001 then pay PAYS alive * COUPON * " + dcf + " alive = 0 end",
         "if spot() < KI:0.001 then is_ki = 1 end\n"
         "if spot() > KO:0.001 then pay PAYS alive * COUPON * DCF(ACT365F, 2023-03-01, 2025-03-01) alive = 0 end\n"
         "pay PAYS alive * is_ki * (spot() - STRIKE) + alive * (1.0 - is_ki) * COUPON * DCF(ACT365F, 2023-03-01, 2025-03-01)"});
    const Handle_<ModelData_> model(new BSModelData_("bs", spot, vol, rate, div));
    constexpr size_t PATHS = size_t{1} << 16;

    const auto [plain, plainMs] = Examples::TimedMedian([&] { return MCSimulation<double>(product, model, PATHS); }, 1, 3);
    MonteCarloSettings_ settings;
    settings.compiled_ = true;
    settings.smooth_ = 0.001;
    const auto firstOrder = Examples::MeasureFirstOrder("Snowball", product, model, PATHS, {}, settings);
    settings.secondOrderInputs_ = {"spot", "vol", "KI"};
    const auto [risk, secondOrderMs] = Examples::TimedMedian([&] { return MCSimulation<AAD::Number_>(product, model, PATHS, {}, settings); }, 1, 3);

    const double pv = risk.aggregated_ / static_cast<double>(PATHS);
    const double plainPv = plain.aggregated_ / static_cast<double>(PATHS);
    REQUIRE(std::isfinite(pv) && std::isfinite(risk.SecondOrder("spot")) && std::isfinite(risk.SecondOrder("vol")) &&
                std::isfinite(risk.SecondOrder("KI")),
            "snowball second-order result must be finite");

    Examples::Table_ table("Snowball autocallable: MC pricing, Greeks and selected curvature (" + std::to_string(PATHS) + " Sobol paths)",
                           {Examples::LeftCol("Measure", 26), Examples::RightCol("Value", 18)});
    table.AddRow({"Plain MC PV", ExampleFloat(plainPv, 8)});
    table.AddRow({"AAD MC PV (smoothed)", ExampleFloat(pv, 8)});
    table.AddRow({"Delta (dPV/dspot)", ExampleFloat(risk["spot"], 8)});
    table.AddRow({"Vega (dPV/dvol)", ExampleFloat(risk["vol"], 8)});
    table.AddRow({"Gamma (d2PV/dspot2)", ExampleFloat(risk.SecondOrder("spot"), 8)});
    table.AddRow({"Volga (d2PV/dvol2)", ExampleFloat(risk.SecondOrder("vol"), 8)});
    table.AddRow({"KI curvature (d2PV/dKI2)", ExampleFloat(risk.SecondOrder("KI"), 8)});
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({firstOrder});
    Examples::PrintPerformanceTable({{"MC plain double", "scalar", std::to_string(PATHS) + " paths", plainMs, "median of 3"},
                                     {"MC 1st-order AAD", firstOrder.result_.aad_.engine_.c_str(), std::to_string(PATHS) + " paths",
                                      firstOrder.jitMs_, Examples::Execution(firstOrder.result_.aad_)},
                                     {"MC 2nd-order AAD", Examples::EngineLabel(risk.aad_), std::to_string(PATHS) + " paths", secondOrderMs,
                                      "median of 3 (spot, vol, KI)"}});
    return 0;
}
