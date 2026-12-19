#include <dal-public/src/assetcashflows.hpp>
#include <dal-public/src/curvedata.hpp>

#include "lab.hpp"

using namespace Dal;

namespace Lab {
    void Credit() {
        const auto two = TODAY.AddDays(730);
        const auto df = DiscountLogDFNew("usd", "USD", {TODAY, two}, {0., -0.08});
        const CdsSchedule_ schedule{TODAY, {END, two}, 0.4, true, 3};
        const auto curve = BootstrapCdsHazards(schedule, {{END, 0.01}, {two, 0.015}}, *df);
        const auto buyer = PriceCreditDefaultSwap(schedule, 1e6, 0.012, curve, *df);
        Report("hazard_year1", curve[0].hazard_);
        Report("hazard_year2", curve[1].hazard_);
        Check("survival_year2", buyer.periods_.back().survival_, std::exp(-curve[0].hazard_ - curve[1].hazard_));
        Check("par_spread", buyer.fairSpread_, 0.015);
        Report("spread_pv01", buyer.spreadPv01_);
        Check("buyer_pv", buyer.pv_, -30. * buyer.spreadPv01_, 1e-6);
    }

    void Inflation() {
        const Date_ today(2027, 12, 15), end(2028, 2, 15);
        const auto df = DiscountLogDFNew("usd", "USD", {today, end}, {0., std::log(0.98)});
        const ZeroCouponInflationSwap_ trade{Date_(2026, 2, 15), end, end, 3, false, 2., 1000., 0.03};
        const Vector_<CpiMonth_> months{{Date_(2025, 11, 1), DateTime_(Date_(2025, 12, 15)), 100., {}},
                                        {Date_(2027, 11, 1), DateTime_(today, 10), 108., 105.}};
        const auto before = PriceZeroCouponInflationSwap(trade, DateTime_(today, 9), months, *df);
        const auto after = PriceZeroCouponInflationSwap(trade, DateTime_(today, 10), months, *df);
        Check("forecast_pv", before.pv_, 980. * (1.05 - 1.03 * 1.03));
        Check("published_pv", after.pv_, 980. * (1.08 - 1.03 * 1.03));
        Check("release_change", after.pv_ - before.pv_, 3. * before.months_.back().sensitivity_);
    }

    void Dividends() {
        const auto pay = END.AddDays(90);
        const auto df = DiscountLogDFNew("usd", "USD", {TODAY, pay}, {0., -0.05 * 455 / 365});
        const Vector_<DividendEvent_> events{{MID, MID.AddDays(30), 2.}, {END, pay, 1., 0.10}};
        const auto result = PriceDividendForward(TODAY, END, 100., 90., events, *df);
        const auto prepaid = 0.9 * (100. - 2. * (*df)(TODAY, MID.AddDays(30))) - (*df)(TODAY, pay);
        Check("dividend_forward", result.forward_, prepaid * std::exp(0.05));
        Check("dividend_pv", result.pv_, prepaid - 90. * std::exp(-0.05));
        Check("dividend_delta", result.delta_, 0.9);
        Check("first_cash_risk", result.events_.front().cashSensitivity_, -0.9 * (*df)(TODAY, MID.AddDays(30)));
    }
} // namespace Lab
