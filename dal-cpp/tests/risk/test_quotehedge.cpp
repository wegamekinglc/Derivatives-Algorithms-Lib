#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/math/aad/recording.hpp>
#include <dal/risk/quotehedge.hpp>

using Dal::Ccy_;
using Dal::Exception_;
using Dal::HedgeQuoteRisk;
using Dal::Matrix_;
using Dal::QuoteDv01_;
using Dal::QuoteHedge_;
using Dal::String_;
using Dal::Vector_;

namespace {
    const Ccy_ USD("USD");
    const Vector_<String_> QUOTES{"D1", "D5", "F1", "F5"};
    const QuoteDv01_<> PORTFOLIO{USD, QUOTES, {50., -20., 90., -45.}};

    Vector_<QuoteHedge_<>> Hedges() { return {{"Short", {USD, QUOTES, {40., 0., 10., 0.}}}, {"Long", {USD, QUOTES, {3., 30., 0., 20.}}}}; }

    Matrix_<> Weights() {
        Matrix_<> w(6, 4, 0.);
        for (int i = 0; i < 4; ++i)
            w(i, i) = 1.;
        w(4, 0) = w(4, 2) = w(5, 1) = w(5, 3) = 5.;
        return w;
    }
} // namespace

TEST(QuoteHedgeTest, TestWeightedHedgeAndResiduals) {
    const auto result = HedgeQuoteRisk(PORTFOLIO, Hedges(), Weights());
    ASSERT_EQ(result.positions_.size(), 2u);
    ASSERT_EQ(result.positions_[0].id_, "Short");
    ASSERT_NEAR(result.positions_[0].quantity_, -2.8492819309659687, 1.e-12);
    ASSERT_NEAR(result.positions_[1].quantity_, 1.298165366412192, 1.e-12);
    ASSERT_TRUE(result.stable_);
    ASSERT_EQ(result.residual_.currency_, USD);
    ASSERT_EQ(result.residual_.quotes_, QUOTES);
    ASSERT_NEAR(result.residual_.dv01_[1], 18.944960992365758, 1.e-10);
    ASSERT_NEAR(result.weighted_[4], 5. * (61.50718069034031 - 60.076781139402165), 1.e-10);
    ASSERT_NEAR(result.objective_, 8165.021562835152, 1.e-8);
}

TEST(QuoteHedgeTest, TestReoptimizeFreeHedgeWhenFirstHitsBound) {
    auto hedges = Hedges();
    hedges[0].lower_ = -2.;
    const auto result = HedgeQuoteRisk(PORTFOLIO, hedges, Weights());
    ASSERT_TRUE(result.positions_[0].atLower_);
    ASSERT_FALSE(result.positions_[0].atUpper_);
    ASSERT_DOUBLE_EQ(result.positions_[0].quantity_, -2.);
    ASSERT_NEAR(result.positions_[1].quantity_, 1.2468376175156948, 1.e-12);
    ASSERT_NEAR(result.objective_, 54302.48461754693, 1.e-8);
    ASSERT_TRUE(result.stable_);

    hedges[1].upper_ = 1.;
    const auto both = HedgeQuoteRisk(PORTFOLIO, hedges, Weights());
    ASSERT_TRUE(both.positions_[1].atUpper_);
    ASSERT_EQ(both.residual_.dv01_, Vector_<>({-27., 10., 70., -25.}));
    ASSERT_DOUBLE_EQ(both.objective_, 58204.);
}

TEST(QuoteHedgeTest, TestFixedQuantityAndRank) {
    auto hedges = Hedges();
    hedges[0].lower_ = hedges[0].upper_ = 0.;
    const auto result = HedgeQuoteRisk(PORTFOLIO, hedges, Weights());
    ASSERT_TRUE(result.positions_[0].atLower_);
    ASSERT_TRUE(result.positions_[0].atUpper_);
    ASSERT_NEAR(result.positions_[1].quantity_, 1.1259643314489178, 1.e-12);
    hedges[1].upper_ = hedges[1].lower_ = 2.;
    const auto locked = HedgeQuoteRisk(PORTFOLIO, hedges, Weights());
    ASSERT_DOUBLE_EQ(locked.positions_[1].quantity_, 2.);
    ASSERT_DOUBLE_EQ(locked.residual_.dv01_[1], 40.);
    hedges = Hedges();
    hedges[0].lower_ = 2.;
    hedges[0].upper_ = 1.;
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, Hedges(), Matrix_<>(1, 4, 1.)), Exception_);
    hedges = Hedges();
    hedges[1].unit_ = hedges[0].unit_;
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
}

TEST(QuoteHedgeTest, TestReleaseBoundWithWrongMultiplier) {
    const Vector_<String_> ids{"D", "F"};
    const QuoteDv01_<> risk{USD, ids, {-1., -3.}};
    // From zero the unconstrained direction first pins A at zero. With B capped, A must re-enter.
    const Vector_<QuoteHedge_<>> hedges{{"A", {USD, ids, {1., 0.}}, 0., 10.}, {"B", {USD, ids, {1., 1.}}, 0., .5}};
    Matrix_<> identity(2, 2, 0.);
    identity(0, 0) = identity(1, 1) = 1.;
    const auto result = HedgeQuoteRisk(risk, hedges, identity);
    ASSERT_NEAR(result.positions_[0].quantity_, .5, 1.e-12);
    ASSERT_TRUE(result.positions_[1].atUpper_);
    ASSERT_NEAR(result.objective_, 6.25, 1.e-12);
}

TEST(QuoteHedgeTest, TestRejectAmbiguousRiskOrInvalidDimensions) {
    auto hedges = Hedges();
    hedges[0].unit_.currency_ = Ccy_("EUR");
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    hedges = Hedges();
    std::swap(hedges[0].unit_.quotes_[0], hedges[0].unit_.quotes_[1]);
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    hedges = Hedges();
    hedges[0].id_ = hedges[1].id_;
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    hedges = Hedges();
    hedges[1].unit_.dv01_.pop_back();
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    auto p = PORTFOLIO;
    p.quotes_[1] = p.quotes_[0];
    ASSERT_THROW((void)HedgeQuoteRisk(p, Hedges(), Weights()), Exception_);
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, {}, Weights()), Exception_);
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, Hedges(), Matrix_<>(6, 3, 1.)), Exception_);
}

TEST(QuoteHedgeTest, TestRejectNonfiniteValuesAndEmptyBounds) {
    auto hedges = Hedges();
    const double inf = std::numeric_limits<double>::infinity();
    hedges[0].lower_ = inf;
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    hedges = Hedges();
    hedges[1].unit_.dv01_[1] = inf;
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, hedges, Weights()), Exception_);
    auto w = Weights();
    w(2, 3) = std::numeric_limits<double>::quiet_NaN();
    ASSERT_THROW((void)HedgeQuoteRisk(PORTFOLIO, Hedges(), w), Exception_);
    auto p = PORTFOLIO;
    p.dv01_[1] = 1.e200;
    ASSERT_THROW((void)HedgeQuoteRisk(p, Hedges(), Weights()), Exception_);
}

TEST(QuoteHedgeTest, TestRescalingInstrumentUnitsAndWeaklyActiveBound) {
    auto h = Hedges();
    for (double& x : h[1].unit_.dv01_)
        x *= 1.e-9;
    const auto r = HedgeQuoteRisk(PORTFOLIO, h, Weights());
    ASSERT_NEAR(r.positions_[1].quantity_ * 1.e-9, 1.298165366412192, 1.e-12);
    auto p = PORTFOLIO;
    p.dv01_.Fill(0.);
    h[1].lower_ = 0.;
    const auto weak = HedgeQuoteRisk(p, h, Weights());
    ASSERT_FALSE(weak.stable_);
    ASSERT_TRUE(weak.positions_[1].atLower_);
}

namespace {
    namespace AAD = Dal::AAD;
    const Vector_<> VALUES{50., -20., 90., -45., 40., 0., 10., 0., 3., 30., 0., 20.};

    template <class T_> Dal::QuoteHedgeResult_<T_> Solve(const Vector_<T_>& x, double lower) {
        const auto risk = [&](size_t i) -> QuoteDv01_<T_> { return {USD, QUOTES, {x[i], x[i + 1], x[i + 2], x[i + 3]}}; };
        const Vector_<QuoteHedge_<T_>> hedges{{"Short", risk(4), lower}, {"Long", risk(8)}};
        return HedgeQuoteRisk(risk(0), hedges, Weights());
    }

    template <class F_> void CheckDerivative(double lower, const F_& select) {
        AAD::RecordingScope_ recording;
        Vector_<AAD::Number_> x(VALUES.size());
        for (size_t i = 0; i < x.size(); ++i)
            recording.RegisterInput(x[i], VALUES[i]);
        recording.StartRecording();
        auto output = select(Solve(x, lower));
        recording.FinishRecording();
        ASSERT_NEAR(AAD::Value(output), select(Solve(VALUES, lower)), 1.e-9);
        AAD::Adjoint(output) = 1.;
        recording.Reverse();
        const double step = 1.e-4;
        for (size_t i = 0; i < x.size(); ++i) {
            auto up = VALUES, down = VALUES;
            up[i] += step;
            down[i] -= step;
            const double fd = (select(Solve(up, lower)) - select(Solve(down, lower))) / (2. * step);
            ASSERT_NEAR(AAD::Adjoint(x[i]), fd, 2.e-8 * std::max(1., std::abs(fd))) << "Input " << i;
        }
    }
} // namespace

TEST(QuoteHedgeTest, TestStableHedgeAdjointsAgainstReoptimization) {
    for (double lower : {-10., -2.}) {
        CheckDerivative(lower, [](const auto& r) { return r.positions_[0].quantity_; });
        CheckDerivative(lower, [](const auto& r) { return r.positions_[1].quantity_; });
        CheckDerivative(lower, [](const auto& r) { return r.residual_.dv01_[0]; });
        CheckDerivative(lower, [](const auto& r) { return r.objective_ / 10000.; });
    }
}

TEST(QuoteHedgeTest, TestRejectActiveSwitchPoint) {
    AAD::RecordingScope_ recording;
    Vector_<AAD::Number_> x(VALUES.size());
    for (size_t i = 0; i < x.size(); ++i)
        recording.RegisterInput(x[i], i < 4 ? 0. : VALUES[i]);
    recording.StartRecording();
    ASSERT_THROW((void)Solve(x, 0.), Exception_);
    recording.FinishRecording();
}

TEST(QuoteHedgeTest, TestPinnedQuantityCanSeedPassiveConstantRecording) {
    AAD::RecordingScope_ recording;
    recording.EnablePassiveConstants();
    Vector_<AAD::Number_> x(VALUES.size());
    for (size_t i = 0; i < x.size(); ++i)
        recording.RegisterInput(x[i], VALUES[i]);
    recording.StartRecording();
    auto pinned = Solve(x, -2.).positions_[0].quantity_;
    recording.FinishRecording();
    ASSERT_DOUBLE_EQ(AAD::Value(pinned), -2.);
    AAD::Adjoint(pinned) = 1.;
    recording.Reverse();
    for (const auto& value : x)
        ASSERT_DOUBLE_EQ(AAD::AdjointValue(value), 0.);
}
