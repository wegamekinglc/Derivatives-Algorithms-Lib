#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/value.hpp>
#include <dal/storage/json.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28), END(2027, 9, 28);

    Handle_<ModelData_> Market(double rho, double fxVol = 0.10, double spot = 1.2) {
        HybridSettings_ settings;
        settings.domesticCurrency_ = "USD";
        const Handle_<HybridBSEquityData_> stock(new HybridBSEquityData_("europe", "EQ[EUR_A]", "EUR", "stock", 100., 0.2, 0.01));
        settings.components_ = {
            Handle_<HybridComponentData_>(new HybridDeterministicRateData_("domestic", "USD", 0.05)),
            Handle_<HybridComponentData_>(new HybridFxBasketData_("euro", "USD", "EUR", "fx", spot, fxVol, 0.03, {stock}))};
        Matrix_<> corr(2, 2, rho);
        corr(0, 0) = corr(1, 1) = 1.0;
        settings.correlation_.reset(new HybridConstantCorrelationData_("corr", {"stock", "fx"}, corr));
        return NewHybridModelData("cross", settings);
    }

    auto Price(const Handle_<ModelData_>& model, const String_& payoff, bool aad = false, bool compiled = true) {
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        MonteCarloSettings_ simulation;
        simulation.enableAad_ = aad;
        simulation.compiled_ = compiled;
        const auto product = NewScriptProduct("hybrid", {Cell_(END)}, {"pay PAYS " + payoff});
        return ValueByMonteCarlo(product, model, 32768, valuation, simulation);
    }
} // namespace

TEST(HybridFxBasketTest, TestDomesticMeasureSupportsFxQuantoAndConvertedEquity) {
    InitGlobalData(1);
    const auto market = Market(0.4);
    ASSERT_NEAR(Price(market, "FIX(FX[EUR/USD])").at("PV"), 1.2 * std::exp(-0.03), 0.0002);
    const auto quanto = Price(market, "FIX(EQ[EUR_A])", true);
    const double expected = 100. * std::exp(0.03 - 0.01 - 0.4 * 0.10 * 0.2 - 0.05);
    ASSERT_NEAR(quanto.at("PV"), expected, 0.01);
    ASSERT_NEAR(quanto.at("d_vol:FX[EUR/USD]"), -0.4 * 0.2 * expected, 0.01);
    const auto converted = Price(market, "FIX(EQ[EUR_A]) * FIX(FX[EUR/USD])", true, false);
    ASSERT_NEAR(converted.at("PV"), 120. * std::exp(-0.01), 0.02);
    ASSERT_NEAR(converted.at("d_spot:FX[EUR/USD]"), 100. * std::exp(-0.01), 0.02);
    ASSERT_NEAR(converted.at("d_rate:EUR"), 0.0, 1e-10);
}

TEST(HybridFxBasketTest, TestRejectInverseAndPreservesArchiveAndVolRisk) {
    InitGlobalData(1);
    const auto base = Market(-0.25);
    const auto archive = JSON::WriteString(*base);
    const auto restored = handle_cast<ModelData_>(JSON::ReadString(archive, false));
    const String_ payoff = "FIX(FX[EUR/USD]) * MAX(FIX(EQ[EUR_A]) - 90, 0)";
    const auto results = Price(base, payoff, true);
    ASSERT_EQ(results, Price(restored, payoff, true));
    const double h = 0.00001;
    const double up = Price(Market(-0.25, 0.1 + h), payoff, true).at("PV");
    const double down = Price(Market(-0.25, 0.1 - h), payoff, true).at("PV");
    ASSERT_NEAR(results.at("d_vol:FX[EUR/USD]"), (up - down) / (2 * h), 1e-5);
    ASSERT_THROW((void)Price(base, "FIX(FX[USD/EUR])"), Exception_);
    ASSERT_THROW((void)Price(base, "FIX(FX[JPY/USD])"), Exception_);
}

TEST(HybridFxBasketTest, TestFxAndEquityAsExerciseFeatures) {
    InitGlobalData(1);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const String_ payment = "EXERCISE FIX(FX[EUR/USD]) * MAX(100 - FIX(EQ[EUR_A]), 0)";
    const auto product = NewScriptProduct("option", {Cell_(TODAY.AddDays(180)), Cell_(END)}, {payment, payment},
                                          {"", {"FX[EUR/USD]", "EQ[EUR_A]"}});
    MonteCarloSettings_ simulation;
    const auto market = Market(0.4);
    const double compiled = ValueByMonteCarlo(product, market, 4096, valuation, simulation).at("PV");
    simulation.compiled_ = false;
    const double tree = ValueByMonteCarlo(product, market, 4096, valuation, simulation).at("PV");
    ASSERT_GT(compiled, 0.0);
    ASSERT_NEAR(compiled, tree, 1e-10);
}
