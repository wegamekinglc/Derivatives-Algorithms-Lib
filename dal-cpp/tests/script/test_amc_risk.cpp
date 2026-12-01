#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include <dal/model/gsrdata.hpp>
#include <dal/script/simulation.hpp>

using namespace Dal;
using namespace Dal::Script;

TEST(ScriptAmericanCashflowRiskTest, TestFrozenSwaptionReplaysCouponCurvature) {
    const Date_ valuationDate(2026, 10, 1), exerciseDate(2027, 10, 1), paymentDate(2028, 10, 1);
    constexpr double fixed = 0.3;
    constexpr size_t paths = 256;
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, paymentDate}, {0.0, -0.06}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.01}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option("cashflow-curvature", {Cell_("K"), Cell_("STREAM Swap"), Cell_(exerciseDate), Cell_(paymentDate)},
                                    {"0.3", "USD", "EXERCISE INTO Swap", "Swap PAYS 1 + K * K"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    MonteCarloSettings_ simulation;
    simulation.smooth_ = 0.001;
    simulation.lsmcTrainingPaths_ = 1;
    simulation.secondOrderInputs_ = {"K", "logdf:OIS:2028-10-01"};

    const auto risk = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    const double pv = risk.aggregated_ / static_cast<double>(paths);
    const double discount = pv / (1.0 + fixed * fixed);
    ASSERT_NEAR(discount, std::exp(-0.06), 0.002);
    ASSERT_NEAR(risk["K"], 2.0 * fixed * discount, 1e-12);
    ASSERT_NEAR(risk.SecondOrder("K"), 2.0 * discount, 1e-12);

    simulation.secondOrderInputs_.clear();
    const auto first = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    ASSERT_NEAR(first.aggregated_, risk.aggregated_, 1e-12);
    ASSERT_NEAR(first["K"], risk["K"], 1e-12);
}

TEST(ScriptAmericanCashflowRiskTest, TestRetrainedExerciseRiskUsesPairedCashflowSecant) {
    const Date_ valuationDate(2026, 10, 1), exerciseDate(2027, 10, 1), paymentDate(2028, 10, 1);
    constexpr double fixed = 0.002, bump = 0.001, width = 0.01, terminalLogDf = -0.06;
    constexpr size_t paths = 64;
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, paymentDate}, {0.0, terminalLogDf}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.0}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option("cashflow-policy-risk", {Cell_("K"), Cell_("STREAM Swap"), Cell_(exerciseDate), Cell_(paymentDate)},
                                    {"0.002", "USD", "EXERCISE INTO Swap", "Swap PAYS K"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    MonteCarloSettings_ simulation;
    simulation.smooth_ = width;
    simulation.lsmcTrainingPaths_ = 1;
    simulation.lsmcPolicyBumpRelative_ = bump;
    const auto frozen = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    simulation.lsmcPolicyRiskMode_ = "RetrainedBump";
    const auto retrained = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);

    const double exerciseDf = std::exp(terminalLogDf * (paymentDate - exerciseDate) / (paymentDate - valuationDate));
    const auto smoothStep = [](double x) {
        const double t = std::clamp(x, 0.0, 1.0);
        return 10.0 * std::pow(t, 3) - 15.0 * std::pow(t, 4) + 6.0 * std::pow(t, 5);
    };
    const auto weight = [&](double coupon) {
        const double score = coupon * exerciseDf / width;
        return smoothStep(score) * smoothStep(score + 0.5);
    };
    const auto policyChange = [&](double coupon) { return coupon * std::exp(terminalLogDf) * (weight(coupon) - weight(fixed)); };
    ASSERT_NEAR(frozen["K"], std::exp(terminalLogDf) * weight(fixed), 1e-13);
    ASSERT_NEAR(retrained["K"], frozen["K"] + (policyChange(fixed + bump) - policyChange(fixed - bump)) / (2.0 * bump), 1e-12);
    ASSERT_DOUBLE_EQ(retrained.aggregated_, frozen.aggregated_);
}

TEST(ScriptAmericanCashflowRiskTest, TestHistoricalExerciseKeepsDormantRiskCoordinates) {
    const Date_ first(2027, 10, 1), second(2028, 4, 1), valuationDate(2028, 5, 1), paymentDate(2028, 10, 1);
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, paymentDate}, {0.0, -0.02}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.01}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option(
        "cashflow-history",
        {Cell_("K1"), Cell_("K2"), Cell_("STREAM Early"), Cell_("STREAM Late"), Cell_(first), Cell_(second), Cell_(paymentDate), Cell_(paymentDate)},
        {"0.3", "0.4", "USD", "USD", "EXERCISE INTO Early", "EXERCISE INTO Late", "Early PAYS K1", "Late PAYS K2"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    valuation.amcExerciseHistoryThrough_ = first;
    valuation.amcExercisedStream_ = "Early";
    MonteCarloSettings_ simulation;
    simulation.secondOrderInputs_ = {"K2"};
    const auto risk = MCSimulation<AAD::Number_>(option, model, 128, valuation, simulation);
    ASSERT_NEAR(risk["K1"], risk.aggregated_ / (128.0 * 0.3), 1e-12);
    ASSERT_DOUBLE_EQ(risk["K2"], 0.0);
    ASSERT_DOUBLE_EQ(risk.SecondOrder("K2"), 0.0);
}
