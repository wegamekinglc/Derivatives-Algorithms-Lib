#include <gtest/gtest.h>

#include <cmath>

#include <dal/curve/survivaljacobian.hpp>
#include <dal/curve/yclogdf.hpp>

using Dal::BootstrapCdsHazardJacobian;
using Dal::BootstrapCdsHazards;
using Dal::CdsQuote_;
using Dal::CdsSchedule_;
using Dal::Date_;
using Dal::DayBasis_;
using Dal::DiscountLogDF_;
using Dal::LogDfScheme_;
using Dal::PriceCreditDefaultSwap;
using Dal::Vector_;

TEST(SurvivalJacobianTest, TestCdsHazardJacobianMatchesFiniteDifferenceAndIsLowerTriangular) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const Date_ y5 = today.AddDays(1825);

    const DiscountLogDF_ discount("disc", "EUR", {today, y5}, {0.0, -0.025 * 5.0}, DayBasis_("ACT_365F"), LogDfScheme_::Value_::LOG_LINEAR);

    Vector_<Date_> premiumDates;
    for (int q = 1; q <= 20; ++q)
        premiumDates.push_back(today.AddDays(q * 91));
    premiumDates.back() = y5;
    // Ensure quote maturities exist on the premium schedule.
    const Vector_<Date_> maturities{premiumDates[3], premiumDates[7], premiumDates[11], premiumDates[19]};
    const Vector_<CdsQuote_> quotes{
        {maturities[0], 0.0120},
        {maturities[1], 0.0165},
        {maturities[2], 0.0210},
        {maturities[3], 0.0260},
    };
    const CdsSchedule_ schedule{today, premiumDates, 0.4, true, 0};

    const auto jac = BootstrapCdsHazardJacobian(schedule, quotes, discount);
    const auto baseHazards = BootstrapCdsHazards(schedule, quotes, discount);

    ASSERT_EQ(jac.hazards_.size(), quotes.size());
    ASSERT_EQ(jac.dHazardDSpread_.Rows(), static_cast<int>(quotes.size()));
    ASSERT_EQ(jac.dHazardDSpread_.Cols(), static_cast<int>(quotes.size()));

    for (size_t i = 0; i < quotes.size(); ++i) {
        ASSERT_EQ(jac.hazards_[i].through_, baseHazards[i].through_);
        ASSERT_NEAR(jac.hazards_[i].hazard_, baseHazards[i].hazard_, 1e-13);
    }

    // Strict lower-triangular structure (later quotes cannot affect earlier bootstrapped hazard pillars).
    for (int i = 0; i < jac.dHazardDSpread_.Rows(); ++i)
        for (int j = i + 1; j < jac.dHazardDSpread_.Cols(); ++j)
            ASSERT_DOUBLE_EQ(jac.dHazardDSpread_(i, j), 0.0);

    // Every lower-triangular entry matches central finite-difference bump on BootstrapCdsHazards.
    const double h = 1e-6;
    for (size_t j = 0; j < quotes.size(); ++j) {
        auto upQuotes = quotes;
        auto dnQuotes = quotes;
        upQuotes[j].spread_ += h;
        dnQuotes[j].spread_ -= h;
        const auto hUp = BootstrapCdsHazards(schedule, upQuotes, discount);
        const auto hDn = BootstrapCdsHazards(schedule, dnQuotes, discount);
        for (size_t i = 0; i < quotes.size(); ++i) {
            const double fd = (hUp[i].hazard_ - hDn[i].hazard_) / (2.0 * h);
            ASSERT_NEAR(jac.dHazardDSpread_(static_cast<int>(i), static_cast<int>(j)), fd, 1e-8 * std::max(1.0, std::abs(fd)));
        }
    }

    // Verify self-consistency: pricing each quote with the bootstrapped hazards produces zero PV.
    for (const auto& q : quotes) {
        Vector_<Date_> subDates;
        for (const auto& d : premiumDates)
            if (d <= q.maturity_)
                subDates.push_back(d);
        const CdsSchedule_ subSchedule{today, subDates, 0.4, true, 0};
        const auto val = PriceCreditDefaultSwap(subSchedule, 1.0, q.spread_, jac.hazards_, discount);
        ASSERT_NEAR(val.pv_, 0.0, 1e-12);
    }
}
