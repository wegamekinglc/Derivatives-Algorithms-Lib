# Credit, inflation and discrete dividends

The [public C++ functions](../dal-public/src/assetcashflows.hpp) use explicit
dates and a discount curve supplied by the caller. Pass rates as decimals,
amounts in the curve currency and dates already adjusted to the contract's
calendar. The functions return present values and input sensitivities in
that currency. They do not build calendars or infer market conventions.

## Credit default swap

```cpp
using namespace Dal;
const Date_ today(2026, 1, 5);
const auto one = today.AddDays(365);
const auto two = today.AddDays(730);
const auto usd = DiscountLogDFNew("usd", "USD", {today, two}, {0., -0.08});
CdsSchedule_ schedule{today, {one, two}, 0.4, true, 3};
const auto hazards = BootstrapCdsHazards(schedule, {{one, 0.01}, {two, 0.015}}, *usd);
const auto buyer = PriceCreditDefaultSwap(schedule, 1000000., 0.012, hazards, *usd);
```

Include [curvedata.hpp](../dal-public/src/curvedata.hpp) for the curve builder.
Protection and premium accrual both start on the valuation date. Each
annualized intensity applies through its pillar date, inclusive. Survival
over a day is $\exp(-h/365)$. A default occurs at the end of the day.
The protection payment is the notional times one minus recovery. Accrued
premium, when enabled, includes the default day. Both payments settle
after the supplied calendar-day delay. A surviving name pays the scheduled
ACT/360 premium at the coupon date.

`periods_` splits the notional-weighted annuity into scheduled and accrued
parts and gives unconditional default probability, closing survival and
protection PV. The protection buyer receives protection PV less spread
times annuity. `spreadPv01_` is the signed change for one basis point of
contractual spread with hazards held fixed.

Calibration uses par spreads on nested prefixes of one schedule. Quote
dates must increase and end on the last premium. The solver holds previous
pillars fixed and solves for a nonnegative intensity on each new interval.
It rejects unattainable quotes. This daily model excludes upfront amounts,
seasoned accrual and standard settlement adjustments beyond the specified
delay. See [CDS tests](../dal-public/tests/test_creditdefaultswap.cpp).

## Zero-coupon inflation swap

`PriceZeroCouponInflationSwap` values the inflation receiver. Supply an
ordered monthly table keyed by the first of the month. Each entry has a
publication time and separate optional fixing and forecast. At or after
publication the fixing is required. Earlier valuations require a forecast,
even if a later fixing is available. Use the same time zone throughout.

Subtract the lag in whole months from the observation month. With linear
interpolation, the weight of the following CPI month is the elapsed days
before the observation date divided by the days in the original observation
month. On the first day only one CPI month is required.

For indices $I_0,I_T$, notional $N$, supplied compounding term $y$, strike
$K$ and payment discount $D$, PV is $ND[I_T/I_0-(1+K)^y]$. The result
includes the annual break-even rate, the fixed-rate derivative times
$10^{-4}$ and the PV derivative per index point of each used month.
A month shared by both observations contributes once. The report
identifies published inputs separately so callers can exclude realized
fixings from forecast risk. See [publication and overlap tests](../dal-public/tests/test_inflation.cpp).

## Equity forward with discrete dividends

`PriceDividendForward` values a long forward per share. Supply spot already
ex any dividends on the valuation date. Events have distinct increasing
ex-dates and payment dates on or after their ex-dates. Only ex-dates after
valuation through maturity contribute. A payment can follow maturity.

Start prepaid value $V$ at spot. For each ex-date apply the proportional
reduction $q$ to the pre-jump level, then subtract the discounted cash
amount $C$ due on payment date $p$.

$$
V_{after} = (1-q)V_{before} - C D(p).
$$

The ex-date levels in `events_` divide the corresponding prepaid values
by the ex-date discount. Nonpositive post-jump levels are rejected.
The forward is $V/D(T)$ and PV is $V-KD(T)$. Delta and each cash and
fraction sensitivity are PV derivatives. All subsequent proportional
reductions scale the earlier event sensitivities. This deterministic
carry calculation assumes no additional continuous yield. See the
[dividend tests](../dal-public/tests/test_dividendforward.cpp).
