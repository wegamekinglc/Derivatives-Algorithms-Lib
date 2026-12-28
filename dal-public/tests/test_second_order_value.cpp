#include <gtest/gtest.h>

#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/value.hpp>

using namespace Dal;

TEST(RiskValueTest, TestMonteCarloSecondOrderUsesOrdinaryPricingSettings) {
    InitGlobalData(1);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = Date_(2026, 10, 1);
    const auto product = NewScriptProduct("quadratic", {Cell_("SCALE"), Cell_(Date_(2026, 10, 1))}, {"2", "pay PAYS SCALE * spot() ^ 2"});
    const auto model = NewBSModelData("bs", 100.0, 0.2, 0.03, 0.01);
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"spot", "SCALE"};
    const auto result = ValueByMonteCarlo(product, model, 16, valuation, settings);
    ASSERT_DOUBLE_EQ(result.at("PV"), 20000.0);
    ASSERT_DOUBLE_EQ(result.at("d_spot"), 400.0);
    ASSERT_DOUBLE_EQ(result.at("d2_spot"), 4.0);
    ASSERT_DOUBLE_EQ(result.at("d2_SCALE"), 0.0);
    ASSERT_EQ(result.count("d2_vol"), 0);
    ASSERT_EQ(result.count("d2[spot,SCALE]"), 0);
    settings.fullHessian_ = true;
    const auto full = ValueByMonteCarlo(product, model, 16, valuation, settings);
    ASSERT_DOUBLE_EQ(full.at("d2[spot,SCALE]"), 200.0);
    ASSERT_DOUBLE_EQ(full.at("d2[SCALE,spot]"), 200.0);
    const auto structured = ValueByMonteCarloWithRisk(product, model, 16, {}, valuation, settings);
    ASSERT_EQ(structured.LegacyValues(), full);
    const auto matrix = structured.Hessian();
    ASSERT_EQ(matrix.Rows(), 2);
    ASSERT_EQ(matrix.Cols(), 2);
    ASSERT_DOUBLE_EQ(matrix(0, 0), 4.0);
    ASSERT_DOUBLE_EQ(matrix(0, 1), 200.0);
    ASSERT_DOUBLE_EQ(matrix(1, 0), 200.0);
    ASSERT_DOUBLE_EQ(matrix(1, 1), 0.0);
}

TEST(RiskValueTest, TestStructuredRiskRetainsSecondOrderSelection) {
    InitGlobalData(1);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = Date_(2026, 10, 1);
    const auto product = NewScriptProduct("quadratic", {Cell_(Date_(2026, 10, 1))}, {"pay PAYS spot() ^ 2"});
    const auto model = NewBSModelData("bs", 100.0, 0.2, 0.03, 0.01);
    Script::RiskRequest_ request;
    request.inputs_ = Vector_<String_>{"model:0"};
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"spot"};
    const auto result = ValueByMonteCarloWithRisk(product, model, 16, request, valuation, settings);
    ASSERT_EQ(result.SecondOrderNames(), (Vector_<String_>{"spot"}));
    ASSERT_EQ(result.SecondOrderValues(), (Vector_<>{2.0}));
    ASSERT_DOUBLE_EQ(result.LegacyValues().at("d2_spot"), 2.0);
}

TEST(RiskValueTest, TestMonteCarloSecondOrderRejectsInvalidSelectionBeforePricing) {
    InitGlobalData(1);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = Date_(2026, 10, 1);
    const auto product = NewScriptProduct("quadratic", {Cell_(Date_(2026, 10, 1))}, {"pay PAYS spot() ^ 2"});
    const auto model = NewBSModelData("bs", 100.0, 0.2, 0.03, 0.01);
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"unknown"};
    ASSERT_THROW(static_cast<void>(ValueByMonteCarlo(product, model, 16, valuation, settings)), Exception_);
    settings.secondOrderInputs_ = {"spot"};
    settings.compiled_ = false;
    ASSERT_THROW(static_cast<void>(ValueByMonteCarlo(product, model, 16, valuation, settings)), Exception_);
}
