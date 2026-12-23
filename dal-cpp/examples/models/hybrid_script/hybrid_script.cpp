#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/platform/platform.hpp>

#include <dal/model/hybriddata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/script/settings.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

int main() {
    using namespace Dal;
    RegisterAll_::Init();
    const auto restore = XGLOBAL::SetEvaluationDateInScope(Date_(2026, 9, 27));
    HybridSettings_ settings;
    settings.domesticCurrency_ = "USD";
    settings.components_ = {Handle_<HybridComponentData_>(new HybridBSEquityData_("A", "EQ[A]", "USD", "FA", 100.0, 0.20, 0.0)),
                            Handle_<HybridComponentData_>(new HybridBSEquityData_("B", "EQ[B]", "USD", "FB", 120.0, 0.30, 0.0)),
                            Handle_<HybridComponentData_>(new HybridDeterministicRateData_("RATE", "USD", 0.0))};
    Matrix_<> correlations(2, 2, 0.35);
    correlations(0, 0) = correlations(1, 1) = 1.0;
    settings.correlation_ = Handle_<HybridCorrelationData_>(new HybridConstantCorrelationData_("joint", {"FA", "FB"}, correlations));
    const Handle_<ModelData_> model(new HybridModelData_("two-equity", settings));
    const Script::ScriptProductData_ product("cross", {Cell_(Date_(2027, 9, 27))}, {"pay PAYS FIX(EQ[A]) * FIX(EQ[B])"});

    Script::MonteCarloSettings_ firstSim;
    firstSim.useBb_ = true;
    firstSim.enableAad_ = true;
    firstSim.compiled_ = true;
    constexpr size_t PATHS = 16384;

    const auto crossFirst = Examples::MeasureFirstOrder("Hybrid cross-moment", product, model, PATHS, {}, firstSim);

    auto secondSim = firstSim;
    secondSim.secondOrderInputs_ = {"spot:EQ[A]", "spot:EQ[B]", "vol:EQ[A]"};
    const auto [result, cross2ndMs] =
        Examples::TimedMedian([&] { return Script::MCSimulation<AAD::Number_>(product, model, PATHS, {}, secondSim); }, 1, 3);

    auto termSettings = settings;
    const double middleTime = (Date_(2027, 3, 27) - Date_(2026, 9, 27)) / DAYS_PER_YEAR;
    termSettings.components_[2] =
        Handle_<HybridComponentData_>(new HybridLogDfRateData_("RATE_CURVE", "USD", {0.0, middleTime, 1.0}, {0.0, -0.015, -0.06}));
    const Handle_<ModelData_> termModel(new HybridModelData_("two-equity-term-rate", termSettings));
    const Script::ScriptProductData_ termProduct("term-rate", {Cell_(Date_(2027, 9, 27))}, {"pay PAYS FIX(EQ[A]) + 25"});
    const auto termFirst = Examples::MeasureFirstOrder("Hybrid term-rate", termProduct, termModel, PATHS, {}, firstSim);
    const auto [termResult, term2ndMs] =
        Examples::TimedMedian([&] { return Script::MCSimulation<AAD::Number_>(termProduct, termModel, PATHS, {}, secondSim); }, 1, 3);

    const Vector_<Cell_> exerciseDates = {Cell_(Date_(2027, 3, 27)), Cell_(Date_(2027, 9, 27))};
    const Vector_<String_> exerciseEvents = {"a = FIX(EQ[A])\nb = FIX(EQ[B])\nEXERCISE MAX(a - b + 60, 0)", "EXERCISE MAX(b - a + 60, 0)"};
    Script::ScriptProductSettings_ exerciseSettings;
    exerciseSettings.regressionFeatures_ = {"VAR[a]"};
    const Script::ScriptProductData_ oneState("one-state-bermudan", exerciseDates, exerciseEvents, exerciseSettings);
    exerciseSettings.regressionFeatures_ = {"VAR[a]", "VAR[b]"};
    const Script::ScriptProductData_ bermudan("two-state-bermudan", exerciseDates, exerciseEvents, exerciseSettings);
    firstSim.lsmcTrainingPaths_ = 8192;
    firstSim.lsmcValidationPaths_ = 2048;
    auto hardSimulation = firstSim;
    hardSimulation.enableAad_ = false;
    constexpr size_t EXERCISE_PATHS = 32768;
    const auto [oneStateRes, oneStateMs] =
        Examples::TimedMedian([&] { return Script::MCSimulation<double>(oneState, model, EXERCISE_PATHS, {}, hardSimulation); }, 1, 3);
    const double oneStatePv = oneStateRes.aggregated_ / EXERCISE_PATHS;
    const auto exerciseFirst = Examples::MeasureFirstOrder("2-state Bermudan LSMC", bermudan, model, EXERCISE_PATHS, {}, firstSim);
    const auto& exercise = exerciseFirst.result_;

    const double time = (Date_(2027, 3, 27) - Date_(2026, 9, 27)) / 365.0;
    const double width = std::sqrt(0.20 * 0.20 + 0.30 * 0.30 - 2.0 * 0.35 * 0.20 * 0.30) * std::sqrt(time);
    const double d1 = (std::log(120.0 / 100.0) + 0.5 * width * width) / width;
    const auto cdf = [](double value) { return 0.5 * std::erfc(-value / std::sqrt(2.0)); };
    const double reference = 60.0 + 100.0 - 120.0 + 2.0 * (120.0 * cdf(d1) - 100.0 * cdf(d1 - width));

    Examples::Table_ table("Hybrid model scripted valuation and risk",
                           {Examples::LeftCol("Contract", 24), Examples::RightCol("PV", 12), Examples::RightCol("d_spot:EQ[A]", 13),
                            Examples::RightCol("d_spot:EQ[B]", 13), Examples::RightCol("Extra / Curvature", 24)});
    table.AddRow({"Cross-moment (16k)", Examples::FmtFixed(result.aggregated_ / PATHS, 4), Examples::FmtFixed(result["spot:EQ[A]"], 4),
                  Examples::FmtFixed(result["spot:EQ[B]"], 4),
                  "G_A=" + Examples::FmtFixed(result.SecondOrder("spot:EQ[A]"), 4) +
                      " V_A=" + Examples::FmtFixed(result.SecondOrder("vol:EQ[A]"), 4)});
    table.AddRow({"Term-rate (16k)", Examples::FmtFixed(termResult.aggregated_ / PATHS, 4), Examples::FmtFixed(termResult["spot:EQ[A]"], 4), "-",
                  "d_logdf=" + Examples::FmtFixed(termResult["logdf:USD:2"], 4)});
    table.AddRow({"1-state Bermudan (32k)", Examples::FmtFixed(oneStatePv, 4), "-", "-", "ref=" + Examples::FmtFixed(reference, 4)});
    table.AddRow({"2-state Bermudan (32k)", Examples::FmtFixed(exercise.aggregated_ / EXERCISE_PATHS, 4),
                  Examples::FmtFixed(exercise["spot:EQ[A]"], 4), Examples::FmtFixed(exercise["spot:EQ[B]"], 4),
                  "ref=" + Examples::FmtFixed(reference, 4)});
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({crossFirst, termFirst, exerciseFirst});
    Examples::PrintPerformanceTable({{"Cross-moment 2nd-order", Examples::EngineLabel(result.aad_), std::to_string(PATHS) + " paths", cross2ndMs, "median of 3"},
                                     {"Term-rate 2nd-order", Examples::EngineLabel(termResult.aad_), std::to_string(PATHS) + " paths", term2ndMs, "median of 3"},
                                     {"1-state LSMC double", "scalar", std::to_string(EXERCISE_PATHS) + " paths", oneStateMs, "median of 3"}});
    return 0;
}
