# Joint calibration of meeting dates and turns

The [meeting date example](meeting-turns.md) starts from overnight
forwards, a temporary year-end spread and a term projection spread.
The [joint fit example](../../dal-cpp/examples/curves/meeting_turn_fit/meeting_turn_fit.cpp)
recovers the same five inputs from five market rates and computes
the coupon's sensitivity to each quote.

```bash
cmake --build build/Release-linux --target meeting_turn_fit
ctest --test-dir build/Release-linux -R '^meeting_turn_fit$' -V
```

## Choose observations

The first three synthetic quotes represent single-period OIS with
unshifted overnight compounding, no payment lag and no historical
fixings. The remaining quotes are simple 1M forwards. All rates are
annual decimals on ACT/360. The table shows rounded inputs and the
change in coupon value per positive basis point of market rate.

| Quote | Start      | End        | Rate in bp   | USD per bp  |
|-------|------------|------------|--------------|-------------|
| OIS1  | 2029-12-03 | 2029-12-17 | 404.70169574 | +0.152030   |
| OIS2  | 2029-12-03 | 2029-12-28 | 396.05049160 | +6.457470   |
| OIS3  | 2029-12-03 | 2030-01-09 | 397.86419768 | −6.576361   |
| Term1 | 2029-12-03 | 2030-01-03 | 414.31576363 | −37.918688  |
| Term2 | 2029-12-10 | 2030-01-10 | 410.06919298 | +129.165238 |

The 1M coupon receives floating and pays 4.30% on USD 10 million.
It accrues from December 12 to January 14 and pays January 16.
The calibrated PV is **−1,983.807751 USD**. The opposite signs on the
term quotes reflect two different exposures to the change in projection
spread on December 27. Moving one quote while holding the other fixed
can move the two fitted spreads in opposite directions.

## Set up the fit

The [shared example header](../../dal-cpp/examples/curves/meetingmarket.hpp)
defines `DISCOUNT` and `SPREAD` in `Dal::MeetingExample`. The
[joint fit program](../../dal-cpp/examples/curves/meeting_turn_fit/meeting_turn_fit.cpp)
defines `PERIODS` and `QUOTES`, with the full precision used to reproduce the fit.
Each [`EventRatePeriod_`](../../dal-cpp/dal/curve/eventcalibration.hpp)
has a unique ID, a resolved start and end, and a flag for term projection.
The overnight observations use the default `false`. A term observation
includes both the overnight and spread integrals.

```cpp
const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
const auto fit = plan.Fit(QUOTES);
const auto discount = DISCOUNT.Build("OIS", "USD", fit.discount_);
const auto projection = SPREAD.Build("1M", "USD", fit.spread_, discount);
```

Supply one quote per parameter, in `QuoteIds()` order. Each output
vector follows the corresponding curve's `ParameterIds()`. The recovered
overnight levels are 410 and 385 bp, the annualized two-day turn is
125 bp and the term spreads are 12 and 18 bp. Payment coverage extends
to January 16 even though the last quote ends on January 10.

## From rates to integrals

For each resolved period, `IntegralWeights` gives the ACT/365F exposure
of each level and turn. It counts only calendar days in the intersection
of the input and observation intervals. The matrix $A$ concatenates the
discount and spread weights, with zero spread weights on overnight rows.
For a rate $q_i$ and ACT/360 accrual $a_i$, solve

$$
A x = b, \qquad b_i = \log(1 + a_i q_i).
$$

The overnight factors telescope to a single ratio under these conventions.
The formula also gives the simple term rate on the layered curve.
This fit applies to these single-period equations. Use
[joint calibration](joint-quote-risk.md) for general coupon schedules.

The periods must have positive length within each observed grid. The
accrual factors $1+a_i q_i$ must be finite and positive. Preparation
checks coverage by parameter name, rejects dependent equations and
requires an infinity-norm reciprocal condition number above $10^{-12}$.
The example reports approximately 0.006434. A quote ending at the start
of a turn contributes no information about that turn.

## Verify the quote risk

Register the decimal quotes with AADET, start recording and call
`plan.Record(&recording, quotes)`. It evaluates the log factors and
records a single linear solve. For parameter gradient $g$, the reverse
sweep solves $A^T y=g$. The sensitivity in USD per bp is

$$
10^{-4}\, y_i\, \frac{a_i}{1+a_i q_i}.
$$

The [term script](term-projection-keys.md) binds one active layer
at a time. Both bindings use the same fitted market and reloaded coupon.
The discount binding differentiates discounting and the shared base of
the projection. The second binding differentiates the term spread.
Verify that both return the same PV, report it once and seed both
outputs with one to collect their partial derivatives in a single
reverse sweep. Rebuild both bindings when the fitted market changes.

The example checks every quote by shifting it up and down by 0.01 bp,
refitting the complete system and repricing the native coupon each time.
The tolerance is 0.000001 USD/bp.
