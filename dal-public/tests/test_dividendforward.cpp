#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/assetcashflows.hpp>
#include <dal-public/src/curvedata.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 1, 5), HALF(TODAY.AddDays(180)), END(TODAY.AddDays(360));

    auto Curve() { return DiscountLogDFNew("discount", "USD", {TODAY, END.AddDays(90)}, {0., -0.05}); }
} // namespace

TEST(DividendForwardTest, TestExDateJumpAndPaymentAfterMaturity) {
    const Vector_<DividendEvent_> dividends{{TODAY, HALF, 5.}, {HALF, HALF.AddDays(30), 2.}, {END, END.AddDays(90), 1., 0.10}};
    const auto df = Curve();
    const auto result = PriceDividendForward(TODAY, END, 100., 90., dividends, *df);
    const double prepaid = 0.9 * (100. - 2. * (*df)(TODAY, HALF.AddDays(30))) - std::exp(-0.05);
    ASSERT_EQ(result.events_.size(), 2);
    ASSERT_EQ(result.events_[0].exDate_, HALF);
    ASSERT_NEAR(result.events_[0].before_, 100. * std::exp(0.02), 1e-12);
    ASSERT_NEAR(result.events_[1].after_, prepaid * std::exp(0.04), 1e-12);
    ASSERT_NEAR(result.forward_, prepaid * std::exp(0.04), 1e-12);
    ASSERT_NEAR(result.pv_, prepaid - 90. * std::exp(-0.04), 1e-12);
    ASSERT_NEAR(result.delta_, 0.9, 1e-14);
    ASSERT_NEAR(result.events_[0].cashSensitivity_, -0.9 * (*df)(TODAY, HALF.AddDays(30)), 1e-14);
    ASSERT_NEAR(result.events_[1].cashSensitivity_, -std::exp(-0.05), 1e-14);
}

TEST(DividendForwardTest, TestFutureExDatesAndMixedDividendRisk) {
    const auto df = Curve();
    Vector_<DividendEvent_> dividends{{HALF, HALF, 1., 0.05}, {END, END, 3., 0.1}, {END.AddDays(1), END.AddDays(1), 1000.}};
    const auto result = PriceDividendForward(TODAY, END, 100., 0., dividends, *df);
    ASSERT_EQ(result.events_.size(), 2);
    ASSERT_NEAR(result.delta_, 0.95 * 0.9, 1e-14);
    dividends[0].fraction_ += 1e-4;
    const auto bumped = PriceDividendForward(TODAY, END, 100., 0., dividends, *df);
    ASSERT_NEAR((bumped.pv_ - result.pv_) / 1e-4, result.events_[0].fractionSensitivity_, 1e-9);
    ASSERT_NEAR(PriceDividendForward(TODAY, END, 100., 0., {}, *df).pv_, 100., 1e-12);
}

TEST(DividendForwardTest, TestInvalidDatesAndJumps) {
    const auto df = Curve();
    ASSERT_THROW(PriceDividendForward(TODAY, END, 100., 0., {{HALF, TODAY, 1.}}, *df), Exception_);
    ASSERT_THROW(PriceDividendForward(TODAY, END, 100., 0., {{HALF, HALF, 1.}, {HALF, END, 2.}}, *df), Exception_);
    ASSERT_THROW(PriceDividendForward(TODAY, END, 100., 0., {{HALF, HALF, 150.}}, *df), Exception_);
    ASSERT_THROW(PriceDividendForward(TODAY, END, 100., 0., {{HALF, HALF, 1., 1.}}, *df), Exception_);
}
