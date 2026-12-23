#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/portfoliobatch.hpp>
#include <dal/script/simulation.hpp>

#include "../../aadreport.hpp"
#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;
using Examples::Compare;
namespace Native = Dal::Script::Detail;

namespace {
    Script::ScriptValuationSettings_ Valuation() {
        Script::ScriptValuationSettings_ settings;
        settings.evaluationDate_ = Date_(2026, 10, 10);
        return settings;
    }

    Script::MonteCarloSettings_ Simulation() {
        Script::MonteCarloSettings_ settings;
        settings.enableAad_ = true;
        settings.compiled_ = true;
        return settings;
    }

    Native::PortfolioBatchOutput_ Output(const Native::PreparedPortfolio_& portfolio, size_t trade, size_t slot, double weight) {
        auto coordinate = Script::ScriptRiskOutputAxis(portfolio.Trades()[trade].Product())[slot];
        coordinate.id_ = "trade:" + String_(std::to_string(trade)) + ":" + coordinate.id_;
        return {trade, std::move(coordinate), weight};
    }

    void WeightedAndBlockedRisk(std::vector<Examples::PerfRow_>* perf) {
        const Handle_<Script::ScriptProductData_> product(new Script::ScriptProductData_(
            "components", {Cell_("X"), Cell_("Y"), Cell_(Date_(2027, 10, 10))}, {"2", "3", "a = X * Y b = X + Y pay PAYS 5"}));
        const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.0, 0.0));
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("components", {{"A", product, model}}));
        const auto portfolio = Native::PrepareScriptPortfolio(data, 33, Valuation(), Simulation());
        const Vector_<Native::PortfolioBatchOutput_> outputs{Output(portfolio, 0, 0, 2.0), Output(portfolio, 0, 1, -1.0),
                                                             Output(portfolio, 0, portfolio.Trades()[0].PayOffIdx(), 0.5)};
        const auto [weighted, weightedMs] =
            Examples::TimedMedian([&] { return Native::EvaluatePortfolioWeightedBatch(portfolio, 0, {0, 33}, outputs); }, 1, 5);
        Matrix_<> jacobian(3, 2, 0.0);
        const double jacMs = Examples::MeasureMedianMs(
            [&] {
                for (size_t first = 0; first < outputs.size(); first += 2) {
                    const size_t width = std::min(size_t(2), outputs.size() - first);
                    const Vector_<Native::PortfolioBatchOutput_> block(outputs.begin() + first, outputs.begin() + first + width);
                    const auto result = Native::EvaluatePortfolioJacobianBatch(portfolio, 0, {0, 33}, block, width);
                    for (size_t row = 0; row < width; ++row)
                        for (int column = 0; column < 2; ++column)
                            jacobian(static_cast<int>(first + row), column) =
                                result.constantGradientSums_[0](static_cast<int>(row), column) / 33.0;
                }
            },
            1, 5);
        Compare("Weighted value: 2XY-X-Y+2.5", weighted.weightedSum_ / 33.0, 9.5);
        const Vector_<> expected{5.0, 3.0};
        for (int column = 0; column < 2; ++column) {
            double transposeSum = 0.0;
            for (int row = 0; row < 3; ++row)
                transposeSum += outputs[row].weight_ * jacobian(row, column);
            Compare(column == 0 ? "Weighted dV/dX" : "Weighted dV/dY", weighted.constantGradientSums_[0][column] / 33.0, expected[column]);
            Compare(column == 0 ? "J transpose weights: X" : "J transpose weights: Y", transposeSum, expected[column]);
        }
        perf->push_back({"Portfolio weighted batch", AAD::CurrentEngine().c_str(), "33 paths, 3 outputs", weightedMs, "median of 5"});
        perf->push_back({"Portfolio Jacobian batch", AAD::CurrentEngine().c_str(), "33 paths, 3x2", jacMs, "median of 5"});
    }

    void SharedOwnerPortfolio(std::vector<Examples::PerfRow_>* perf) {
        const Handle_<ModelData_> model(new BSModelData_("shared", 100.0, 0.0, 0.0, 0.0));
        const Handle_<Script::ScriptProductData_> first(
            new Script::ScriptProductData_("A", {Cell_(Date_(2027, 10, 10))}, {"pay PAYS 2 * spot() + 5"}));
        const Handle_<Script::ScriptProductData_> second(
            new Script::ScriptProductData_("B", {Cell_(Date_(2027, 10, 10))}, {"pay PAYS 3 * spot() + 7"}));
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("portfolio", {{"A", first, model}, {"B", second, model}}));
        const auto portfolio = Native::PrepareScriptPortfolio(data, 33, Valuation(), Simulation());
        const Vector_<Native::PortfolioBatchOutput_> outputs{Output(portfolio, 0, portfolio.Trades()[0].PayOffIdx(), 2.0),
                                                             Output(portfolio, 1, portfolio.Trades()[1].PayOffIdx(), -1.0)};
        const auto [risk, ms] =
            Examples::TimedMedian([&] { return Native::EvaluatePortfolioWeightedBatch(portfolio, 0, {0, 33}, outputs); }, 1, 5);
        Compare("Shared-owner portfolio PV", risk.weightedSum_ / 33.0, 103.0);
        Compare("Shared-owner portfolio Delta", risk.modelGradientSums_[0] / 33.0, 1.0);
        REQUIRE(portfolio.Groups().size() == 1 && risk.generatedScenarios_ == 33 && risk.evaluatorCalls_ == 66,
                "Expected one shared model group and one scenario per path");
        perf->push_back({"Shared-owner portfolio", AAD::CurrentEngine().c_str(), "2 trades, 33 paths", ms, "1 shared scenario/path"});
    }

    Examples::FirstOrderComparison_ MonteCarloSecondOrder(std::vector<Examples::PerfRow_>* perf) {
        const Script::ScriptProductData_ product("quadratic", {Cell_("SCALE"), Cell_(Date_(2027, 10, 10))},
                                                 {"2", "pay PAYS SCALE * (spot() * spot())"});
        const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.03, 0.01));
        auto settings = Simulation();
        const auto firstOrder = Examples::MeasureFirstOrder("Quadratic", product, model, 16384, Valuation(), settings);
        settings.secondOrderInputs_ = {"spot", "SCALE"};
        const auto [risk, secondOrderMs] =
            Examples::TimedMedian([&] { return Script::MCSimulation<AAD::Number_>(product, model, 16384, Valuation(), settings); }, 1, 3);
        const double value = risk.aggregated_ / 16384.0;
        Compare("Monte Carlo spot Delta", risk["spot"], 2.0 * value / 100.0, 1e-8);
        Compare("Monte Carlo spot Gamma", risk.SecondOrder("spot"), 2.0 * value / 10000.0, 1e-8);
        Compare("Monte Carlo scale curvature", risk.SecondOrder("SCALE"), 0.0, 1e-8);
        perf->push_back({"MC 2nd-order (spot, SCALE)", AAD::CurrentEngine().c_str(), "16384 paths", secondOrderMs, "median of 3"});
        return firstOrder;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    std::vector<Examples::PerfRow_> perf;
    Examples::PrintReferenceHeader("Core financial AAD: raw-coordinate references");
    WeightedAndBlockedRisk(&perf);
    SharedOwnerPortfolio(&perf);
    const auto firstOrder = MonteCarloSecondOrder(&perf);
    Examples::PrintReferenceFooter();
    Examples::PrintFirstOrderComparisonTable({firstOrder});
    Examples::PrintPerformanceTable(perf);
    return 0;
}
