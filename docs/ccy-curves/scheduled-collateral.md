# Scheduled changes of cash collateral

A cross-currency swap can specify a change of cash collateral agreement on
a known date. The [C++ example](../../dal-cpp/examples/curves/xccy_cash_switch/xccy_cash_switch.cpp)
prices the same final exchange with USD collateral for the first 180 days
and GBP collateral thereafter. Each agreement supplies an effective USD
discount curve and an effective EUR discount curve.

## Discount one currency at a time

For payment currency $X$, valuation date $t$, switch date $s$ and payment
date $T>s$, the deterministic discount factor is

$$
D_X(t,T) = D_X^{\mathrm{old}}(t,s) D_X^{\mathrm{new}}(s,T)
         = D_X^{\mathrm{old}}(t,s)
           \frac{D_X^{\mathrm{new}}(t,T)}{D_X^{\mathrm{new}}(t,s)}.
$$

Only the old agreement contributes through $s$. The new agreement starts
accruing at $s$. In particular, a payment on $s$ has zero sensitivity to
the new rates. At a valuation on $s$, the old curves are no longer needed.
This implements the deterministic case in Marc Henrard, *Interest Rate
Modelling in the Multi-Curve Framework*, second edition, §6.5.2.

For several changes, multiply the factors over successive intervals. The
book stores the cumulative factor at each remaining interval start. Each
query locates the payment interval by binary search and computes its
remaining factor. The same factors determine the payment-date FX forward
and the discounting of principal, coupons and unsettled resets.

## Build the market

```cpp
const XccyCashCollateral_ usd(Ccy_("USD"), "OLD"), gbp(Ccy_("GBP"), "NEW");
const XccyCashSchedule_ schedule({{today, change, usd}, {change, lastPayment, gbp}});
const auto& route = schedule.Collateral();
terms.cashCollateral_ = route;

XccyCashCurveBook_<> inputs;
inputs.AddDiscount(usd, usdUnderUsd);
inputs.AddDiscount(usd, eurUnderUsd);
inputs.AddDiscount(gbp, usdUnderGbp);
inputs.AddDiscount(gbp, eurUnderGbp);
auto book = inputs.Scheduled(schedule, terms.pair_, today);
book.AddProjection(route, PeriodLength_("3M"), usdForecast);
book.AddProjection(route, PeriodLength_("3M"), eurForecast);
const auto market = book.Bind(route, terms.pair_, DateTime_(today), 1.10);
```

- Supply one or more consecutive, nonempty periods in date order. Include
  the valuation date and cover the final **payment** date, including any
  lag. The final endpoint is admissible for settlement. An agreement may
  recur. Periods cannot contain another schedule.
- For every remaining period, supply both payment currencies under the
  corresponding [cash agreement](cash-collateral.md). A separate basis
  adjustment would count the basis twice. Add the required projections
  directly to the scheduled book. The caller supplies forecasts consistent
  with the full contract. Discount switching alone does not determine them.
- The scheduled book retains its input curve handles. Keep it alive while
  using the bound view. Rebuild it after changing rates or the valuation
  date. Use a new schedule and reprice to move a switch date.

## Script replay and risk

Use `route.Agreement()` as the discount route in `NewXccyScriptInstrument`
and pass `route` to `XccyCashScriptContext`. The existing
[`dal.xccy-cash/1` script](cash-collateral.md#script-execution) stores the
initial collateral currency and a canonical `SWITCH/1` route with every
start date, currency and agreement ID followed by the final end date.
Use `XccyCashSchedule_::FromRoute` to recover the periods after JSON reload.
An ordinary agreement ID cannot contain a slash. A shifted date or a
different agreement fails the source and market identity checks.

The native pricer, fast evaluator, interpreter and bytecode accept
`XccyCashCurveBook_<AAD::Number_>`. Construct active curves and the scheduled
book inside the recording to include risk from completed intervals between
valuation and payment. Contract dates and agreement IDs are discrete.
This core C++ path covers predetermined switches with supplied curves.
Collateral choice, stochastic spread convexity and compensation for changes
to existing trades are outside its scope.

## Run and interpret the example

```bash
cmake --build build/Release-linux --target xccy_cash_switch
ctest --test-dir build/Release-linux -R '^xccy_cash_switch$' -V
```

The swap pays USD 1.1 million and receives EUR 1 million on 4 November 2027.
The example moves the valuation date to vary days to payment, always
switching on day 180. Zero 3M projections on both legs isolate principal.
Spot is 1.10 USD per EUR. The old USD and EUR rates are 4.20% and 3.00%,
and the new rates are 4.00% and 2.50%. Rates are continuously compounded
on ACT/365F. Each risk column reports the first-order change in USD for
a +1 bp move of just that curve.

| Days | Forward USD/EUR | PV USD | Old USD | Old EUR | New USD | New EUR |
|---:|---:|---:|---:|---:|---:|---:|
| 179 | 1.1064925099 | 6,360.15 | +52.85 | −53.16 | 0 | 0 |
| 180 | 1.1065288883 | 6,395.05 | +53.13 | −53.45 | 0 | 0 |
| 181 | 1.1065743631 | 6,438.89 | +53.13 | −53.45 | +0.30 | −0.30 |
| 365 | 1.1149736003 | 14,372.29 | +52.07 | −52.78 | +53.51 | −54.24 |

The USD rate sensitivities are positive because the USD amount is paid.
The EUR amount is received, so a higher EUR rate reduces its present value.
