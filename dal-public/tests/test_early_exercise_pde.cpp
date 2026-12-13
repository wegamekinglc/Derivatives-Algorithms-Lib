#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <future>

#include <dal-public/src/earlyexercisepde.hpp>
#include <dal-public/src/marketivearlyexercisepde.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>

using namespace Dal;

namespace {
    EarlyExercisePdeRequest_ Small() {
        EarlyExercisePdeRequest_ r;
        r.contract_ = {Date_(2026, 10, 18), Date_(2026, 10, 19), 210.0, OptionType_("PUT"), EarlyExerciseStyle_("AMERICAN"), {}};
        r.market_ = {100.0, 0.3, {{r.contract_.maturityDate_, 0.1, 0.04}}};
        r.settings_.gridPoints_ = 5;
        r.settings_.upper_ = 400.0;
        r.settings_.ordinarySteps_ = 1;
        r.settings_.rannacherIntervals_ = 0;
        return r;
    }
    struct LcpReference_ {
        double a_[3][3]{};
        double b_[3]{110.0, 10.0, 0.0};
        double g_[3]{110.0, 10.0, 0.0};
    };
    LcpReference_ SmallLcpReference() {
        LcpReference_ ref;
        const double dt = 1.0 / 365.0;
        for (int i = 0; i < 3; ++i) {
            const double node = i + 1, diffusion = 0.045 * node * node, drift = 0.03 * node;
            ref.a_[i][i] = 1.0 + dt * (2.0 * diffusion + 0.1);
            if (i > 0)
                ref.a_[i][i - 1] = -dt * (diffusion - drift);
            else
                ref.b_[i] += dt * (diffusion - drift) * 210.0;
            if (i < 2)
                ref.a_[i][i + 1] = -dt * (diffusion + drift);
        }
        return ref;
    }
    using DenseSystem_ = std::array<std::array<double, 4>, 3>;
    DenseSystem_ ActiveSystem(const LcpReference_& ref, int mask) {
        DenseSystem_ system{};
        for (int i = 0; i < 3; ++i) {
            const bool active = (mask & (1 << i)) != 0;
            for (int j = 0; j < 3; ++j)
                system[i][j] = active ? double(i == j) : ref.a_[i][j];
            system[i][3] = active ? ref.g_[i] : ref.b_[i];
        }
        return system;
    }
    std::array<double, 3> SolveDense(DenseSystem_ system) {
        for (int i = 0; i < 3; ++i)
            for (int row = i + 1; row < 3; ++row) {
                const double factor = system[row][i] / system[i][i];
                for (int j = i; j <= 3; ++j)
                    system[row][j] -= factor * system[i][j];
            }
        std::array<double, 3> u{};
        for (int i = 2; i >= 0; --i) {
            u[i] = system[i][3];
            for (int j = i + 1; j < 3; ++j)
                u[i] -= system[i][j] * u[j];
            u[i] /= system[i][i];
        }
        return u;
    }
    bool Admissible(const LcpReference_& ref, const std::array<double, 3>& u) {
        bool valid = true;
        for (int i = 0; i < 3; ++i) {
            double w = -ref.b_[i];
            for (int j = 0; j < 3; ++j)
                w += ref.a_[i][j] * u[j];
            valid = valid && u[i] >= ref.g_[i] - 1e-10 && w >= -1e-10 && std::abs(std::min(u[i] - ref.g_[i], w)) <= 1e-10;
        }
        return valid;
    }
    void CheckSolution(const EarlyExercisePdeResult_& result, const LcpReference_& ref, const std::array<double, 3>& u) {
        for (int i = 0; i < 3; ++i) {
            ASSERT_NEAR(result.Values()[i + 1], u[i], 3e-8);
            double w = -ref.b_[i];
            for (int j = 0; j < 3; ++j)
                w += ref.a_[i][j] * result.Values()[j + 1];
            ASSERT_LE(std::abs(std::min(result.Values()[i + 1] - ref.g_[i], w / ref.a_[i][i])), result.Execution().epsilon_);
        }
    }
} // namespace

TEST(PublicEarlyExercisePdeTest, TestSmallLcpAgainstIndependentActiveSetEnumeration) {
    const auto result = EvaluateEarlyExercisePde(Small());
    ASSERT_TRUE(result.IsSuccess());
    const auto ref = SmallLcpReference();
    int admissible = 0;
    for (int mask = 0; mask < 8; ++mask) {
        const auto u = SolveDense(ActiveSystem(ref, mask));
        if (!Admissible(ref, u))
            continue;
        ++admissible;
        ASSERT_NO_FATAL_FAILURE(CheckSolution(result, ref, u));
    }
    ASSERT_EQ(admissible, 1);
    ASSERT_EQ(result.ExerciseLevels().size(), 2);
    ASSERT_GT(result.ExerciseLevels().front().regionCount_, 0);
    ASSERT_EQ(result.ExerciseLevels().back().regionCount_, 0);
    const auto& region = result.ExerciseRegions()[result.ExerciseLevels().front().regionOffset_];
    ASSERT_EQ(region.firstNode_, 0);
    ASSERT_EQ(region.lastNode_, 1);
    ASSERT_TRUE(region.leftClipped_);
    ASSERT_FALSE(region.rightClipped_);
    ASSERT_DOUBLE_EQ(result.Grid()[region.lastNode_], 100.0);
    ASSERT_DOUBLE_EQ(result.Grid()[region.lastNode_ + 1], 200.0);
}

TEST(PublicEarlyExercisePdeTest, TestPortfolioQuoteRiskOwnsResultsAndPreservesRecording) {
    using namespace AAD;
    const Date_ today(2026, 11, 16), maturity = today.AddDays(365);
    const auto market = NewFlatMarketIvMarket(today, 100., .05, .01, {maturity});
    const MarketIvQuote_ quote{"atm", maturity, market.Terms()[0].forward_, OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), .2};
    const auto fit = FitMarketIvSurface({market, {quote}, {}});
    ASSERT_TRUE(fit.IsSuccess());
    const EarlyExercisePdeContract_ put{today, maturity, 100., OptionType_("PUT"), EarlyExerciseStyle_("AMERICAN"), {}};
    auto settings = EarlyExercisePdeSettings_();
    settings.gridPoints_ = 41;
    settings.ordinarySteps_ = 20;
    MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ request{
        {{"a", put, 1.}, {"b", put, -1.}},      fit.Snapshot(), {{80., 100., 120.}, {1.}, {}}, {"atm"}, {.001},
        {4, 10, 20000000, 10000000, 100000000}, settings};
    Clear(*Tape());
    auto mode = SetNumResultsForAAD(true, 2);
    RecordingScope_ scope;
    Number_ x;
    scope.RegisterInput(x, 2.);
    scope.StartRecording();
    Number_ square = x * x;
    const auto nodes = Tape()->nodes_.OccupiedSlots();
    auto result = EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
    ASSERT_EQ(Tape()->nodes_.OccupiedSlots(), nodes);
    scope.FinishRecording();
    scope.ClearAdjoints();
    NativeOperations_::SetSeed(square, 3., 1);
    request.settings_.maxWorkUnits_ = 0;
    const auto failed = EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
    ASSERT_EQ(failed.status_, "BASE_FAILED");
    ASSERT_FALSE(failed.base_.pv_);
    ASSERT_EQ(failed.execution_.actual_.rollbacks_, 2U);
    ASSERT_EQ(failed.trades_[0].risk_.base_.pdeStatus_, String_("WORK_LIMIT"));
    ASSERT_FALSE(failed.buckets_[0].fullStep_.slope_);
    request.trades_.clear();
    const auto copy = result;
    result.trades_.clear();
    ASSERT_EQ(copy.trades_.size(), 2U);
    ASSERT_EQ(copy.trades_[0].id_, "a");
    ASSERT_EQ(copy.status_, "COMPLETE");
    ASSERT_EQ(copy.base_.pv_, 0.);
    ASSERT_EQ(copy.buckets_[0].fullStep_.slope_, 0.);
    ASSERT_EQ(Tape()->nodes_.OccupiedSlots(), nodes);
    ASSERT_EQ(Tape()->numAdj_, 2);
    scope.Reverse();
    ASSERT_EQ(NativeOperations_::ReadAdjoint(x, 1), 12.);
    scope.Close();
}

TEST(PublicEarlyExercisePdeTest, TestCallerTapeAndConcurrentRequestsRemainIndependent) {
    using namespace AAD;
    Clear(*Tape());
    auto mode = SetNumResultsForAAD(true, 2);
    RecordingScope_ scope;
    Number_ x;
    scope.RegisterInput(x, 2.0);
    scope.StartRecording();
    Number_ square = x * x;
    scope.FinishRecording();
    scope.ClearAdjoints();
    NativeOperations_::SetSeed(square, 3.0, 1);
    const auto nodes = Tape()->nodes_.OccupiedSlots();
    const auto request = Small();
    const auto first = EvaluateEarlyExercisePde(request);
    auto future = std::async(std::launch::async, [request] { return EvaluateEarlyExercisePde(request); });
    const auto copy = future.get();
    ASSERT_DOUBLE_EQ(first.Price(), copy.Price());
    ASSERT_EQ(Tape()->nodes_.OccupiedSlots(), nodes);
    ASSERT_EQ(Tape()->numAdj_, 2);
    ASSERT_DOUBLE_EQ(NativeOperations_::ReadAdjoint(square, 1), 3.0);
    scope.Reverse();
    ASSERT_DOUBLE_EQ(NativeOperations_::ReadAdjoint(x, 1), 12.0);
    scope.Close();
}
