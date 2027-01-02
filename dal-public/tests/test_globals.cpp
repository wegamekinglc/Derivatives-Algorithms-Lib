//
// Created by dal-tester on 2026/8/15.
//

#include <gtest/gtest.h>

#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/value.hpp>

using Dal::Date_;

TEST(GlobalsTest, TestEvaluationDateRoundTrip) {
    const Date_ previous = Dal::GetEvaluationDate();
    const Date_ target(2030, 1, 15);

    Dal::SetEvaluationDate(target);
    const Date_ observed = Dal::GetEvaluationDate();
    Dal::SetEvaluationDate(previous);

    ASSERT_EQ(Dal::Date::Year(observed), 2030);
    ASSERT_EQ(Dal::Date::Month(observed), 1);
    ASSERT_EQ(Dal::Date::Day(observed), 15);
    ASSERT_EQ(Dal::GetEvaluationDate(), previous);
}

TEST(GlobalsTest, TestEvaluationDateStableAcrossReads) {
    const Date_ previous = Dal::GetEvaluationDate();
    const Date_ target(2028, 6, 30);

    Dal::SetEvaluationDate(target);
    const Date_ first = Dal::GetEvaluationDate();
    const Date_ second = Dal::GetEvaluationDate();
    Dal::SetEvaluationDate(previous);

    ASSERT_EQ(first, target);
    ASSERT_EQ(second, target);
}

TEST(GlobalsTest, TestJitExecutionStatsTrackHitsAndReset) {
    Dal::ClearJitKernelCache(true);
    Dal::ResetJitExecutionStats();
    const auto cleared = Dal::JitExecutionStats();
    ASSERT_EQ(cleared.hits_, 0u);
    ASSERT_EQ(cleared.fallbacks_, 0u);
    ASSERT_EQ(cleared.compilations_, 0u);
    ASSERT_DOUBLE_EQ(cleared.totalCompileSeconds_, 0.0);
    ASSERT_TRUE(cleared.fallbacksByReason_.empty());

    const Date_ today(2026, 11, 16);
    const auto product = Dal::NewScriptProduct("call", {Dal::Cell_(today.AddDays(365))}, {"pay PAYS MAX(SPOT() - 100, 0)"});
    const auto model = Dal::NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0);
    Dal::ScriptValuationSettings_ settings;
    settings.evaluationDate_ = today;
    const auto value = Dal::ValueByMonteCarlo(product, model, 1024, settings);
    ASSERT_GT(value.at("PV"), 0.0);

    const auto after = Dal::JitExecutionStats();
    if (Dal::JitAvailable()) {
        ASSERT_GE(after.hits_, 1u);
        ASSERT_GE(after.compilations_, 1u);
        ASSERT_GE(after.totalCompileSeconds_, 0.0);
    }

    Dal::ResetJitExecutionStats();
    ASSERT_EQ(Dal::JitExecutionStats().hits_, 0u);
    ASSERT_EQ(Dal::JitExecutionStats().compilations_, 0u);
}
