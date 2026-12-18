#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/assetcashflows.hpp>
#include <dal-public/src/curvedata.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2027, 12, 15), END(2028, 2, 15);
    const DateTime_ RELEASE(TODAY, 10);
    const ZeroCouponInflationSwap_ SWAP{Date_(2026, 2, 15), END, END, 3, false, 2., 1000., 0.03};

    auto Curve() { return DiscountLogDFNew("discount", "USD", {TODAY, END}, {0., std::log(0.98)}); }

    Vector_<CpiMonth_> Months() {
        return {{Date_(2025, 11, 1), DateTime_(Date_(2025, 12, 15)), 100., {}},
                {Date_(2027, 11, 1), RELEASE, 108., 105.}};
    }
} // namespace

TEST(InflationSwapTest, TestPublicationSwitchAndCompoundedStrike) {
    const auto months = Months();
    const auto before = PriceZeroCouponInflationSwap(SWAP, DateTime_(TODAY, 9), months, *Curve());
    ASSERT_EQ(before.startIndex_, 100.);
    ASSERT_EQ(before.endIndex_, 105.);
    ASSERT_EQ(before.months_.size(), 2);
    ASSERT_TRUE(before.months_[0].published_);
    ASSERT_FALSE(before.months_[1].published_);
    ASSERT_NEAR(before.pv_, 980. * (1.05 - 1.03 * 1.03), 1e-12);
    ASSERT_NEAR(before.fixedRatePv01_, -980. * 2. * 1.03 * 1e-4, 1e-14);
    const auto after = PriceZeroCouponInflationSwap(SWAP, RELEASE, months, *Curve());
    ASSERT_TRUE(after.months_[1].published_);
    ASSERT_EQ(after.endIndex_, 108.);
    ASSERT_NEAR(after.fairRate_, std::sqrt(1.08) - 1., 1e-14);
    ASSERT_NEAR(after.pv_ - before.pv_, 29.4, 1e-12);
}

TEST(InflationSwapTest, TestLeapMonthInterpolationAndOverlappingSensitivity) {
    const ZeroCouponInflationSwap_ deal{Date_(2028, 2, 1), END, END, 3, true, 0.04, 100., 0.};
    auto months = Months();
    months.push_back({Date_(2027, 12, 1), DateTime_(Date_(2028, 1, 15)), {}, 110.});
    const auto df = Curve();
    const auto value = PriceZeroCouponInflationSwap(deal, RELEASE, months, *df);
    ASSERT_EQ(value.startIndex_, 108.);
    ASSERT_NEAR(value.endIndex_, 108. + 2. * 14. / 29., 1e-12);
    ASSERT_EQ(value.months_.size(), 2);
    ASSERT_EQ(value.months_[0].month_, months[1].month_);
    const double h = 0.001;
    *months[1].fixing_ += h;
    const double up = PriceZeroCouponInflationSwap(deal, RELEASE, months, *df).pv_;
    *months[1].fixing_ -= 2. * h;
    const double down = PriceZeroCouponInflationSwap(deal, RELEASE, months, *df).pv_;
    ASSERT_NEAR(value.months_[0].sensitivity_, (up - down) / (2. * h), 1e-10);
    ASSERT_NEAR(value.months_[1].sensitivity_, 98. / 108. * 14. / 29., 1e-14);
}

TEST(InflationSwapTest, TestMissingInputsNeverFallBackAcrossPublication) {
    auto months = Months();
    const auto df = Curve();
    months[1].fixing_.reset();
    ASSERT_THROW(PriceZeroCouponInflationSwap(SWAP, RELEASE, months, *df), Exception_);
    months = Months();
    months[1].forecast_.reset();
    ASSERT_THROW(PriceZeroCouponInflationSwap(SWAP, DateTime_(TODAY, 9), months, *df), Exception_);
    auto swap = SWAP;
    swap.interpolate_ = true;
    ASSERT_THROW(PriceZeroCouponInflationSwap(swap, RELEASE, months, *df), Exception_);
    months[1].month_ = months[0].month_;
    ASSERT_THROW(PriceZeroCouponInflationSwap(SWAP, RELEASE, months, *df), Exception_);
}
