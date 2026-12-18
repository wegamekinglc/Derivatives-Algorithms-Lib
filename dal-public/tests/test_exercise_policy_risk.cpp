#include <gtest/gtest.h>

#include <dal-public/src/exercisepolicyrisk.hpp>
#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal/model/gsrdata.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28), FIRST(2027, 3, 28), END(2027, 9, 28);

    ExercisePolicyRequest_ Put() {
        ExercisePolicyRequest_ request;
        request.inputs_.product_ = NewScriptProduct("put", {Cell_(FIRST), Cell_(END)},
                                                  {"EXERCISE MAX(100 - SPOT(), 0)", "EXERCISE MAX(100 - SPOT(), 0)"});
        request.inputs_.model_ = NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0);
        request.valuation_.evaluationDate_ = TODAY;
        request.paths_ = 512;
        request.simulation_.smooth_ = 0.5;
        request.simulation_.lsmcTrainingPaths_ = 1024;
        return request;
    }
} // namespace

TEST(ExercisePolicyRiskTest, TestDecomposeAndRepriceWithCommonPaths) {
    InitGlobalData(1);
    auto request = Put();
    request.bumps_ = {{"model:0", 0.5}, {"model:1", 0.01}};
    const auto report = AnalyzeExercisePolicy(request);
    auto simulation = request.simulation_;
    const auto direct = [&](double spot, double vol) {
        return ValueByMonteCarlo(request.inputs_.product_, NewBSModelData("BS", spot, vol, 0.05, 0.0), request.paths_,
                                 request.valuation_, simulation);
    };
    ASSERT_DOUBLE_EQ(report.hardPrice_, direct(100., 0.2).at("PV"));
    simulation.enableAad_ = true;
    const auto frozen = direct(100., 0.2);
    simulation.lsmcPolicyRiskMode_ = "RetrainedBump";
    const auto retrained = direct(100., 0.2);
    ASSERT_DOUBLE_EQ(report.smoothPrice_, frozen.at("PV"));
    ASSERT_EQ(report.risks_.size(), 4u);
    for (const auto& point : report.risks_) {
        const auto key = "d_" + point.axis_.label_;
        ASSERT_DOUBLE_EQ(point.frozen_, frozen.at(key));
        ASSERT_DOUBLE_EQ(point.retrained_, retrained.at(key));
        ASSERT_NEAR(point.frozen_ + point.policy_, point.retrained_, 1e-12);
    }
    simulation.lsmcPolicyRiskMode_ = "Frozen";
    const auto pv = [&](double s, double v) { return direct(s, v).at("PV"); };
    const double up = pv(100.5, 0.2), down = pv(99.5, 0.2);
    ASSERT_EQ(report.differences_.size(), 2u);
    ASSERT_DOUBLE_EQ(report.differences_.front().gradient_, up - down);
    ASSERT_NEAR(report.hessian_(0, 0), (up + down - 2 * report.smoothPrice_) / 0.25, 1e-11);
    const double mixed = (pv(100.5, 0.21) - pv(100.5, 0.19) - pv(99.5, 0.21) + pv(99.5, 0.19)) / 0.02;
    ASSERT_NEAR(report.hessian_(0, 1), mixed, 1e-9);
    ASSERT_EQ(report.hessian_(0, 1), report.hessian_(1, 0));
}

TEST(ExercisePolicyRiskTest, TestPhysicalCashflowsRebuildOnlyNamedInputs) {
    InitGlobalData(1);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", TODAY, "USD", {TODAY, END}, {0.0, -0.02}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {TODAY}, {0.0}, {TODAY}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("rates", curve, vol));
    const auto trade = [&](const String_& coupon) {
        return ExerciseInputs_{NewScriptProduct("physical", {Cell_("K"), Cell_("STREAM swap"), Cell_(FIRST), Cell_(END)},
                                                {coupon, "USD", "EXERCISE INTO swap", "swap PAYS K"}), model};
    };
    ExercisePolicyRequest_ request;
    request.inputs_ = trade("0.125");
    request.valuation_.evaluationDate_ = TODAY;
    request.paths_ = 64;
    request.bumps_ = {{"constant:0", 0.0625}};
    request.rebuild_ = [&](const auto& levels) { return trade(String::FromDouble(levels.at("constant:0"))); };
    const auto result = AnalyzeExercisePolicy(request);
    ASSERT_EQ(result.differences_.size(), 1u);
    ASSERT_NEAR(result.differences_.front().gradient_, std::exp(-0.02), 1e-10);
    ASSERT_NEAR(result.hessian_(0, 0), 0.0, 1e-9);
    request.rebuild_ = [&](const auto&) { return request.inputs_; };
    ASSERT_THROW((void)AnalyzeExercisePolicy(request), Exception_);
}

TEST(ExercisePolicyRiskTest, TestSeededExecutionReplaysAndPreservesSettings) {
    InitGlobalData(1);
    auto request = Put();
    request.simulation_.compiled_ = false;
    request.simulation_.lsmcTrainingSeed_ = 3;
    request.simulation_.lsmcPricingSeed_ = 5;
    request.simulation_.lsmcRqmcReplicates_ = 2;
    const auto first = AnalyzeExercisePolicy(request);
    const auto second = AnalyzeExercisePolicy(request);
    ASSERT_DOUBLE_EQ(first.smoothPrice_, second.smoothPrice_);
    ASSERT_EQ(first.risks_.size(), 4u);
    ASSERT_DOUBLE_EQ(first.risks_[0].retrained_, second.risks_[0].retrained_);
    ASSERT_TRUE(first.differences_.empty());
    ASSERT_EQ(first.hessian_.Rows(), 0);
    ASSERT_TRUE(first.provenance_.execution_);
    ASSERT_EQ(first.provenance_.execution_->pricingReplicates_, 2);
    ASSERT_FALSE(request.simulation_.enableAad_);
    ASSERT_EQ(request.simulation_.lsmcPolicyRiskMode_, "Frozen");
}

TEST(ExercisePolicyRiskTest, TestInvalidStepsModesAndNonExerciseTrades) {
    InitGlobalData(1);
    auto request = Put();
    request.paths_ = 32;
    request.simulation_.lsmcTrainingPaths_ = 32;
    for (const auto& entry : Vector_<ExerciseBump_>{{"model:99", 0.01}, {"model:0", 0.0}, {"model:1", 0.3}, {"model:0", 1e-20}}) {
        request.bumps_ = {entry};
        ASSERT_THROW((void)AnalyzeExercisePolicy(request), Exception_);
    }
    request.bumps_ = {{"model:0", 1.0}, {"model:0", 0.1}};
    ASSERT_THROW((void)AnalyzeExercisePolicy(request), Exception_);
    request.bumps_.clear();
    request.simulation_.secondOrderInputs_ = {"spot"};
    ASSERT_THROW((void)AnalyzeExercisePolicy(request), Exception_);
    request.simulation_.secondOrderInputs_.clear();
    request.inputs_.product_ = NewScriptProduct("plain", {Cell_(END)}, {"pay PAYS SPOT()"});
    ASSERT_THROW((void)AnalyzeExercisePolicy(request), Exception_);
}
