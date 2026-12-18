# Cross-currency RFR calibration and quote risk

The [core example](../../dal-cpp/examples/curves/xccy_rfr_calibration/xccy_rfr_calibration.cpp)
fits the effective EUR discount curve to three USD par spreads. It then
prices two forward-starting [overnight swaps](compounded-rfr-xccy.md)
and measures their sensitivity to each calibration quote.

```bash
cmake --build build/Release-linux --target xccy_rfr_calibration
ctest --test-dir build/Release-linux -R '^xccy_rfr_calibration$' -V
```

## Inputs and units

Use [XccyRfrCalibrationSpec_](../../dal-cpp/dal/curve/xccyrfrcalibration.hpp)
with a valuation timestamp, a positive FX spot in domestic currency per
foreign unit and a fixing snapshot for any published observations still
needed. Keep the following inputs fixed during the fit.

- Supply an effective domestic discount curve per cash agreement in
  `domesticDiscounts_`. For a [scheduled switch](scheduled-collateral.md),
  use each remaining agreement once. The fitted foreign curve applies
  across the schedule. A single quote strip cannot identify independent
  foreign curves for every agreement.
- Key `projections_` by the overnight fixing names. The forecast curves
  are independent of the fitted discounts.
- Populate `instruments_` with swaps for one currency pair and collateral
  route. Each `spread_` is a par quote on its designated leg in decimal
  annual units. For example, −20 bp is −0.002. Order the swaps by strictly
  increasing final foreign payment dates after valuation. Include payment
  lags when checking that order.

The first continuous ACT/365F forward starts on the valuation date. Each
subsequent forward starts on the previous pillar date. The last forward
extends flat beyond the last pillar, subject to any schedule end date.
The foreign discount at a payment or projected FX fixing uses the integral
of these forwards up to that date.

## Fit and reprice

```cpp
const PreparedXccyRfrCalibration_ strip(spec);
const auto fit = strip.Fit();
const auto native = trade.Evaluate(fit.Market());
const Script::PreparedXccyRfrScript_ script(trade);
const auto interpreted = script.Evaluate(fit.Market(), false);
const auto compiled = script.Evaluate(fit.Market(), true);
```

Here `trade` is a `PreparedXccyRfr_` with the same valuation time, pair
and agreement. It can be prepared from reloaded JSON. The market view
borrows its curves from the fit. Keep the fit alive while using it.
Use `strip.Fit(quotes)` to replace the decimal quotes in the same order
and reuse the resolved schedules. Earlier results keep their own curves.

Each step solves for one forward using bracketed Brent. The residual is
the model par spread less the quote. The default forward bounds are
−0.50 and +0.50 in decimal units. Set `lowerForward_` and `upperForward_`
to isolate the desired root if needed. Equal endpoint spreads, an
unbracketed quote or a failed solve raise an exception. The final curve
must reproduce every quote within $10^{-12}$ in decimal units and the
reciprocal infinity-norm condition number of the Jacobian must exceed
$10^{-12}$. Use `Pillars()`, `Forwards()`, `Quotes()` and `ModelSpreads()`
to compare the results in input order.

## Quote adjoints

Call `Fit` before starting a recording. It uses AADET to compute the
Jacobian $J$ of model par spreads with respect to fitted forwards $f$.
For a trade with fixed contractual spread, its market quote adjoints
solve $J^T g_q = g_f$, where $g_f$ is the PV gradient with respect to $f$.
The [implicit root operation](../../dal-cpp/dal/math/aad/implicitroot.hpp)
performs this solve during the reverse sweep. Calibration iterations
stay off the trade tape.

```cpp
AAD::RecordingScope_ tape;
Vector_<AAD::Number_> q(fit.Quotes().size());
for (size_t i = 0; i < q.size(); ++i)
    tape.RegisterInput(q[i], fit.Quotes()[i]);
tape.StartRecording();
const auto active = fit.Record(&tape, q);
auto pv = script.Evaluate(active.Market(), true).pv_;
tape.FinishRecording();
AAD::Adjoint(pv) = 1.;
tape.Reverse();
const double firstQuoteRisk = AAD::AdjointValue(q[0]) * 1.e-4;
```

Keep the recorded market inside its recording. It supports native,
interpreter and bytecode valuation. The active inputs must match the
fitted quote values exactly. Refit for different values. Multiplying by
$10^{-4}$ gives domestic currency per basis point. This differs from
the sensitivity to the trade's own contractual spread.

## What the example checks

The swaps exchange 1.1 million USD against 1 million EUR at inception
and maturity, pay USD plus spread and receive EUR. Spot is 1.10 USD/EUR.
The calibration swaps start on 8 January 2029 and pay annually without
lag. The projected rates are 4.50% for USD and 2.70% for EUR. USD
discounting is 4.00% under USD collateral and 3.70% under GBP collateral.
All curve rates are continuous ACT/365F. Coupon spreads use ACT/360.

| Pillar     | USD collateral bp | Switch after 1Y bp | Fitted EUR forward |
|------------|-------------------|--------------------|--------------------|
| 2030-01-08 |        −20.613354 |         −20.613354 |              2.40% |
| 2031-01-08 |        −30.612574 |         −45.734028 |              2.60% |
| 2032-01-08 |        −42.359634 |         −62.504973 |              2.85% |

Both trades pay a fixed 10 bp spread. Each row below shows the price
and the effect of raising a single market quote by 1 bp to first order.

| Trade           | Collateral | PV in USD      | 1Y USD/bp   | 2Y USD/bp | 3Y USD/bp   |
|-----------------|------------|----------------|-------------|-----------|-------------|
| Fixed principal | USD        | −12,900.023128 | −107.154711 |  0.000000 | +309.024091 |
| Fixed principal | Switch     | −19,191.006763 | −107.154711 |  0.000000 | +309.928696 |
| Mark to market  | USD        |  −6,490.543933 |  −53.318314 | −0.315530 | +153.358004 |
| Mark to market  | Switch     |  −9,632.820950 |  −53.314592 | −0.620979 | +153.806928 |

For the fixed swap from year one to year three, the foreign cash flows
equal the three-year leg less the one-year leg. With domestic discounts
and forecasts held fixed, the two-year quote has zero sensitivity.
The reset swap runs from 8 July 2030 to 8 July 2031. It resets on
8 January 2031 using the preceding day's FX fixing. The off-pillar
dates and FX reset expose the middle quote. The example checks each
adjoint by refitting with symmetric quote changes of 0.01 bp.
