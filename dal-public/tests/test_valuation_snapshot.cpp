#include <gtest/gtest.h>

#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/valuationsnapshot.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/storage/canonicaljson_internal.hpp>
#include <dal/storage/globals.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28), FIXED(2026, 9, 21), END(2027, 9, 28);

    void StoreObservation(double value) {
        FixHistory_ history;
        history.vals_ = {{DateTime_(FIXED, 0.0), value}};
        XGLOBAL::StoreFixings("EQ[SNAPSHOT_TEST]", history, false);
    }
} // namespace

TEST(ValuationSnapshotTest, TestReplayAfterGlobalFixingChanges) {
    InitGlobalData(1);
    const auto product = NewScriptProduct("history", {Cell_(FIXED), Cell_(END)}, {"x = FIX(EQ[SNAPSHOT_TEST])", "pay PAYS x"});
    const auto model = NewBSModelData("model", 100., 0.2, 0.0, 0.0);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    StoreObservation(91.0);
    const auto base = CaptureScriptValuation(product, model, 128, valuation);
    ASSERT_DOUBLE_EQ(base.values_.at("PV"), 91.0);
    StoreObservation(105.0);
    const auto moved = CaptureScriptValuation(product, model, 128, valuation);
    ASSERT_DOUBLE_EQ(moved.values_.at("PV"), 105.0);
    ASSERT_NE(base.fingerprint_, moved.fingerprint_);
    ASSERT_EQ(ReplayValuation(base.archive_, base.fingerprint_), base.values_);
    ASSERT_THROW((void)ReplayValuation(moved.archive_, base.fingerprint_), Exception_);
    ASSERT_THROW((void)ReplayValuation(base.archive_ + "x", base.fingerprint_), Exception_);
}

TEST(ValuationSnapshotTest, TestAutomaticSmoothingRoundTrip) {
    InitGlobalData(1);
    const auto product = NewScriptProduct("digital", {Cell_(TODAY)}, {"IF SPOT() > 100 THEN pay PAYS 1 END"});
    const auto model = NewBSModelData("model", 100.25, 0.2, 0.0, 0.0);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    const auto legacy = CaptureScriptValuation(product, model, 8, valuation, simulation);
    ASSERT_EQ(legacy.archive_.find("autoSmoothing"), String_::npos);
    ASSERT_EQ(legacy.values_, ReplayValuation(legacy.archive_, legacy.fingerprint_));
    simulation.autoSmoothing_ = true;
    const auto automatic = CaptureScriptValuation(product, model, 8, valuation, simulation);
    ASSERT_NE(legacy.fingerprint_, automatic.fingerprint_);
    ASSERT_NEAR(automatic.values_.at("PV"), 0.75, 1e-10);
    ASSERT_EQ(automatic.values_, ReplayValuation(automatic.archive_, automatic.fingerprint_));
}

TEST(ValuationSnapshotTest, TestJitOptionsAndCrossRisksRoundTrip) {
    InitGlobalData(1);
    const auto product = NewScriptProduct("quadratic", {Cell_("K"), Cell_(TODAY)}, {"3", "pay PAYS K * SPOT() ^ 2"});
    const auto model = NewBSModelData("model", 100.0, 0.2, 0.0, 0.0);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    MonteCarloSettings_ settings;
    settings.secondOrderInputs_ = {"spot", "K"};
    const auto original = CaptureScriptValuation(product, model, 8, valuation, settings);
    settings.fullHessian_ = true;
    settings.jitCheckpoint_ = true;
    settings.adaptiveJit_ = true;
    const auto saved = CaptureScriptValuation(product, model, 8, valuation, settings);
    ASSERT_NE(original.fingerprint_, saved.fingerprint_);
    ASSERT_DOUBLE_EQ(saved.values_.at("d2[K,spot]"), 200.0);
    ASSERT_EQ(saved.values_, ReplayValuation(saved.archive_, saved.fingerprint_));
}

TEST(ValuationSnapshotTest, TestSelectedPdeAndAnalyticRisksSurviveRoundTrip) {
    InitGlobalData(1);
    PricingRequest_ request;
    request.evaluationDate_ = TODAY;
    request.contract_ = EquityVanilla_{OptionType_("PUT"), 101.25, {TODAY.AddDays(90), END}};
    request.model_ = NewBSModelData("bs", 99.75, 0.20123456789, 0.052, 0.0);
    request.riskOrder_ = 2;
    request.pde_.upper_ = 320.5;
    request.pde_.gridPoints_ = 1283;
    request.pde_.ordinarySteps_ = 540;
    const auto pde = CaptureEquityValuation(request);
    ASSERT_EQ(pde.values_.at("PV"), ValueByPricingMethod(request).price_);
    ASSERT_EQ(ReplayValuation(pde.archive_, pde.fingerprint_), pde.values_);
    request.contract_ = EquityVanilla_{OptionType_("PUT"), 101.25, {END}};
    const auto analytic = CaptureEquityValuation(request);
    ASSERT_EQ(ReplayValuation(analytic.archive_, analytic.fingerprint_), analytic.values_);
    ASSERT_EQ(analytic.values_.count("Gamma"), 1u);
    auto archive = std::string(analytic.archive_.data(), analytic.archive_.size());
    const auto label = archive.find("Black");
    ASSERT_NE(label, std::string::npos);
    archive.replace(label, 5, "Other");
    ASSERT_THROW((void)ReplayValuation(String_(archive), CanonicalJson::FingerprintCanonical(archive)), Exception_);
}

TEST(ValuationSnapshotTest, TestReplaySeededRetrainedGreeks) {
    InitGlobalData(1);
    const auto product = NewScriptProduct("put", {Cell_(TODAY.AddDays(90)), Cell_(END)},
                                          {"EXERCISE MAX(100 - SPOT(), 0)", "EXERCISE MAX(100 - SPOT(), 0)"});
    const auto model = NewBSModelData("model", 100., 0.2, 0.05, 0.0);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    simulation.lsmcPolicyRiskMode_ = "RetrainedBump";
    simulation.lsmcRqmcReplicates_ = 2;
    simulation.lsmcPricingSeed_ = 91;
    simulation.lsmcTrainingSeed_ = 12;
    simulation.lsmcTrainingPaths_ = 256;
    simulation.compiled_ = false;
    const auto snapshot = CaptureScriptValuation(product, model, 128, valuation, simulation);
    ASSERT_EQ(snapshot.values_, ValueByMonteCarlo(product, model, 128, valuation, simulation));
    ASSERT_EQ(snapshot.values_, ReplayValuation(snapshot.archive_, snapshot.fingerprint_));
    ASSERT_EQ(snapshot.fingerprint_, CaptureScriptValuation(product, model, 128, valuation, simulation).fingerprint_);
    ++*simulation.lsmcPricingSeed_;
    ASSERT_NE(snapshot.fingerprint_, CaptureScriptValuation(product, model, 128, valuation, simulation).fingerprint_);
}

TEST(ValuationSnapshotTest, TestReplayPriorExerciseAndPayment) {
    InitGlobalData(1);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("USD", TODAY, "USD", {TODAY, END}, {0.0, -0.02}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {TODAY}, {0.0}, {TODAY}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("GSR", curve, vol));
    const auto product = NewScriptProduct("delivery", {Cell_("STREAM swap"), Cell_(FIXED), Cell_(END)},
                                          {"USD", "EXERCISE INTO swap", "swap PAYS 1"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    valuation.amcExerciseHistoryThrough_ = TODAY;
    valuation.amcExercisedStream_ = "swap";
    const auto snapshot = CaptureScriptValuation(product, model, 64, valuation);
    ASSERT_NEAR(snapshot.values_.at("PV"), std::exp(-0.02), 1e-12);
    ASSERT_EQ(ReplayValuation(snapshot.archive_, snapshot.fingerprint_), snapshot.values_);
}
