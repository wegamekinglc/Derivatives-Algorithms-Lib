#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

namespace {
    size_t TapeHighWater(const AAD::ProfilingData_& data) {
        size_t result = data.highWater_.capacityBytes_;
        for (const auto& group : data.taskGroups_)
            for (const auto& child : group)
                result = std::max(result, TapeHighWater(child));
        return result;
    }

    void Show(const char* label,
              const ScriptProductData_& product,
              const Handle_<ModelData_>& model,
              const Date_& today,
              double width,
              const Vector_<String_>& axes,
              bool secondOrder,
              bool profile,
              std::vector<Examples::FirstOrderComparison_>* comparisons,
              std::vector<Examples::PerfRow_>* perf) {
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = today;
        MonteCarloSettings_ settings;
        settings.enableAad_ = true;
        settings.compiled_ = true;
        settings.smooth_ = width;
        settings.lsmcTrainingPaths_ = 4096;
        constexpr size_t PATHS = 4096;
        if (!profile)
            comparisons->push_back(Examples::MeasureFirstOrder(label, product, model, PATHS, valuation, settings));
        if (secondOrder)
            settings.secondOrderInputs_ = axes;
        AAD::ProfilingData_ measurements;
        const auto [result, evalMs] = Examples::TimedMedian(
            [&] {
                if (profile) {
                    const AAD::ProfilingScope_ measure(&measurements);
                    return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, settings);
                }
                return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, settings);
            },
            profile ? 0 : 1, profile ? 1 : 3);
        const double pv = result.aggregated_ / static_cast<double>(PATHS);
        Examples::Table_ table(std::string(label) + "  (PV=" + ExampleFloat(pv, 8) + ", " + std::to_string(PATHS) + " paths)",
                               {Examples::LeftCol("Risk coordinate", 26), Examples::RightCol("First derivative", 18),
                                Examples::RightCol("Second derivative", 18)});
        for (const auto& axis : axes)
            table.AddRow({axis.c_str(), ExampleFloat(result[axis], 8), secondOrder ? ExampleFloat(result.SecondOrder(axis), 8) : "-"});
        table.Print();
        if (profile) {
            const auto* tape = AAD::NativeThread::retainedTape;
            Examples::Table_ profTable("AAD tape memory profile",
                                       {Examples::LeftCol("Metric", 44), Examples::RightCol("Bytes", 14)});
            profTable.AddRow({"Tape capacity high water per worker", std::to_string(TapeHighWater(measurements))});
            profTable.AddRow({"Caller tape retained after replay", std::to_string(tape ? AAD::MeasureTape(*tape).capacityBytes_ : 0)});
            profTable.Print();
        }
        perf->push_back({std::string(label) + (secondOrder ? " (2nd-order)" : " (1st-order)"), Examples::EngineLabel(result.aad_),
                         std::to_string(PATHS) + " paths", evalMs,
                         secondOrder ? "frozen policy + curvature" : Examples::Execution(result.aad_)});
    }

    void Put(bool secondOrder,
             bool profile,
             std::vector<Examples::FirstOrderComparison_>* comparisons,
             std::vector<Examples::PerfRow_>* perf) {
        const Date_ today(2026, 10, 10);
        const ScriptProductData_ product("bermudan_put", {Cell_(Date_(2027, 4, 10)), Cell_(Date_(2027, 10, 10))},
                                         {"EXERCISE MAX(100 - spot(), 0)", "EXERCISE MAX(100 - spot(), 0)"});
        const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.05, 0.0));
        Show("Black-Scholes Bermudan put", product, model, today, 2.0, {"spot", "vol"}, secondOrder, profile, comparisons, perf);
    }

    void Swaption(bool secondOrder,
                  bool profile,
                  std::vector<Examples::FirstOrderComparison_>* comparisons,
                  std::vector<Examples::PerfRow_>* perf) {
        const Date_ today(2026, 9, 28), horizon(2034, 9, 28);
        const double years = (horizon - today) / DAYS_PER_YEAR;
        Matrix_<> projection(1, 2, 0.0);
        projection(0, 1) = -0.03 * years;
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, horizon}, {0.0, -0.02 * years}, {"3M"}, projection));
        const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.01}, {today}, {1.0}));
        const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, vol));
        ScriptProductSettings_ contract;
        contract.regressionFeatures_ = {"VAR[s]"};
        const ScriptProductData_ product(
            "bermudan_swaption", {Cell_("K"), Cell_(Date_(2027, 9, 28)), Cell_(Date_(2028, 9, 28))},
            {"0.03",
             "s = FIX(IR[USD,SWAP,2Y,2027-09-28]) "
             "a = 0.5 * (FIX(IR[USD,DF,2028-03-28]) + FIX(IR[USD,DF,2028-09-28]) + FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])) "
             "EXERCISE MAX((s-K)*a, 0)",
             "s = FIX(IR[USD,SWAP,1Y,2028-09-28]) a = 0.5 * (FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])) "
             "pay PAYS MAX((s-K)*a, 0)"},
            contract);
        Show("One-factor GSR Bermudan swaption", product, model, today, 2e-4, {"g:2026-09-28", "logdf:OIS:2034-09-28", "K"}, secondOrder, profile,
             comparisons, perf);
    }
} // namespace

int main(int argc, char** argv) {
    Dal::RegisterAll_::Init();
    const std::string product = argc > 1 ? argv[1] : "both";
    bool firstOrder = false;
    bool profile = false;
    for (int i = 2; i < argc; ++i) {
        firstOrder |= std::string(argv[i]) == "--first-order";
        profile |= std::string(argv[i]) == "--profile";
    }
    std::vector<Examples::FirstOrderComparison_> comparisons;
    std::vector<Examples::PerfRow_> perf;
    if (product == "both" || product == "put")
        Put(!firstOrder, profile, &comparisons, &perf);
    if (product == "both" || product == "swaption")
        Swaption(!firstOrder, profile, &comparisons, &perf);
    if (!comparisons.empty())
        Examples::PrintFirstOrderComparisonTable(comparisons);
    Examples::PrintPerformanceTable(perf);
    return 0;
}
