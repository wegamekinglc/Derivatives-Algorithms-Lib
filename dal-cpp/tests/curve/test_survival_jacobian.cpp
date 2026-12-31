#include <gtest/gtest.h>

#include <cmath>

#include <dal/curve/survivaljacobian.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/statistics.hpp>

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

namespace {
    struct CdsFixture_ {
        Date_ today_{2026, 1, 5};
        DiscountLogDF_ discount_{"disc", "EUR", {Date_(2026, 1, 5), Date_(2026, 1, 5).AddDays(1825)}, {0.0, -0.025 * 5.0},
                                 DayBasis_("ACT_365F"), LogDfScheme_::Value_::LOG_LINEAR};
        Vector_<Date_> premiumDates_;
        Vector_<CdsQuote_> quotes_;
        CdsSchedule_ schedule_;

        CdsFixture_() {
            const Date_ y5 = today_.AddDays(1825);
            for (int q = 1; q <= 20; ++q)
                premiumDates_.push_back(today_.AddDays(q * 91));
            premiumDates_.back() = y5;
            quotes_ = {{premiumDates_[3], 0.0120}, {premiumDates_[7], 0.0165}, {premiumDates_[11], 0.0210}, {premiumDates_[19], 0.0260}};
            schedule_ = {today_, premiumDates_, 0.4, true, 0};
        }
    };

    void AssertLowerTriangularAndMatchesFd(const CdsFixture_& fx, const Dal::CdsHazardJacobian_& jac) {
        for (int i = 0; i < jac.dHazardDSpread_.Rows(); ++i)
            for (int j = i + 1; j < jac.dHazardDSpread_.Cols(); ++j)
                ASSERT_DOUBLE_EQ(jac.dHazardDSpread_(i, j), 0.0);

        const double h = 1e-6;
        for (size_t j = 0; j < fx.quotes_.size(); ++j) {
            auto upQuotes = fx.quotes_;
            auto dnQuotes = fx.quotes_;
            upQuotes[j].spread_ += h;
            dnQuotes[j].spread_ -= h;
            const auto hUp = BootstrapCdsHazards(fx.schedule_, upQuotes, fx.discount_);
            const auto hDn = BootstrapCdsHazards(fx.schedule_, dnQuotes, fx.discount_);
            for (size_t i = 0; i < fx.quotes_.size(); ++i) {
                const double fd = (hUp[i].hazard_ - hDn[i].hazard_) / (2.0 * h);
                ASSERT_NEAR(jac.dHazardDSpread_(static_cast<int>(i), static_cast<int>(j)), fd, 1e-8 * std::max(1.0, std::abs(fd)));
            }
        }
    }

    void AssertZeroQuotePvs(const CdsFixture_& fx, const Dal::CdsHazardJacobian_& jac) {
        for (const auto& q : fx.quotes_) {
            Vector_<Date_> subDates;
            for (const auto& d : fx.premiumDates_)
                if (d <= q.maturity_)
                    subDates.push_back(d);
            const CdsSchedule_ subSchedule{fx.today_, subDates, 0.4, true, 0};
            const auto val = PriceCreditDefaultSwap(subSchedule, 1.0, q.spread_, jac.hazards_, fx.discount_);
            ASSERT_NEAR(val.pv_, 0.0, 1e-12);
        }
    }
} // namespace

TEST(SurvivalJacobianTest, TestCdsHazardJacobianMatchesFiniteDifferenceAndIsLowerTriangular) {
    const CdsFixture_ fx;
    const auto statsBefore = Dal::AAD::SweepStatistics();
    const auto jac = BootstrapCdsHazardJacobian(fx.schedule_, fx.quotes_, fx.discount_);
    const auto statsAfter = Dal::AAD::SweepStatistics();
    const auto baseHazards = BootstrapCdsHazards(fx.schedule_, fx.quotes_, fx.discount_);

    if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
        ASSERT_TRUE(jac.usedCompiledJit_);
        ASSERT_GT(statsAfter.jit_, statsBefore.jit_);
    }

    ASSERT_EQ(jac.hazards_.size(), fx.quotes_.size());
    ASSERT_EQ(jac.dHazardDSpread_.Rows(), static_cast<int>(fx.quotes_.size()));
    ASSERT_EQ(jac.dHazardDSpread_.Cols(), static_cast<int>(fx.quotes_.size()));
    for (size_t i = 0; i < fx.quotes_.size(); ++i) {
        ASSERT_EQ(jac.hazards_[i].through_, baseHazards[i].through_);
        ASSERT_NEAR(jac.hazards_[i].hazard_, baseHazards[i].hazard_, 1e-13);
    }
    AssertLowerTriangularAndMatchesFd(fx, jac);
    AssertZeroQuotePvs(fx, jac);
}

TEST(SurvivalJacobianTest, TestCompiledJitMatchesAadetFallback) {
    const CdsFixture_ fx;
    const auto jacDefault = BootstrapCdsHazardJacobian(fx.schedule_, fx.quotes_, fx.discount_);

    Dal::AAD::EngineScope_ aadetScope("AADET");
    const auto jacAadet = BootstrapCdsHazardJacobian(fx.schedule_, fx.quotes_, fx.discount_);
    ASSERT_FALSE(jacAadet.usedCompiledJit_);

    for (int i = 0; i < jacDefault.dHazardDSpread_.Rows(); ++i) {
        ASSERT_NEAR(jacDefault.hazards_[static_cast<size_t>(i)].hazard_, jacAadet.hazards_[static_cast<size_t>(i)].hazard_, 1e-14);
        for (int j = 0; j < jacDefault.dHazardDSpread_.Cols(); ++j)
            ASSERT_NEAR(jacDefault.dHazardDSpread_(i, j), jacAadet.dHazardDSpread_(i, j), 1e-12);
    }
}
