#include <gtest/gtest.h>

#include <cmath>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

using namespace Dal;
using namespace Dal::Script;

namespace {
    ScriptProductData_ SquaredSpot() {
        return {"", {Cell_("SCALE"), Cell_(Date_(2026, 10, 1))}, {"2", "s = spot() pay PAYS SCALE * s * s"}};
    }

    Handle_<ModelData_> Model() { return Handle_<ModelData_>(new BSModelData_("bs", 100.0, 0.2, 0.03, 0.01)); }
}

TEST(SecondOrderSimulationTest, TestSelectedParameterAddsGammaToOrdinaryPricing) {
    RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(Date_(2026, 10, 1));
    MonteCarloSettings_ settings;
    settings.enableAad_ = true;
    settings.secondOrderInputs_ = {"spot"};
    const auto result = MCSimulation<AAD::Number_>(SquaredSpot(), Model(), 16, {}, settings);
    ASSERT_DOUBLE_EQ(result.aggregated_ / 16.0, 20000.0);
    ASSERT_DOUBLE_EQ(result["spot"], 400.0);
    ASSERT_DOUBLE_EQ(result["SCALE"], 10000.0);
    ASSERT_DOUBLE_EQ(result.SecondOrder("spot"), 4.0);
    ASSERT_THROW(static_cast<void>(result.SecondOrder("vol")), Exception_);
}

TEST(SecondOrderSimulationTest, TestSmoothedCallGammaAgainstBlackScholes) {
    RegisterAll_::Init(1);
    Global::Dates_::SetEvaluationDate(Date_(2026, 10, 1));
    const ScriptProductData_ product("", {Cell_("K"), Cell_(Date_(2027, 10, 1))}, {"100", "pay PAYS MAX(spot() - K, 0)"});
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"spot"};
    settings.smooth_ = 0.25;
    const auto result = MCSimulation<AAD::Number_>(product, Model(), 65536, {}, settings);
    const double d1 = (0.03 - 0.01 + 0.5 * 0.2 * 0.2) / 0.2;
    const double gamma = std::exp(-0.01 - 0.5 * d1 * d1) / (100.0 * 0.2 * std::sqrt(2.0 * std::acos(-1.0)));
    ASSERT_NEAR(result.SecondOrder("spot"), gamma, 2e-4);
}

TEST(SecondOrderSimulationTest, TestSmoothedDigitalGammaAgainstBlackScholes) {
    RegisterAll_::Init(1);
    const Date_ today(2022, 9, 25);
    const Date_ maturity(2025, 9, 25);
    Global::Dates_::SetEvaluationDate(today);
    const ScriptProductData_ product(
        "digital", {Cell_("K"), Cell_(maturity)}, {"120", "IF spot() >= K:2.0 THEN pay PAYS 1.0 ELSE pay PAYS 0.0 END"});
    const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.15, 0.0, 0.0));
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"spot"};
    const auto result = MCSimulation<AAD::Number_>(product, model, 65536, {}, settings);
    const double time = (maturity - today) / 365.0;
    const double d1 = (std::log(100.0 / 120.0) + 0.5 * 0.15 * 0.15 * time) / (0.15 * std::sqrt(time));
    const double d2 = d1 - 0.15 * std::sqrt(time);
    const double density = std::exp(-0.5 * d2 * d2) / std::sqrt(2.0 * std::acos(-1.0));
    const double gamma = -d1 * density / (100.0 * 100.0 * 0.15 * 0.15 * time);
    ASSERT_NEAR(result.SecondOrder("spot"), gamma, 1e-5);
}

TEST(SecondOrderSimulationTest, TestRejectsUnknownAndDuplicateSelections) {
    RegisterAll_::Init(1);
    Global::Dates_::SetEvaluationDate(Date_(2026, 10, 1));
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"unknown"};
    ASSERT_THROW(static_cast<void>(MCSimulation<AAD::Number_>(SquaredSpot(), Model(), 16, {}, settings)), Exception_);
    settings.secondOrderInputs_ = {"spot", "spot"};
    ASSERT_THROW(static_cast<void>(MCSimulation<AAD::Number_>(SquaredSpot(), Model(), 16, {}, settings)), Exception_);
    settings.secondOrderInputs_ = {"spot"};
    ASSERT_THROW(static_cast<void>(MCSimulation<double>(SquaredSpot(), Model(), 16, {}, settings)), Exception_);
}

TEST(SecondOrderSimulationTest, TestEmptySelectionPreservesFirstOrderResult) {
    RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(Date_(2026, 10, 1));
    MonteCarloSettings_ settings;
    settings.enableAad_ = true;
    const auto result = MCSimulation<AAD::Number_>(SquaredSpot(), Model(), 16, {}, settings);
    ASSERT_DOUBLE_EQ(result.aggregated_ / 16.0, 20000.0);
    ASSERT_DOUBLE_EQ(result["spot"], 400.0);
    ASSERT_TRUE(result.SecondOrderNames().empty());
}

TEST(SecondOrderSimulationTest, TestFrozenExercisePreservesZeroAndPositivePartJoin) {
    RegisterAll_::Init(1);
    const Date_ today(2026, 10, 1);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    MonteCarloSettings_ settings;
    settings.smooth_ = 1.0;
    settings.secondOrderInputs_ = {"X"};
    const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.0, 0.0));
    for (const char* payoff : {"MAX(X, 0)", "MAX(0, X)"}) {
        for (double x : {-0.5, 0.0, 1.0, 1.5}) {
            SCOPED_TRACE(payoff);
            SCOPED_TRACE(x);
            const ScriptProductData_ product("", {Cell_("X"), Cell_(today.AddDays(1))}, {String_(std::to_string(x)), "EXERCISE " + String_(payoff)});
            const auto result = MCSimulation<AAD::Number_>(product, model, 16, valuation, settings);
            ASSERT_DOUBLE_EQ(result.aggregated_ / 16.0, std::max(x, 0.0));
            ASSERT_DOUBLE_EQ(result["X"], x > 0.0 ? 1.0 : 0.0);
            ASSERT_DOUBLE_EQ(result.SecondOrder("X"), 0.0);
        }
    }
}

TEST(SecondOrderSimulationTest, TestFrozenExerciseBlendsSameDayPaymentWithContinuation) {
    const Date_ today(2026, 10, 1);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    MonteCarloSettings_ settings;
    settings.smooth_ = 1.0;
    settings.lsmcTrainingPaths_ = 32;
    settings.secondOrderInputs_ = {"X"};
    const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.0, 0.0));
    const Vector_<Cell_> dates{Cell_("X"), Cell_(today.AddDays(1)), Cell_(today.AddDays(2)), Cell_(today.AddDays(3))};
    const struct {
        const char* exercise_;
        double pv_, slope_, curvature_;
    } cases[] = {{"0", 13.0, 0.0, 0.0}, {"11", 13.0, 0.5, 3.75}, {"30", 32.0, 1.0, 0.0}};
    for (const auto& test : cases) {
        SCOPED_TRACE(test.exercise_);
        const ScriptProductData_ product("", dates, {test.exercise_, "pay PAYS 2", "pay PAYS 3 EXERCISE X", "pay PAYS 8"});
        const auto result = MCSimulation<AAD::Number_>(product, model, 16, valuation, settings);
        ASSERT_NEAR(result.aggregated_ / 16.0, test.pv_, 1e-12);
        ASSERT_NEAR(result["X"], test.slope_, 1e-12);
        ASSERT_NEAR(result.SecondOrder("X"), test.curvature_, 1e-11);
    }
}
