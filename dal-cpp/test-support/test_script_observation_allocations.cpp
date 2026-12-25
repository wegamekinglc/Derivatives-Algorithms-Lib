#include <gtest/gtest.h>

#include <dal/indice/detail/fixingobserver.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/parser.hpp>
#include <dal/script/preparation.hpp>
#include <dal/script/preprocessor.hpp>
#include <dal/storage/globals.hpp>

#include "bcg_allocation_probe.hpp"
#include "script_test_observers.hpp"

using Dal::Cell_;
using Dal::Date_;
using Dal::DateTime_;
using Dal::Handle_;
using Dal::MarketFixingSnapshot_;
using Dal::Vector_;
namespace Probe = Dal::BcgAllocationProbePrivate_;

namespace {
    template <class E_, class F_> void CheckAllocations(E_* state, const F_& evaluate, size_t payoff, double expected) {
        Probe::Reset_();
        double total = 0.0;
        Probe::Measurement_ measurement;
        for (size_t path = 0; path < 8193; ++path) {
            evaluate(*state);
            total += state->VarVals()[payoff];
        }
        const auto measured = measurement.Finish_();
        ASSERT_NEAR(total / 8193, expected, expected * 1.0e-12);
        ASSERT_TRUE(measured.balanced_);
        ASSERT_FALSE(measured.failedClosed_);
        ASSERT_EQ(measured.allocationRequests_, 0u);
    }
} // namespace

TEST(ScriptObservationAllocationTest, TestProbeCountsTemporaryAllocations) {
    Probe::Reset_();
    Probe::Measurement_ measurement;
    void* ordinary = ::operator new(32);
    ::operator delete(ordinary);
    void* aligned = ::operator new(64, std::align_val_t(64));
    ::operator delete(aligned, std::align_val_t(64));
    const auto measured = measurement.Finish_();
    ASSERT_TRUE(measured.balanced_);
    ASSERT_FALSE(measured.failedClosed_);
    ASSERT_EQ(measured.allocationRequests_, 2u);
}

TEST(ScriptObservationAllocationTest, TestDenseInputLimitsTokenBufferGrowth) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    Dal::String_ input;
    for (int i = 0; i < 512; ++i)
        input += "x=1 ";
    Probe::Reset_();
    Probe::Measurement_ measurement;
    const auto tokens = Dal::Script::Lex(input);
    const auto measured = measurement.Finish_();
    ASSERT_EQ(tokens.size(), 1536u);
    ASSERT_TRUE(measured.balanced_);
    ASSERT_FALSE(measured.failedClosed_);
    ASSERT_LE(measured.allocationRequests_, 3u);
}

TEST(ScriptObservationAllocationTest, TestDecimalLiteralDoesNotNeedAnOwningString) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    const Dal::String_ literal = "x=0.125000000000000000000000000000000000";
    Dal::Script::Parser_ parser;
    Probe::Reset_();
    Probe::Measurement_ measurement;
    const auto event = parser.Parse(literal);
    const auto measured = measurement.Finish_();
    ASSERT_TRUE(measured.balanced_);
    ASSERT_FALSE(measured.failedClosed_);
    ASSERT_EQ(event.size(), 1u);
    ASSERT_EQ(event.front()->arguments_.size(), 2u);
    const auto* value = dynamic_cast<const Dal::Script::NodeConst_*>(event.front()->arguments_[1].get());
    ASSERT_NE(value, nullptr);
    ASSERT_DOUBLE_EQ(value->constVal_, 0.125);
    // Token views, the event, the assignment's children and at most two node blocks.
    ASSERT_LE(measured.allocationRequests_, 5u);
}

TEST(ScriptObservationAllocationTest, TestDatesDoNotCauseTwoConsecutiveTokenBufferGrowths) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    const Dal::String_ examples[] = {"pay PAYS FIX(EQ[AAPL], 2026-09-10) ON 2026-09-15", "pay PAYS DCF(ACT365F, 2026-06-11, 2026-09-11)"};
    for (const auto& text : examples) {
        Probe::Reset_();
        Probe::Measurement_ measurement;
        const auto tokens = Dal::Script::Lex(text);
        const auto measured = measurement.Finish_();
        ASSERT_EQ(tokens.size(), 18u);
        ASSERT_TRUE(measured.balanced_);
        ASSERT_FALSE(measured.failedClosed_);
        ASSERT_LE(measured.allocationRequests_, 2u);
    }
}

TEST(ScriptObservationAllocationTest, TestScheduleStoresOneLongStatementPerDate) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    const Cell_ schedule("START: 2027-01-04 END: 2027-02-01 FREQ: 1W");
    const Dal::Script::Preprocessor_ preprocessor;
    const auto measure = [&](const Dal::String_& statement, Probe::Snapshot_* measured) {
        const Vector_<std::pair<Cell_, Dal::String_>> table{{schedule, statement}};
        Probe::Reset_();
        Probe::Measurement_ measurement;
        const auto result = preprocessor.Process(table);
        *measured = measurement.Finish_();
        ASSERT_TRUE(measured->balanced_);
        ASSERT_FALSE(measured->failedClosed_);
        ASSERT_EQ(result.events_.size(), 4u);
        for (const auto& event : result.events_)
            ASSERT_EQ(event.second, statement);
    };
    Probe::Snapshot_ shortText{}, longText{};
    ASSERT_NO_FATAL_FAILURE(measure("x=1", &shortText));
    ASSERT_NO_FATAL_FAILURE(measure("IF spot() > BARRIER:0.1 THEN alive = 0 END", &longText));
    // One macro expansion plus the four stored descriptions.
    ASSERT_LE(longText.allocationRequests_, shortText.allocationRequests_ + 5);
}

TEST(ScriptObservationAllocationTest, TestRepeatedBarrierBatchesNodeAllocations) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    Dal::Script::Parser_ parser;
    const Dal::String_ text("IF SPOT() > 150:0.1 THEN alive = 0 END");
    Vector_<Dal::Script::SourceOrigin_> origins{{0, 1, Date_(2027, 1, 4)}};
    for (int i = 0; i < 2; ++i)
        ASSERT_EQ(parser.Parse(text, origins).size(), 1);

    origins.front().eventDate_ = Date_(2027, 1, 11);
    Probe::Reset_();
    Probe::Measurement_ measurement;
    const auto event = parser.Parse(text, origins);
    const auto measured = measurement.Finish_();
    ASSERT_EQ(event.size(), 1);
    ASSERT_TRUE(measured.balanced_);
    ASSERT_FALSE(measured.failedClosed_);
    // One node block, one event vector and four child lists.
    ASSERT_LE(measured.allocationRequests_, 6u);
}

TEST(ScriptObservationAllocationTest, TestAlternatingEventsReuseBothTemplates) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    Dal::Script::Parser_ parser;
    const Dal::String_ events[] = {"pay PAYS MAX(SPOT() - 120, 0)", "pay PAYS MAX(SPOT() - 121, 0)"};
    Vector_<Dal::Script::SourceOrigin_> origins{{0, 1, Date_(2027, 1, 4)}};
    for (int i = 0; i < 4; ++i)
        ASSERT_EQ(parser.Parse(events[i % 2], origins).size(), 1u);

    for (const auto& text : events) {
        ++origins.front().row_;
        Probe::Reset_();
        Probe::Measurement_ measurement;
        const auto event = parser.Parse(text, origins);
        const auto measured = measurement.Finish_();
        ASSERT_EQ(event.size(), 1u);
        ASSERT_TRUE(measured.balanced_);
        ASSERT_FALSE(measured.failedClosed_);
        // One block of nodes, one event and the PAYS, MAX and subtraction child lists.
        ASSERT_LE(measured.allocationRequests_, 5u);
    }
}

TEST(ScriptObservationAllocationTest, TestExactAndFuzzyRepeatedPathsAllocateNothing) {
    if (Probe::MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators add STL bookkeeping allocations";

    const auto date = Dal::XGLOBAL::SetEvaluationDateInScope(Date_(2026, 9, 12));
    const Handle_<MarketFixingSnapshot_> history(new MarketFixingSnapshot_({{"EQ[DAL196_TEST]", {{DateTime_(Date_(2026, 9, 11), 0.0), 80.0}}}}));
    const Dal::Script::ScriptProductData_ product(
        "", {Cell_("SCALE"), Cell_("K"), Cell_(Date_(2026, 9, 11)), Cell_(Date_(2026, 9, 22))},
        {"2", "79.95", "x = SCALE * FIX(EQ[DAL196_TEST])",
         "IF FIX(EQ[DAL196_TEST], 2026-09-11) > K:0.2 THEN pay PAYS x + FIX(EQ[DAL196_TEST], 2026-09-15) ELSE pay PAYS 0 END"});
    Dal::Script::ScriptValuationSettings_ bindings;
    for (bool fuzzy : {false, true}) {
        SCOPED_TRACE(fuzzy);
        Dal::Script::MonteCarloSettings_ settings;
        settings.enableAad_ = fuzzy;
        settings.compiled_ = true;
        Dal::AAD::BlackScholes_<double> model(100.0, 0.2, 0.03, 0.01);
        const auto prepared = Dal::Script::PrepareScript(product, &model, bindings, settings, history);
        const auto artifact = prepared.Compile(fuzzy);
        auto compiled = prepared.BuildEvalState<double>();
        Dal::AAD::Scenario_<double> scenario;
        Dal::AAD::AllocatePath(prepared.DefLine(), scenario);
        Dal::AAD::InitializePath(scenario);
        for (auto& sample : scenario) {
            sample.numeraire_ = 2.0;
            for (auto& observation : sample.observations_)
                observation = 120.0;
        }
        Dal::Script::TestSupport::RejectFixingReads_ reject("history read after preparation", "index read after preparation");
        const Dal::Detail::ScopedFixingReadObserver_ guard(&reject);
        const double expected = fuzzy ? 105.0 : 140.0;
        ASSERT_NO_FATAL_FAILURE(
            CheckAllocations(&compiled, [&](auto& state) { artifact.Evaluate(scenario, state); }, prepared.PayOffIdx(), expected));
        if (fuzzy) {
            auto tree = prepared.BuildFuzzyEvaluator<double>(0, settings.smooth_);
            ASSERT_NO_FATAL_FAILURE(
                CheckAllocations(&tree, [&](auto& state) { prepared.Evaluate(scenario, state); }, prepared.PayOffIdx(), expected));
        } else {
            auto tree = prepared.BuildEvaluator<double>();
            ASSERT_NO_FATAL_FAILURE(
                CheckAllocations(&tree, [&](auto& state) { prepared.Evaluate(scenario, state); }, prepared.PayOffIdx(), expected));
        }
    }
}
