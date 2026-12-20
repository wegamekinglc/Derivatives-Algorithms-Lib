# Explain portfolio P&L across two closes

The [rate_portfolio_pnl example](../../dal-cpp/examples/curves/rate_portfolio_pnl/rate_portfolio_pnl.cpp)
reconciles a **646.717447 USD loss** from December 3 to December 4, 2029.
The largest movement comes from a short basis position whose two rates
fix on December 4. A rise in the quoted term rate offsets part of that loss.

With core examples enabled, run the example from the workspace root.

```bash
cmake --build build/Release-linux --target rate_portfolio_pnl
ctest --test-dir build/Release-linux -R '^rate_portfolio_pnl$' -V
```

To check the accounting and input constraints separately, enable
`DAL_CPP_BUILD_TESTS` and build the binary that registers the
[P&L tests](../../dal-cpp/tests/curve/test_ratepnl.cpp).

```bash
cmake --build build/Release-linux --target dal_cpp_tests
ctest --test-dir build/Release-linux -R '^RatePnlTest\.' --no-tests=error --output-on-failure
```

## Reconcile the marks and cash

The example uses one USD collateral agreement. An outright coupon has
opening and closing marks of −2,040 and −1,555 USD. The short position
pays half the net amount of a 10 million USD basis coupon. Its two
published rates are 4.50% and 3.90% and its strike is 0.30%.
A third coupon pays 250 USD on December 4. A new coupon costs 90 USD
and closes at a model value of 101.124667 USD.

| Account                              | USD           |
|--------------------------------------|--------------:|
| Opening value                        | −1,934.048255 |
| Closing value excluding settled cash | −2,740.765702 |
| Cash received at the close           |   +250.000000 |
| Entry cost paid                      |     90.000000 |

Closing value plus cash, less entry cost and opening value, gives the net
P&L. The attribution computes the first-order residual separately, so
summing the rows below provides a check on that accounting.

| Contribution  | USD             |
|---------------|----------------:|
| Time          |       −0.220294 |
| Interpolation |      +76.300006 |
| Fixing        |   −1,142.837888 |
| Quote delta   |     +407.312664 |
| Price capture |       +1.606902 |
| New trades    |      +11.124667 |
| Residual      |       −0.003506 |
| **Total**     | **−646.717447** |

## Build a forward market on the closing dates

Each snapshot uses a [joint fit](meeting-turn-fit.md) to two single-period
overnight rates and one simple term rate. The break between overnight
forward levels moves from December 18 to December 19. Even with no market
surprise, moving this break can change a coupon value.

1. Divide the opening model value by the opening discount factor to the
   closing date. The difference from opening model value is **time**.
2. Price each closing benchmark on the opening curves. For an ACT/360
   period of `n` days and discount or projection factor `F`, the synthetic
   quote is `(1/F − 1) × 360/n`. Fit the closing grid to these rates and
   forecast that day's fixings. The difference from the rolled value is
   **interpolation**.
3. Replace those forecasts with published fixings on the same synthetic
   curves. This gives **fixing**. Earlier observations remain historical.
4. Use AADET to differentiate the held portfolio after fixing at the
   synthetic quotes. Multiply each signed sensitivity per positive bp by
   the closing rate less its synthetic rate in bp. Sum to obtain **quote
   delta**. Reprice on actual closing quotes and subtract the synthetic
   post-fixing value and delta to measure the **residual**.
5. **Price capture** is the closing mark premium over model less the
   opening premium for held positions. **New trades** contribute their
   closing value or settlement cash less signed entry cost.

| Quote  | Open bp | Synthetic bp | Close bp | Move bp   | USD/bp     | USD         |
|--------|--------:|-------------:|---------:|----------:|-----------:|------------:|
| OIS15  |     410 |   406.939816 |      411 | +4.060184 | −35.387594 | −143.680130 |
| OIS45  |     380 |   378.976841 |      377 | −1.976841 | +35.315199 |  −69.812547 |
| Term31 |     420 |   418.516445 |      426 | +7.483555 | +82.955941 | +620.805342 |

## Use the C++ API

[ExplainTermPnl](../../dal-cpp/dal/curve/ratepnl.hpp) takes a `TermPnlRoutes_`
value for the collateral, base and spread-linked [term routes](term-projection-keys.md),
two `EventRateSnapshot_` values, positions and an explicit `MarketFixingSnapshot_`
handle.
Each curve pair starts on its snapshot date. Supply annual decimal
quotes in each snapshot's period order. The opening curves must cover the
closing benchmarks. The result follows the closing identifiers and order.

Each `TermPnlPosition_` has a unique identifier and a signed quantity.
Optional marks and costs are amounts for the entire signed position.
An entry cost of zero still identifies a new trade. Omit the entry cost
for held positions and the opening mark for new trades. Leave the closing
mark empty for payments due at the close.

The native term book values the scenarios. Quote risk uses the same
coupon scripts in compiled mode by default. Pass `false` as the final
argument for the interpreter. Both bindings of a projected coupon feed
one AADET reverse pass through calibration. Fixed coupons retain discount
risk until payment. Call outside an active recording.

Use consecutive end-of-day snapshots with all due fixings published.
Split at any intervening payment or fixing. The calculation covers term
and basis coupons under one agreement. It excludes collateral account
balances, funding on intraday cash and historical fixing revisions.
The residual measures the linear approximation error on held trades.
