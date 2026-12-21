#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/schedules.hpp>

#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

int main() {
    RegisterAll_::Init(1);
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
    const auto plain = MCSimulation<double>(product, model, PATHS);
    MonteCarloSettings_ settings;
    settings.smooth_ = 0.001;
    Examples::CompareFirstOrder("Snowball", product, model, PATHS, {}, settings);
    settings.secondOrderInputs_ = {"spot", "vol", "KI"};
    const auto risk = MCSimulation<AAD::Number_>(product, model, PATHS, {}, settings);
    const double pv = risk.aggregated_ / static_cast<double>(PATHS);
    REQUIRE(std::isfinite(pv) && std::isfinite(risk.SecondOrder("spot")) && std::isfinite(risk.SecondOrder("vol")) &&
                std::isfinite(risk.SecondOrder("KI")),
            "snowball second-order result must be finite");
    std::cout << "\nSnowball: ordinary MC pricing with Gamma, Volga and KI curvature\n"
              << std::fixed << std::setprecision(8) << "PV=" << pv << ", plain PV=" << plain.aggregated_ / static_cast<double>(PATHS)
              << "\nDelta=" << risk["spot"] << ", Vega=" << risk["vol"] << "\nGamma=" << risk.SecondOrder("spot")
              << ", Volga=" << risk.SecondOrder("vol") << ", d2_KI=" << risk.SecondOrder("KI") << '\n';
    return 0;
}
