#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/time/date.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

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

    struct AmcFirstOrder_ {
        std::string label_;
        double pv_ = 0.0;
        double maxDiff_ = 0.0;
        double aadetMs_ = 0.0;
        double jitMs_ = 0.0;
    };

    double ShowPrice(const char* name,
                     const String_& exerciseDates,
                     const ScriptProductData_& product,
                     const Handle_<ModelData_>& model,
                     const ScriptValuationSettings_& valuation,
                     const MonteCarloSettings_& simulation,
                     Examples::Table_* table,
                     std::vector<AmcFirstOrder_>* comparisons,
                     std::vector<Examples::PerfRow_>* perf) {
        const auto [plainRes, plainMs] =
            Examples::TimedMedian([&] { return MCSimulation<double>(product, model, PATHS, valuation, simulation); }, 1, 3);
        const double pv = plainRes.aggregated_ / PATHS;

        auto aadetSim = simulation;
        aadetSim.aadEngine_ = "AADET";
        auto jitSim = simulation;
        jitSim.aadEngine_ = "JIT";
        const auto [ref1st, aadetMs] = Examples::TimedMedian([&] { return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, aadetSim); }, 1, 3);
        const auto [jit1st, jitMs] = Examples::TimedMedian([&] { return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, jitSim); }, 1, 3);
        const double maxDiff = Examples::CheckFirstOrder(ref1st, jit1st, PATHS);
        comparisons->push_back({name, jit1st.aggregated_ / PATHS, maxDiff, aadetMs, jitMs});

        const String_ volatilityAxis = "g:" + Date::ToString(TODAY);
        auto aadSimulation = simulation;
        aadSimulation.secondOrderInputs_ = {"K", volatilityAxis};
        const auto [aad, aadMs] =
            Examples::TimedMedian([&] { return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, aadSimulation); }, 1, 3);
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

        table->AddRow({name, exerciseDates.c_str(), ExampleFloat(pv, 8), ExampleFloat(aadPv, 8), ExampleFloat(strikeRisk, 6),
                       ExampleFloat(strikeCurvature, 6), ExampleFloat(volatilityRisk, 6), ExampleFloat(volatilityCurvature, 6),
                       Examples::FmtMs(aadMs)});
        perf->push_back({std::string(name) + " (plain double)", "PhysicalAMC", std::to_string(PATHS) + " paths", plainMs, "median of 3"});
        perf->push_back({std::string(name) + " (1st-order AAD)", AAD::CurrentEngine().c_str(), std::to_string(PATHS) + " paths", jitMs,
                         "PhysicalAMC (" + Examples::FmtSpeedup(aadetMs / jitMs) + " vs AADET)"});
        perf->push_back({std::string(name) + " (2nd-order AAD)", Examples::EngineLabel(aad.aad_), std::to_string(PATHS) + " paths", aadMs,
                         "median of 3 (K, g curvature)"});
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
    simulation.compiled_ = true;
    simulation.lsmcTrainingPaths_ = PATHS;
    simulation.smooth_ = SMOOTHING;

    std::cout << "\nValuation " << Date::ToString(TODAY) << ", swap maturity " << Date::ToString(SWAP_MATURITY) << ", strike "
              << ExampleFloat(100.0 * STRIKE) << "%, flat OIS " << ExampleFloat(100.0 * OIS_RATE) << "%, 3M projection "
              << ExampleFloat(100.0 * FORWARD_RATE) << "%, GSR g=" << ExampleFloat(GSR_VOLATILITY) << ", H=1\n";

    Examples::Table_ table("Physically settled USD payer swaptions under one-factor GSR (" + std::to_string(PATHS) + " Sobol paths)",
                           {Examples::LeftCol("Exercise", 12), Examples::LeftCol("Exercise dates", 24), Examples::RightCol("Hard PV", 13),
                            Examples::RightCol("AAD PV", 13), Examples::RightCol("AAD dPV/dK", 12), Examples::RightCol("d2PV/dK2", 10),
                            Examples::RightCol("AAD dPV/dg", 12), Examples::RightCol("d2PV/dg2", 12), Examples::RightCol("2nd-ord (ms)", 12)});
    std::vector<AmcFirstOrder_> comparisons;
    std::vector<Examples::PerfRow_> perf;
    const auto firstDate = Date::ToString(FIRST_EXERCISE);
    const auto bothDates = firstDate + ", " + Date::ToString(SECOND_EXERCISE);
    const double european = ShowPrice("European", firstDate, MakeSwaption(false), model, valuation, simulation, &table, &comparisons, &perf);
    const double bermudan = ShowPrice("Bermudan", bothDates, MakeSwaption(true), model, valuation, simulation, &table, &comparisons, &perf);
    REQUIRE(bermudan > european, "Expected a positive premium for the additional exercise date in this scenario");
    table.AddDivider();
    table.AddRow({"Premium", "Bermudan - European", ExampleFloat(bermudan - european, 8), "-", "-", "-", "-", "-", "-"});
    table.Print(std::cout, true);

    Examples::Table_ cmp("PhysicalAMC first-order AAD performance (JIT vs AADET)",
                         {Examples::LeftCol("Contract", 14), Examples::RightCol("Paths", 8), Examples::RightCol("PV", 14),
                          Examples::RightCol("Max diff", 11), Examples::RightCol("AADET (ms)", 11), Examples::RightCol("JIT (ms)", 11),
                          Examples::RightCol("AADET/JIT", 10)});
    for (const auto& c : comparisons)
        cmp.AddRow({c.label_, std::to_string(PATHS), ExampleFloat(c.pv_, 8), Examples::FmtSci(c.maxDiff_, 2), Examples::FmtMs(c.aadetMs_),
                    Examples::FmtMs(c.jitMs_), Examples::FmtSpeedup(c.aadetMs_ / c.jitMs_)});
    cmp.Print();
    Examples::PrintPerformanceTable(perf);
    return 0;
}
