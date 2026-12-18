#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/assetcashflows.hpp>
#include <dal-public/src/curvedata.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 1, 5), YEAR(TODAY.AddDays(365)), END(TODAY.AddDays(730));

    auto Curve(double rate) { return DiscountLogDFNew("discount", "USD", {TODAY, END}, {0.0, -2.0 * rate}); }
} // namespace

TEST(CreditDefaultSwapTest, TestSurvivalProtectionAndPremiumLegs) {
    const CdsSchedule_ deal{TODAY, {YEAR, END}, 0.4, false, 0};
    const auto value = PriceCreditDefaultSwap(deal, 100., 0.01, {{YEAR, 0.1}, {END, 0.2}}, *Curve(0.0));
    ASSERT_EQ(value.periods_.size(), 2);
    ASSERT_NEAR(value.periods_[0].survival_, std::exp(-0.1), 1e-13);
    ASSERT_NEAR(value.periods_[1].defaultProbability_, std::exp(-0.1) - std::exp(-0.3), 1e-13);
    const double annuity = 100. * (std::exp(-0.1) + std::exp(-0.3)) * 365. / 360.;
    ASSERT_NEAR(value.protectionPv_, 60. * (1. - std::exp(-0.3)), 1e-12);
    ASSERT_NEAR(value.premiumAnnuity_, annuity, 1e-11);
    ASSERT_NEAR(value.pv_, value.protectionPv_ - 0.01 * annuity, 1e-12);
    ASSERT_NEAR(value.spreadPv01_, -annuity * 1e-4, 1e-14);
    ASSERT_EQ(value.periods_[1].accruedAnnuity_, 0.0);
}

TEST(CreditDefaultSwapTest, TestDefaultAccrualAndSettlementLagAcrossHazardBoundary) {
    const CdsSchedule_ deal{TODAY, {TODAY.AddDays(2)}, 0.25, true, 3};
    const auto df = Curve(0.04);
    const auto value = PriceCreditDefaultSwap(deal, 360., 0.01, {{TODAY.AddDays(1), 0.365}, {END, 0.73}}, *df);
    const double first = -std::expm1(-0.001) * (*df)(TODAY, TODAY.AddDays(4));
    const double second = std::exp(-0.001) * -std::expm1(-0.002) * (*df)(TODAY, TODAY.AddDays(5));
    ASSERT_NEAR(value.protectionPv_, 270. * (first + second), 1e-14);
    ASSERT_NEAR(value.periods_[0].accruedAnnuity_, first + 2. * second, 1e-15);
    ASSERT_NEAR(value.premiumAnnuity_, first + 2. * second + 2. * std::exp(-0.003) * (*df)(TODAY, TODAY.AddDays(2)), 1e-14);
}

TEST(CreditDefaultSwapTest, TestBootstrapNestedMaturitiesRepricesAndRecoversZeroIntensity) {
    const CdsSchedule_ full{TODAY, {TODAY.AddDays(180), YEAR, END}, 0.4, true, 2};
    const auto df = Curve(0.03);
    for (const double first : {0.0, 0.025}) {
        const Vector_<HazardPillar_> known{{YEAR, first}, {END, 0.04}};
        auto one = full;
        one.premiumDates_.pop_back();
        const double shortSpread = PriceCreditDefaultSwap(one, 1., 0., known, *df).fairSpread_;
        const double longSpread = PriceCreditDefaultSwap(full, 1., 0., known, *df).fairSpread_;
        const auto fitted = BootstrapCdsHazards(full, {{YEAR, shortSpread}, {END, longSpread}}, *df);
        ASSERT_EQ(fitted.size(), 2);
        ASSERT_EQ(fitted[0].through_, YEAR);
        ASSERT_NEAR(fitted[0].hazard_, first, 1e-11);
        ASSERT_NEAR(fitted[1].hazard_, 0.04, 1e-11);
        ASSERT_NEAR(PriceCreditDefaultSwap(full, 1., longSpread, fitted, *df).pv_, 0., 1e-12);
    }
}

TEST(CreditDefaultSwapTest, TestRejectInvalidScheduleAndUnattainableQuotes) {
    const auto df = Curve(0.);
    CdsSchedule_ deal{TODAY, {YEAR, END}};
    ASSERT_THROW(BootstrapCdsHazards(deal, {{END, 250.}}, *df), Exception_);
    ASSERT_THROW(BootstrapCdsHazards(deal, {{YEAR, 0.1}, {END, 0.}}, *df), Exception_);
    ASSERT_THROW(BootstrapCdsHazards(deal, {{YEAR.AddDays(-1), 0.01}, {END, 0.02}}, *df), Exception_);
    ASSERT_THROW(BootstrapCdsHazards(deal, {{YEAR, 0.01}}, *df), Exception_);
    ASSERT_THROW(PriceCreditDefaultSwap(deal, 1., 0., {{YEAR, 0.}}, *df), Exception_);
    ASSERT_THROW(PriceCreditDefaultSwap(deal, 1., 0., {{END, -1.}}, *df), Exception_);
    deal.premiumDates_ = {YEAR, YEAR};
    ASSERT_THROW(PriceCreditDefaultSwap(deal, 1., 0., {{END, 0.}}, *df), Exception_);
}

TEST(CreditDefaultSwapTest, TestFlatSurvivalAfterFirstPillarAndSpreadRisk) {
    const CdsSchedule_ deal{TODAY, {YEAR, END}, 0.4, true, 1};
    const auto df = Curve(0.02);
    const Vector_<HazardPillar_> hazard{{YEAR, 0.03}, {END, 0.}};
    const auto base = PriceCreditDefaultSwap(deal, 100., 0.01, hazard, *df);
    const auto bumped = PriceCreditDefaultSwap(deal, 100., 0.0101, hazard, *df);
    ASSERT_NEAR(bumped.pv_ - base.pv_, base.spreadPv01_, 1e-14);
    const auto& first = base.periods_[0];
    const double shortSpread = first.protectionPv_ / (first.scheduledAnnuity_ + first.accruedAnnuity_);
    const auto fitted = BootstrapCdsHazards(deal, {{YEAR, shortSpread}, {END, base.fairSpread_}}, *df);
    ASSERT_NEAR(fitted[1].hazard_, 0., 1e-13);
}
