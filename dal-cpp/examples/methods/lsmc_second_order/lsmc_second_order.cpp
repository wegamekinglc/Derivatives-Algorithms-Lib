#include <algorithm>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/model/gsrdata.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>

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
              bool profile) {
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = today;
        MonteCarloSettings_ settings;
        settings.enableAad_ = true;
        settings.compiled_ = true;
        settings.smooth_ = width;
        settings.lsmcTrainingPaths_ = 4096;
        if (secondOrder)
            settings.secondOrderInputs_ = axes;
        constexpr size_t PATHS = 4096;
        if (!profile && !secondOrder)
            Examples::CompareFirstOrder(label, product, model, PATHS, valuation, settings);
        AAD::ProfilingData_ measurements;
        const auto result = [&] {
            if (profile) {
                const AAD::ProfilingScope_ measure(&measurements);
                return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, settings);
            }
            return MCSimulation<AAD::Number_>(product, model, PATHS, valuation, settings);
        }();
        std::cout << label << "   PV " << std::setprecision(12) << result.aggregated_ / PATHS << '\n';
        std::cout << std::left << std::setw(26) << "Risk coordinate" << std::right << std::setw(18) << "First derivative" << std::setw(20)
                  << "Second derivative" << '\n'
                  << std::string(64, '-') << '\n';
        for (const auto& axis : axes) {
            std::cout << std::left << std::setw(26) << axis << std::right << std::setw(18) << result[axis];
            if (secondOrder)
                std::cout << std::setw(20) << result.SecondOrder(axis);
            std::cout << '\n';
        }
        if (profile) {
            std::cout << "Tape capacity high water per worker (bytes) " << TapeHighWater(measurements) << '\n';
            const auto* tape = AAD::NativeThread::retainedTape;
            std::cout << "Caller tape retained after replay (bytes) " << (tape ? AAD::MeasureTape(*tape).capacityBytes_ : 0) << '\n';
        }
    }

    void Put(bool secondOrder, bool profile) {
        const Date_ today(2026, 10, 10);
        const ScriptProductData_ product("bermudan_put", {Cell_(Date_(2027, 4, 10)), Cell_(Date_(2027, 10, 10))},
                                         {"EXERCISE MAX(100 - spot(), 0)", "EXERCISE MAX(100 - spot(), 0)"});
        const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.05, 0.0));
        Show("Black-Scholes Bermudan put", product, model, today, 2.0, {"spot", "vol"}, secondOrder, profile);
    }

    void Swaption(bool secondOrder, bool profile) {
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
        Show("One-factor GSR Bermudan swaption", product, model, today, 2e-4, {"g:2026-09-28", "logdf:OIS:2034-09-28", "K"}, secondOrder, profile);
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
    if (product == "both" || product == "put")
        Put(!firstOrder, profile);
    if (product == "both" || product == "swaption")
        Swaption(!firstOrder, profile);
}
