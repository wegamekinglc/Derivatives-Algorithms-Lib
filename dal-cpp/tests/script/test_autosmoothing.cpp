#include <gtest/gtest.h>

#include <dal/model/blackscholes.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/simulation.hpp>

namespace {
    using Dal::Cell_;
    using Dal::Date_;
    using Dal::String_;
    using namespace Dal::Script;

    const Date_ TODAY(2024, 1, 2);

    SimResults_ Price(const String_& script, double spot, const MonteCarloSettings_& settings) {
        const ScriptProductData_ product("auto", {Cell_("K"), Cell_(TODAY)}, {"100", script});
        const Dal::Handle_<Dal::ModelData_> model(new Dal::BSModelData_("bs", spot, 0.2, 0.0, 0.0));
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        return MCSimulation<Dal::AAD::Number_>(product, model, 5, valuation, settings);
    }
} // namespace

TEST(AutoSmoothingTest, TestKnockOutWeightIsUsedOnce) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    const auto result = Price("knock_out = 0 IF SPOT() >= K:2 THEN knock_out = 1 END "
                              "IF knock_out = 1 THEN pay PAYS 10 ELSE pay PAYS 0 END",
                              100.5, settings);
    ASSERT_NEAR(result.aggregated_ / 5, 7.5, 1e-10);
    ASSERT_NEAR(result["spot"], 5.0, 1e-10);
    ASSERT_NEAR(result["K"], -5.0, 1e-10);
}

TEST(AutoSmoothingTest, TestVanillaCallMatchesMaxAtAndAroundStrike) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    settings.smooth_ = 2.0;
    for (const double spot : {99.5, 100.0, 100.5}) {
        const auto call = Price("pay PAYS MAX(SPOT() - K, 0)", spot, settings);
        for (const auto* branch : {"IF SPOT() > K THEN pay PAYS SPOT() - K ELSE pay PAYS 0 END", "IF SPOT() >= K THEN pay PAYS SPOT() - K END",
                                   "IF SPOT() < K THEN pay PAYS 0 ELSE pay PAYS SPOT() - K END"}) {
            SCOPED_TRACE(branch);
            const auto result = Price(branch, spot, settings);
            ASSERT_NEAR(result.aggregated_, call.aggregated_, 1e-10);
            ASSERT_NEAR(result["spot"], call["spot"], 1e-10);
            ASSERT_NEAR(result["K"], call["K"], 1e-10);
        }
    }
}

TEST(AutoSmoothingTest, TestVanillaPutAndScaledPayoff) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    settings.smooth_ = 2.0;
    const auto put = Price("IF SPOT() < K THEN x = K - SPOT() ELSE x = 0 END pay PAYS x", 99.5, settings);
    ASSERT_NEAR(put.aggregated_ / 5, 0.5, 1e-10);
    ASSERT_NEAR(put["spot"], -1.0, 1e-10);
    const auto scaled = Price("IF SPOT() > K THEN pay PAYS 3 * (SPOT() - K) END", 100.5, settings);
    ASSERT_NEAR(scaled.aggregated_ / 5, 1.5, 1e-10);
    ASSERT_NEAR(scaled["spot"], 3.0, 1e-10);
}

TEST(AutoSmoothingTest, TestDiscreteComparisonUsesExactBoundary) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    settings.smooth_ = 4.0;
    const auto result = Price("count = 1 count = count + 1 IF count > 2 THEN pay PAYS 1 END "
                              "IF count >= 2 THEN pay PAYS 10 END IF count = 2 THEN pay PAYS 100 END",
                              100, settings);
    ASSERT_NEAR(result.aggregated_ / 5, 110.0, 1e-10);
    ASSERT_NEAR(result["spot"], 0.0, 1e-10);
}

TEST(AutoSmoothingTest, TestJumpWidthAndOverrides) {
    MonteCarloSettings_ settings;
    const auto* digital = "IF SPOT() > K THEN pay PAYS 1 ELSE pay PAYS 0 END";
    ASSERT_NEAR(Price(digital, 100.25, settings).aggregated_ / 5, 1.0, 1e-10);
    settings.autoSmoothing_ = true;
    const auto automatic = Price(digital, 100.25, settings);
    ASSERT_NEAR(automatic.aggregated_ / 5, 0.75, 1e-10);
    ASSERT_NEAR(automatic["spot"], 1.0, 1e-10);
    ASSERT_NEAR(automatic["K"], -1.0, 1e-10);
    const auto manual = Price("IF SPOT() > K:2 THEN pay PAYS 1 ELSE pay PAYS 0 END", 100.25, settings);
    ASSERT_NEAR(manual.aggregated_ / 5, 0.625, 1e-10);
    const auto hinted = Price("IF SPOT() > K:2 THEN pay PAYS SPOT() - K END", 100.5, settings);
    ASSERT_NEAR(hinted.aggregated_ / 5, 0.375, 1e-10);
}

TEST(AutoSmoothingTest, TestBranchModesAndReversedFlag) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    for (const auto* engine : {"JIT", "AADET"}) {
        settings.aadEngine_ = engine;
        for (const bool compiled : {true, false}) {
            settings.compiled_ = compiled;
            SCOPED_TRACE(engine);
            SCOPED_TRACE(compiled);
            const auto result = Price("IF SPOT() >= K THEN hit = 1 ELSE hit = 0 END alias = hit "
                                      "IF 0 = alias THEN pay PAYS 4 ELSE pay PAYS 1 END "
                                      "IF SPOT() > K THEN pay PAYS 2 * (SPOT() - K) END",
                                      100.25, settings);
            ASSERT_NEAR(result.aggregated_ / 5, 2.25, 1e-10);
            ASSERT_NEAR(result["spot"], -1.0, 1e-10);
            ASSERT_NEAR(result["K"], 1.0, 1e-10);
            if (compiled && settings.aadEngine_ == "JIT" && JitAvailable()) {
                ASSERT_TRUE(result.aad_.fallback_.empty()) << result.aad_.fallback_.c_str();
                ASSERT_GT(result.aad_.codeBytes_, 0u);
            }
        }
    }
}

TEST(AutoSmoothingTest, TestRealAssignmentInvalidatesFlag) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    const auto real = Price("x = 1 x = SPOT() / K IF x > 1 THEN pay PAYS 1 END", 100.25, settings);
    ASSERT_NEAR(real.aggregated_ / 5, 0.75, 1e-10);
    ASSERT_NEAR(real["spot"], 1.0, 1e-10);
}

TEST(AutoSmoothingTest, TestBinaryFlagAcrossDatesMatchesDirectDigital) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const Dal::Handle_<Dal::ModelData_> model(new Dal::BSModelData_("bs", 100.0, 0.2, 0.0, 0.0));
    const Dal::Vector_<Cell_> dates{Cell_("K"), Cell_(TODAY.AddDays(90)), Cell_(TODAY.AddDays(180))};
    const ScriptProductData_ flag("flag", dates, {"100", "IF SPOT() < K THEN knock_out = 1 END", "IF knock_out = 0 THEN pay PAYS 1 END"});
    const ScriptProductData_ direct("direct", dates, {"100", "IF SPOT() >= K:1 THEN alive = 1 END", "pay PAYS alive"});
    const auto result = MCSimulation<Dal::AAD::Number_>(flag, model, 4099, valuation, settings);
    const auto reference = MCSimulation<Dal::AAD::Number_>(direct, model, 4099, valuation, settings);
    ASSERT_NEAR(result.aggregated_, reference.aggregated_, 1e-9);
    ASSERT_EQ(result.names_, reference.names_);
    ASSERT_GT(result["spot"], 0.0);
    for (size_t i = 0; i < result.risks_.size(); ++i)
        ASSERT_NEAR(result.risks_[i], reference.risks_[i], 1e-10);
    const auto hard = MCSimulation<double>(flag, model, 4099, valuation, settings);
    settings.autoSmoothing_ = false;
    ASSERT_DOUBLE_EQ(hard.aggregated_, MCSimulation<double>(flag, model, 4099, valuation, settings).aggregated_);
}

TEST(AutoSmoothingTest, TestCallUsesExistingSecondOrderKernel) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    settings.secondOrderInputs_ = {"spot"};
    settings.smooth_ = 2.0;
    const auto call = Price("pay PAYS MAX(SPOT() - K, 0)", 100.25, settings);
    const auto branch = Price("IF SPOT() > K THEN pay PAYS SPOT() - K END", 100.25, settings);
    ASSERT_GT(call.SecondOrder("spot"), 0.0);
    ASSERT_NEAR(branch.SecondOrder("spot"), call.SecondOrder("spot"), 1e-10);
}

TEST(AutoSmoothingTest, TestNonIntegerThresholdDoesNotMakeCountContinuous) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    settings.smooth_ = 2.0;
    const auto result = Price("count = 2 IF count > 1.5 THEN pay PAYS 1 END", 100.0, settings);
    ASSERT_NEAR(result.aggregated_ / 5, 1.0, 1e-10);
}

TEST(AutoSmoothingTest, TestNormalizedReturnMeetsZeroAtStrike) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    const auto result = Price("IF SPOT() > K THEN pay PAYS SPOT() / K - 1 END", 100.25, settings);
    ASSERT_NEAR(result.aggregated_ / 5, 0.0025, 1e-10);
    ASSERT_NEAR(result["spot"], 0.01, 1e-10);
}

TEST(AutoSmoothingTest, TestMatchingBranchValuesAndBinarySupport) {
    MonteCarloSettings_ settings;
    settings.autoSmoothing_ = true;
    const auto matched = Price("IF SPOT() > K THEN pay PAYS 2 * SPOT() ELSE pay PAYS 2 * K END", 100.25, settings);
    ASSERT_NEAR(matched.aggregated_ / 5, 200.5, 1e-10);
    ASSERT_NEAR(matched["spot"], 2.0, 1e-10);
    const auto flag = Price("IF SPOT() >= K THEN hit = 1 END IF hit = 0.5 THEN pay PAYS 1 END", 100.0, settings);
    ASSERT_NEAR(flag.aggregated_, 0.0, 1e-10);
}
