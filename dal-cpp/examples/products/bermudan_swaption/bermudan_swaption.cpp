#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/model/gsrdata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/time/date.hpp>

#include "../../floatformat.hpp"

namespace {
    using namespace Dal;
    using namespace Dal::Script;

    const Date_ TODAY(2026, 9, 28);
    const Date_ FIRST_EXERCISE(2027, 9, 28);
    const Date_ SECOND_EXERCISE(2028, 9, 28);
    const Date_ SWAP_MATURITY(2029, 9, 28);
    constexpr double STRIKE = 0.03;
    constexpr double OIS_RATE = 0.02;
    constexpr double FORWARD_RATE = 0.03;
    constexpr double GSR_VOLATILITY = 0.01;
    constexpr int PATHS = 32768;
    constexpr double SMOOTHING = 1e-4;

    Handle_<ModelData_> MakeModel() {
        const Date_ horizon(2034, 9, 28);
        const double years = (horizon - TODAY) / DAYS_PER_YEAR;
        Matrix_<> projection(1, 2, 0.0);
        projection(0, 1) = -FORWARD_RATE * years;
        const Handle_<GSRCurveData_> curve(
            new GSRCurveData_("USD curves", TODAY, "USD", {TODAY, horizon}, {0.0, -OIS_RATE * years}, {"3M"}, projection));
        const Handle_<GSRVolData_> volatility(new GSRVolData_("GSR volatility", {TODAY}, {GSR_VOLATILITY}, {TODAY}, {1.0}));
        return Handle_<ModelData_>(new GSRModelData_("USD GSR", curve, volatility));
    }

    String_ PayerSwap(const Date_& start) { return "SWAP USD " + Date::ToString(start) + " " + Date::ToString(SWAP_MATURITY) + " PAYER N K"; }

    ScriptProductData_ MakeSwaption(bool bermudan) {
        Vector_<Cell_> dates{Cell_("N"), Cell_("K"), Cell_("STREAM Swap2Y")};
        Vector_<String_> events{"1.0", String_(ExampleFloat(STRIKE, 6)), PayerSwap(FIRST_EXERCISE)};
        if (bermudan) {
            dates.push_back(Cell_("STREAM Swap1Y"));
            events.push_back(PayerSwap(SECOND_EXERCISE));
        }
        dates.push_back(Cell_(FIRST_EXERCISE));
        events.push_back("EXERCISE INTO Swap2Y");
        if (bermudan) {
            dates.push_back(Cell_(SECOND_EXERCISE));
            events.push_back("EXERCISE INTO Swap1Y");
        }
        return {bermudan ? "Bermudan swaption" : "European swaption", dates, events};
    }

    double ShowPrice(const char* name,
                     const String_& exerciseDates,
                     const ScriptProductData_& product,
                     const Handle_<ModelData_>& model,
                     const ScriptValuationSettings_& valuation,
                     const MonteCarloSettings_& simulation) {
        const double pv = MCSimulation<double>(product, model, PATHS, valuation, simulation).aggregated_ / PATHS;
        const String_ volatilityAxis = "g:" + Date::ToString(TODAY);
        auto aadSimulation = simulation;
        aadSimulation.secondOrderInputs_ = {"K", volatilityAxis};
        const auto aad = MCSimulation<AAD::Number_>(product, model, PATHS, valuation, aadSimulation);
        const double aadPv = aad.aggregated_ / PATHS;
        const double strikeRisk = aad["K"];
        const double strikeCurvature = aad.SecondOrder("K");
        const double volatilityRisk = aad[volatilityAxis];
        const double volatilityCurvature = aad.SecondOrder(volatilityAxis);
        REQUIRE(std::isfinite(pv) && pv > 0.0, "Expected a positive swaption PV");
        REQUIRE(std::abs(aadPv - pv) < 1e-4, "Smoothed AAD PV differs from the hard-exercise PV by more than one basis point of notional");
        REQUIRE(std::isfinite(strikeRisk) && strikeRisk < 0.0, "Payer swaption PV must decrease with strike in this scenario");
        REQUIRE(std::abs(strikeCurvature) < 1e-12, "Linear fixed coupons imply zero strike curvature with these frozen regressions");
        REQUIRE(std::isfinite(volatilityRisk) && std::isfinite(volatilityCurvature), "Expected finite GSR volatility sensitivities");
        std::cout << std::left << std::setw(14) << name << std::setw(28) << exerciseDates.c_str() << std::right << std::setw(16)
                  << ExampleFloat(pv, 8) << std::setw(16) << ExampleFloat(aadPv, 8) << std::setw(15) << ExampleFloat(strikeRisk, 6) << std::setw(15)
                  << ExampleFloat(strikeCurvature, 6) << std::setw(15) << ExampleFloat(volatilityRisk, 6) << std::setw(15)
                  << ExampleFloat(volatilityCurvature, 6) << '\n';
        return pv;
    }
} // namespace

int main() {
    using namespace Dal;
    using namespace Dal::Script;
    RegisterAll_::Init();
    const auto model = MakeModel();
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    MonteCarloSettings_ simulation;
    simulation.lsmcTrainingPaths_ = PATHS;
    simulation.smooth_ = SMOOTHING;

    std::cout << "\nPhysically settled USD payer swaptions under one-factor GSR\n"
              << "Valuation " << Date::ToString(TODAY) << ", swap maturity " << Date::ToString(SWAP_MATURITY) << ", strike "
              << ExampleFloat(100.0 * STRIKE) << "%\n"
              << "Flat USD OIS " << ExampleFloat(100.0 * OIS_RATE) << "%, flat 3M projection " << ExampleFloat(100.0 * FORWARD_RATE)
              << "%, GSR g=" << ExampleFloat(GSR_VOLATILITY) << ", H=1\n"
              << PATHS << " Sobol training paths and " << PATHS << " pricing paths per contract. PVs per unit notional.\n"
              << "AAD uses the same paths, frozen regressions and exercise smoothing of " << ExampleFloat(SMOOTHING)
              << ". Strike K and model volatility g are in decimal units.\n\n"
              << std::left << std::setw(14) << "Exercise" << std::setw(28) << "Exercise dates" << std::right << std::setw(16) << "Hard PV"
              << std::setw(16) << "AAD PV" << std::setw(15) << "AAD dPV/dK" << std::setw(15) << "AAD d2PV/dK2" << std::setw(15) << "AAD dPV/dg"
              << std::setw(15) << "AAD d2PV/dg2" << '\n'
              << std::string(134, '-') << '\n';
    const auto firstDate = Date::ToString(FIRST_EXERCISE);
    const auto bothDates = firstDate + ", " + Date::ToString(SECOND_EXERCISE);
    const double european = ShowPrice("European", firstDate, MakeSwaption(false), model, valuation, simulation);
    const double bermudan = ShowPrice("Bermudan", bothDates, MakeSwaption(true), model, valuation, simulation);
    REQUIRE(bermudan > european, "Expected a positive premium for the additional exercise date in this scenario");
    std::cout << "Bermudan minus European PV   " << ExampleFloat(bermudan - european, 8) << '\n';
}
