# Gaussian Short Rate (GSR) model

`GSRModelData_` supplies a one-factor Gaussian short-rate model;
`MultiFactorGSRModelData_` supplies named factors in one currency. Both use the
time-dependent `g(t)` and `H(t)` parameterization from Thomas Hyer's
*Derivatives Algorithms*, Volume 1, sections 13.1–13.2. Functions are piecewise
constant on dated knots; a knot starts its new segment.
The model fits a supplied initial OIS discount curve exactly at its nodes;
between nodes it interpolates log discount factors linearly on an ACT/365 time
axis. The first curve node and both first volatility knots must equal the
valuation date.

## State, bonds, and discounting

The vector state follows `dX(t) = diag(g(t)) dW(t)`, with `X(0) = 0` and
Brownian correlation matrix `R`. Define

`C(t) = diag(g(t)) R diag(g(t))`, `B(t,T) = integral(t,T) H(u) du`,
`V(t) = integral(0,t) C(u) du`, and `m(t) = -integral(0,t) C(u) B(u,t) du`.

For the supplied discount curve `P0`, the conditional zero-coupon price is

`P(t,T) = P0(T)/P0(t) * exp(-B' (X-m) - B' V B/2)`.

For one factor these are scalar quantities and `R = 1`. Singular correlations
and zero-volatility factors are supported without adding a volatility floor.

This construction reprices `P0` and supports zero volatility. The model
generates one Gaussian increment per factor and positive event interval, in
time-major order and then input factor order. Each interval's
discount factor is the exact conditional expectation of the continuous-time
discount factor given its two endpoint states. Consequently the script engine
can discount payments and exercise values on its event grid with a stochastic
numeraire. LSM training and validation use the discount ratio of each path;
the pricing pass discounts at that same path's event numeraire. No extra
Gaussian bridge dimension is needed for payoffs determined by event states.
This discount rule applies to the standalone rate model. A coupled asset model
needs discounting conditioned on its joint states.

The model reports AAD sensitivities to every non-anchor OIS log-discount node,
every non-anchor projection log-discount node, and every `g` and `H` segment.
The labels are `logdf:OIS:YYYY-MM-DD`, `logdf:<tenor>:YYYY-MM-DD`,
`g:YYYY-MM-DD`, and `H:YYYY-MM-DD` for the one-factor factory. Multi-factor
labels are `g:<factor>:YYYY-MM-DD` and `H:<factor>:YYYY-MM-DD`; correlations
are passive inputs. These are **model input** derivatives;
they are not calibrated quote DV01s. Curve snapshots detach the inputs from
the source curve's calibration graph.
In the one-factor kernel, AAD uses a zero subgradient when `g = 0` makes the
Gaussian step degenerate. A positive bump gives the one-sided volatility
sensitivity of a kinked payoff at that boundary.

## Curves and observations

Create `GSRCurveData_` from dated OIS log discount factors and, optionally,
one row of projection log discount factors per tenor. The C++ helper
`NewGSRCurveDataFromYieldCurve` snapshots a `YieldCurve_` at requested dates;
Python exposes `GSRCurveDataFromYieldCurve_New` and Excel exposes
`GSRCurveDataFromCurveBlock_New`. The snapshot's date range must cover all
exercise, fixing, accrual, and payment dates; intermediate dates are
interpolated. Include dates as nodes when their exact source-curve discount
factors must be preserved. The model rejects observations beyond the last
curve node rather than extrapolating them.

Pair the curve with `GSRVolData_` in `GSRModelData_`. The C++ public factories
are `NewGSRCurveData`, `NewGSRVolData`, and `NewGSRModelData`. Python and Excel
expose `GSRCurveData_New`, `GSRVolData_New`, and `GSRModelData_New`.

For multiple factors, use `NewMultiFactorGSRVolData(name, settings)` and
`NewMultiFactorGSRModelData(name, curve, vol)` in dal-public. The settings contain
ordered factor names, separate g/H knot dates, matrices with factor rows and
date columns, and a symmetric, unit-diagonal PSD correlation matrix. Every g
value must be nonnegative; multi-factor H values may be signed. Factor names
must be nonempty and unique ignoring case. The one-factor factory retains its
positive-H requirement and existing archive format.

Python and Excel expose `MultiFactorGSRVolData_New` and
`MultiFactorGSRModelData_New`. For example, with an existing curve snapshot:

```python
vol = dal.MultiFactorGSRVolData_New(
    "vol", ["level", "slope"], [today], dal.DoubleMatrix_([[0.02], [0.01]]),
    [today], dal.DoubleMatrix_([[1.0], [-0.4]]),
    dal.DoubleMatrix_([[1.0, 0.3], [0.3, 1.0]]),
)
model = dal.MultiFactorGSRModelData_New("rates", curve, vol)
```

Both factories share the [rate kernel](../../dal-cpp/dal/model/gsr.hpp).
Initialization prepares transition and observation coefficients; path generation
does not rebuild schedules or integrate dated parameters. Brownian bridge
sampling applies independently to each factor before the covariance transform.
Standalone GSR paths and the Gaussian rate component of Hybrid price each
distinct OIS bond once per sample and reuse it across rate observations and
delayed-payment discounts. Samples with repeated bonds keep prices in the
path's `Sample_::modelScratch_`; the initialized model
can be shared by double workers.
For one through four factors, native AAD records each Gaussian bond price in a
single node with derivatives for the intercept, loadings and state. Standalone
paths through four factors record a single log-numeraire update with local
derivatives for its previous value, the intercept, loadings, states and
Gaussian coefficients. Each factor update also uses a single node.
Hybrid uses a fixed expression for the numeraire increment through three
factors. Larger dimensions use the general loops.

For swap observations, native first-order AAD records one annuity update per
group of four fixed coupons, then adds any remaining coupons individually in
schedule order. Each floating coupon adds one node to the running sum
and keeps separate contributions for the projection scale, start, end and
payment bonds, including when two of those bonds share a maturity.
Standalone multi-factor paths reuse a state
prefix in the first sample's scratch storage; cached first-sample bond prices
follow that prefix. Each generated path refreshes one zero spot binding shared
by its samples and reuses scratch capacity.
Projection spreads retain their separate input derivatives even when projection
and OIS curves have equal values.

Script `FIX` supports these single-currency observations:

| Script name             | Value at the event date                                   |
|-------------------------|-----------------------------------------------------------|
| `IR[USD,DF,2028-09-28]` | OIS bond price to the dated maturity                      |
| `IR[USD,LIBOR_3M_LCH]`  | Forward Libor using the 3M projection row, if supplied    |
| `IR[USD,SWAP,5Y]`       | Par swap rate using currency fixed and floating schedules |

In tenor-only snapshots Libor and swap forwards fall back to the OIS curve when their projection tenor
is absent. In the standard Gaussian models, the initial multiplicative
spread stays fixed and OIS bond ratios drive future changes.
The parser also accepts the canonical names `IR[DF]:USD,2028-09-28`,
`IR:USD,LIBOR_3M_LCH`, and `IR:USD,5Y`.

## Named term projections

`SnapshotGSRTermCurves` samples one collateral agreement in a
[term curve book](../yield-curves/term-projection-keys.md). Supply increasing
node dates starting at the model evaluation date. The snapshot stores log
factors from the first node to each later node. Spread projections include
their base. Between nodes GSR interpolates log factors, so include the
accrual boundaries when checking against a different interpolation scheme.

```cpp
const auto curve = SnapshotGSRTermCurves("usd", book, csa, {a, b}, {today, start, end});
const auto keyA = csa.ProjectionRoute(a);
const auto keyB = csa.ProjectionRoute(b);
const Index::TermRate_ rateA(a, start, end, DayBasis::Act365F());
const Index::TermRate_ rateB(b, start, end, DayBasis::Act365F());
```

Use `rateA.Name()` and `rateB.Name()` inside script `FIX` expressions.
The agreement comes from the snapshot. Historical observations use the
index fixing key. Two USD 3M families can have separate rows and separate
risk labels such as `logdf:TERM.USD.OIS.CSA1.IR:USD,TERM,A,3M:2027-12-28`.
Pass the same ordered projection routes to `BuildGSRCurveQuoteRisk`,
including when two curves have identical values. These are sensitivities
to the sampled projection rows. Attribution to a shared underlying
spread or base requires the corresponding curve calibration mapping.

Named snapshots reject mixed agreements, bare tenors, duplicate rows and
missing projections. Tenor-only volatility quotes cannot identify a named
projection. OIS discount observations remain available.

In Python, the discount curve supplies the currency. The projection
handles specify direct curves or a spread over a named direct curve.
For example, with standalone USD curves `discount`, `forward` and `spread`,
the following snapshot samples two families with the same tenor.

```python
a = dal.GsrTermProjection_New("A", "3M", forward)
b = dal.GsrTermProjection_New("B", "3M", spread, "A", "3M")
snapshot = dal.SnapshotGSRTermCurves("rates", "OIS", "CSA1", discount, [b, a], nodes)
```

The [worksheet functions](../excel/README.md#pricing-methods-and-ordered-shocks)
use the same argument order. Both interfaces resolve direct parents first
and retain the requested row order. Both base fields must be supplied
together. Missing parents and duplicate routes are errors.

## Stochastic tenor spreads

For a named term snapshot, select projections by full route. With a
multi-factor model `rates` built from `curve`, use
`GSRBasisModelData_("rates", rates, {keyA, keyB}, {"basisA", "basisB"})`.
Factor assignments follow projection identity even if both tenors are 3M.

For a tenor-only snapshot use [`GSRBasisModelData_`](../../dal-cpp/dal/model/gsrmultidata.hpp)
to assign a named Gaussian factor to each selected projection tenor.
The underlying `MultiFactorGSRModelData_` supplies all the factors, including
the spread drivers. For example, given a handle `rates` with a 3M projection
row and factors named `OIS` and `basis3M`, construct the standalone model with

```cpp
const Handle_<ModelData_> model(new GSRBasisModelData_("rates", rates, {"3M"}, {"basis3M"}));
const auto native = CreateModel<double>(model);
const auto pv = Script::MCSimulation<double>(product, model, paths, valuation, simulation);
const auto risk = Script::MCSimulation<AAD::Number_>(product, model, paths, valuation, simulation);
```

Use a nonempty one-to-one mapping. Tenors match by month count, so
`Quarterly` and `3M` select the same row. Factor names ignore case. Each
selected tenor needs its own projection curve. Leave at least one factor
for OIS. Set every spread factor's `H` to zero and its `g` to the nonnegative
volatility of the **log multiplicative spread** per square root year. The
joint correlation matrix can include rate–spread and spread–spread correlations.

### Forward-measure normalization

For a rate observed at $t$ with accrual period $[S,E]$ and year fraction
$\delta$, write $G_t=1+\delta L_t$ and let $G_0$ be the initial projection
discount ratio. The multiplicative spread is $\beta_t=G_t P(t,E)/P(t,S)$.
With the state notation above, the mean of $X(t)$ under the $E$-forward
measure is $m_E=m(t)-V(t) B(t,E)$. For a mapped tenor with unit vector
$e_j$ in its factor direction, set

$$
q=B(t,E)-B(t,S)+e_j,\qquad
G_t=G_0\exp\left(q^\top(X(t)-m_E)-\tfrac12 q^\top V(t)q\right).
$$

This keeps the expected growth under the payment-date measure equal to
$G_0$ even with correlated shocks. The kernel shifts the numerator loading
from $B(t,S)$ to $B(t,S)-e_j$ and retains its full covariance correction.
The cache distinguishes that numerator from the OIS bond on the same date.
Zero spread volatility recovers the ordinary GSR forward. Unmapped tenors
keep their usual projection or OIS fallback.

Both `FIX` on a term rate and the floating coupons of `FIX` on a par swap
use the mapping. OIS discount observations and payment bonds retain their
original loadings. Model and script archives support JSON replay with either
the interpreter or bytecode. The model exposes curve nodes, all `g` segments
and OIS `H` segments to AAD. Zero spread-factor `H` entries are fixed.
Correlations are passive. Use the same factor order and Gaussian grid when
comparing bumps. Treat singular volatility boundaries separately.

This is a core C++ path model for standalone simulation. The Gaussian
European pricing and calibration functions, physical exercise into cash
flows, Hybrid and GSR-SLV accept their own model types. There is no
dedicated Python or Excel builder for this model.

### Identify a spread volatility

The [tenor basis example](../../dal-cpp/examples/models/gsr_tenor_basis/gsr_tenor_basis.cpp)
uses flat OIS and 3M curves at 3% and 3.6% and correlation −0.35. It observes
the spread after one year and pays $N(\beta_t/\beta_0-1)^2$ at $S$, two
days later. The reference $\beta_0=\exp(0.006\times91/365)$ stays fixed.
Under the $S$-forward measure this normalized spread is a lognormal martingale.
For constant spread volatility $\sigma$ the synthetic price is
$N P(0,S)(\exp(\sigma^2 t)-1)$. A single variance quote identifies one
integrated variance. Fitting more volatility buckets or estimating the
correlation requires additional observations.

For $N$ of USD 1 million, the USD 2.183146 quote implies 15 bp of annualized
log-spread volatility. The example holds the curves and correlation fixed.
With 65,536 Sobol paths both script modes give about USD 2.182925. AAD
and the common-path central difference give USD 0.291057 per bp of spread
volatility, against USD 0.291086 analytically.

```bash
cmake --build build/Release-linux --target gsr_tenor_basis
ctest --test-dir build/Release-linux -R '^gsr_tenor_basis$' -V
```

## Bermudan products

### Physical exercise into cash flows

Declare each deliverable swap as a named `STREAM`. A dated `EXERCISE INTO`
row selects the stream the holder can enter on that date. The same event table
works through C++ `MCSimulation`, Python `MonteCarlo_ValueWithSettings`, and
Excel `MONTECARLO.VALUEWITHSETTINGS`.

| Date or definition | Event text                                   |
|--------------------|----------------------------------------------|
| `N`                | `1.0`                                        |
| `K`                | `0.03`                                       |
| `STREAM Swap2Y`    | `SWAP USD 2027-09-28 2029-09-28 PAYER N K`    |
| `STREAM Swap1Y`    | `SWAP USD 2028-09-28 2029-09-28 PAYER N K`    |
| `2027-09-28`       | `EXERCISE INTO Swap2Y`                        |
| `2028-09-28`       | `EXERCISE INTO Swap1Y`                        |

Keep the first stream and exercise row for the European contract. `SWAP`
builds the coupon schedule from the currency's standard leg and index
conventions. `PAYER` pays the fixed rate and receives the floating rate.
Use `RECEIVER` for the reverse direction. The template requires regular
floating periods that match the model's index tenor. For explicitly defined
coupons, put the currency alone on the declaration row and write each coupon
on its amount determination date. Use `Swap2Y PAYS amount ON yyyy-mm-dd`
for a fixed payment date or `Swap2Y PAYS amount ON T+2BD` for a two-business-day
[payment lag](../methodology/script_engine.md#payment-lag).
Omitting `ON` sets the payment date to the event date. Each stream pays
strictly after its final eligible exercise date. Excel uses date cells for
event dates and text cells for the right column, including `1.0` and `0.03`.
Archive explicit coupon rows when the generated calendar and conventions need
to be fixed as contract data.

The physical exercise driver accepts one or two standalone GSR factors.
Use the same event table and valuation settings with either model handle.
The named-factor constructors are `NewMultiFactorGSRVolData` and
`NewMultiFactorGSRModelData` in C++, `MultiFactorGSRVolData_New` and
`MultiFactorGSRModelData_New` in Python, and `MULTIFACTORGSRVOLDATA.NEW` and
`MULTIFACTORGSRMODELDATA.NEW` in Excel.

Each decision compares the conditional value of delivery with the continuation
value. The regression starts with the GSR states in constructor order and adds
the amounts of relevant stochastic coupons whose fixings are already known and
whose payments are still due. It removes constant and exactly duplicate
training columns and admits at most three remaining features. Proportional
and nearly collinear columns still count toward the limit. A decision or PV
query that exceeds it raises `InvalidAmcFeatureBudget`. With two or three
features the available polynomial degrees are 1–3, with rank and sample-count
fallbacks. Diagnostics identify the GSR states by factor name when two factors
are supplied and report the rank of both the delivery and continuation fits
where a continuation fit is present.

Training, optional held-out degree selection and hard-exercise pricing use
separate Sobol path blocks. Exercising closes the option and delivers the
signed coupons at their scheduled payment dates. Historical index fixings use
the ordinary script fixing snapshot.

`PRODUCT.DESCRIBE` or `Product_Describe` lists the candidate coupons, fixing
dates, payment dates, and exercise rows. Add a dated `PV(Swap2Y)` row to query
the conditional value of that stream's unpaid future coupons. The simulation
diagnostic reports the fitted proxy and held-out statistics in
`cashflow_pv_queries`. The query is an observation of the candidate stream.

For valuation on or after a scheduled exercise, use
`amc_exercise_history_through` to confirm the exercise dates already reviewed
and `amc_exercised_stream` for the stream selected in that history. Leave the
stream unset if the holder has passed on every processed exercise. A selected
stream contributes its remaining payments and closes all future exercise
rights. `MonteCarlo_ValueWithRisk` also supplies first-order AAD with frozen
regression coefficients and a smooth exercise decision when AAD is enabled.
With one factor and positive Gaussian pivots, compiled `Frozen` replay
supports [selected diagonal and cross derivatives](../methodology/aad/monte-carlo-second-order.md).
For first-order risk, `RetrainedBump` adds the common-path secant from
retraining the policy.

With two factors, passive pricing and diagnostics accept zero volatility and
singular correlation. The step covariance integrates the piecewise volatility
over the actual simulation interval. At `rho = ±1`, a change in the volatility
ratio inside a step can give that step two independent state directions.
The sampler projects onto the first state direction, then computes the second
variance from the squared residual segment loadings. This avoids subtracting
two nearly equal integrated covariances. At endpoint correlation, the second
pivot carries the size of the residual and the discount loading uses its signed
unit direction. A null direction has zero normal loading.

Two-factor risk supports `Frozen` first-order AAD on full-rank, well-conditioned
positive time steps. The replay fixes the selected columns, normalization and
coefficients, and differentiates path state, discounting and delivered cash
flows. Zero g buckets on an admitted grid use the derivative in the direction
of increasing g. Correlation is passive.

The conditioning check uses the second Cholesky pivot divided by the second
state increment's standard deviation. This ratio is the sine of the angle
between the two volatility rows in the step's driver space. Differentiating the
unit discount direction can amplify roundoff by the inverse of that ratio.
Except at endpoint correlation with two volatility buckets in the step, the
ratio must be at least eight times the square root of double-precision machine
epsilon (about `1.19e-7`). The two-bucket endpoint construction removes the
small volatility difference from the normalized discount direction analytically.

After preparing the actual grid and before training or recording, a singular
step raises `UnsupportedAmcSingularStepRisk`. A full-rank step below the
conditioning threshold raises `UnsupportedAmcIllConditionedStepRisk` with its
dates, measured ratio and threshold. Both checks apply even to curve-only
reports because AAD records all model inputs before projecting the report.
Passive PV and diagnostics accept full-rank steps below the risk threshold.
`RetrainedBump` raises `UnsupportedAmcRiskMode`. Second-order inputs or an
explicit second-order recording budget raise `UnsupportedSecondOrder`.

Run the [European and Bermudan example](../../dal-python/examples/amc_swaption.py)
with `--cashflows` to inspect the expanded schedule for each contract.

### Scalar cash exercise

Use the script's existing `EXERCISE` statement on each permitted date and set
`regressionFeatures_` to a rate observation. For a bond call, an exercise
event can be:

```text
EXERCISE MAX(FIX(IR[USD,DF,2028-09-28]) - 0.94, 0)
```

For a **cash-settled** payer swaption, the event payoff is
`MAX((FIX(IR[USD,SWAP,5Y]) - K) * A(t), 0)`, where `A(t)` is the sum of fixed
accrual fractions times `FIX(IR[USD,DF,<payment date>])`. Build its fixed
schedule with the currency's swap convention, and use
`IR[USD,SWAP,5Y]` as the regression feature. This representation pays the
annuity value at exercise. It does not create a delivered swap or future
floating and fixed cashflows after exercise.

GSR accepts a valuation date matching the curve's evaluation date. Historical
Libor fixings can be supplied through the existing fixing snapshot path;
future observations come from simulated model paths. For multiple factors,
choose regression observations that capture the exercise decision; a single
swap rate need not capture every relevant factor. Cross-currency dynamics are
separate features. The existing
[equity-rate Hybrid](hybrid-model.md) accepts the GSR rate component with any
number of factors, and the GSR stochastic-local-volatility model plugs in as one
component through the same interface.

## European option pricing

`PriceGSREuropeanOption` in [dal-public](../../dal-public/src/gsr.hpp) prices
unit-notional bond calls/puts, caplets/floorlets and physically settled European
swaptions. The instruments are model-agnostic protocol types (`BondOption_`, `Caplet_`,
`Swaption_` in [dal-cpp](../../dal-cpp/dal/protocol/rateoption.hpp)) and the
quotes (`CalibrationQuote_`, `VolQuote_` with the `VolConvention_` enum) live in
[dal-cpp](../../dal-cpp/dal/protocol/volquote.hpp); any rate model can price or
calibrate to them. Python exposes `GSR_EuropeanOptionPrice`; Excel exposes
`GSR.EUROPEANOPTIONPRICE`. `CALL` means bond call, caplet or payer swaption;
`PUT` means bond put, floorlet or receiver swaption.

Dates and accrual fractions are explicit. A floating coupon specifies fixing,
accrual start/end, payment, index accrual, coupon accrual and projection tenor.
Require `expiry <= fixing <= start < end <= payment`; a caplet's expiry is its
fixing date. Fixed coupons specify payment and accrual. Curves must cover every
date. Negative rates and strikes, zero volatility and singular correlations are
supported. Already fixed coupons and cash-settlement conventions are excluded.

Bond options and caplets use analytic Black expectations of positive bond ratios.
Payment lag changes the forward under the payment measure; the pricer includes
this adjustment, including future fixing dates in a swaption's floating leg.
A swaption is the positive part of floating PV minus strike times fixed annuity,
with the sign reversed for receivers. Under the expiry-forward measure this is
a sum of exponentials of normal variables. The pricer projects cashflow loadings
onto their independent Gaussian directions (relative rank tolerance `1e-12`),
finds all exercise intervals
and integrates one normal direction analytically. Gaussian quadrature handles the
remaining directions, supporting at most three effective directions for swaptions.
Analytic bond options and caplets have no factor-count restriction.

`GSRPricingSettings_` selects the quadrature order (2–64, default 16) and refinement.
With refinement enabled, the result uses twice the requested outer order and
reports the price difference as `numericalError_`. This is an estimate, not a
guaranteed error bound; check stability with a larger order when accuracy matters.
The one-direction integration also reports its negligible Gaussian-tail bound.

## Gaussian volatility calibration

`CalibrateGSRVolatility` fits selected entries of a `MultiFactorGSRModelData_`
g matrix. Curves, H, correlations and other g entries remain fixed. Each quote
contains an option, nonnegative price, positive price error scale and unique name.
Each selected parameter contains zero-based factor/knot indices and finite bounds
`0 <= lower < upper`; the initial value must lie inside them.

The bounded damped Gauss–Newton solver minimizes

`sum((modelPrice - quotePrice)/priceScale)^2 + priorWeight * sum(dx^2)`

plus `smoothingWeight * sum((dx[j] - dx[j-1])^2 / knotGapYears)` for adjacent
g buckets touched by calibration. Here `dx` is the change from the initial g,
divided by `parameterScale` (default 0.01). Unselected neighbors have zero change.
The prior and smoothing weights default to zero. These explicit penalties follow
Hyer's section 7.4 approach of choosing among underdetermined solutions through
a metric on parameter changes.

Calibration uses a fixed quadrature order (default 16, allowed 2–32) and checks the
fitted model with finer integration. Results own a new model and report three
separate checks: optimizer convergence, prices within quote scales, and numerical
errors within `numericalErrorFraction * priceScale` (default fraction 0.25).
Failure returns diagnostics and a fitted candidate; it does not imply a successful
calibration. Inspect the termination reason, bounds, residuals and all three checks.

`quoteJacobian_` has quote rows and selected-parameter columns, with derivatives
of the fixed-order calibration price with respect to g. Rank and condition diagnostics use price-scaled
residuals and normalized parameters; the condition estimate is a pivoted QR
diagonal ratio, with infinity for deficient rank. It is an identifiability
diagnostic, not a calibrated quote sensitivity. These pricing/calibration APIs
use doubles; the script Monte Carlo API still supplies model-input AAD.

`GSRCalibrationResult_::evaluations_` (`evaluations` in Python and Excel)
counts each ordinary valuation of the full quote basket and each JIT forward
pass once. The total includes initial and trial residuals, each iteration's
Jacobian and the final `quoteJacobian_`. It excludes per-quote repricing for
fit and numerical validation. The
[script calibration](../methodology/script_calibration_contract.md#gaussian-script-price-mc-calibration)
budget `maxBasketEvaluations_` does not apply to `CalibrateGSRVolatility`.

A JIT Jacobian uses one forward pass for all quotes. Reverse batches add
nothing to the count. For $N$ selected parameters, a finite-difference
Jacobian requires $2N$ residual evaluations. If a JIT forward pass ran before
fallback, it still counts, bringing the total to $1 + 2N$. If a residual
calculation also needs ordinary basket pricing after a JIT forward pass,
both calls count. This applies to finite-difference bumps as well.

For example, with an existing multi-factor model:

```python
option = dal.BondOption_(expiry, maturity, 0.97, "CALL")
quote = dal.CalibrationQuote_("1Y bond", option, market_price, 1e-6)
parameter = dal.GSRCalibrationParameter_(0, 0, 0.0, 0.10)
settings = dal.GSRCalibrationSettings_()
settings.prior_weight = 0.01
result = dal.Calibrate_GSRVolatility(model, [quote], [parameter], settings)
assert result.converged and result.fit_within_tolerance
assert result.numerical_validation_passed
price = dal.GSR_EuropeanOptionPrice(result.model, option).price
```

Excel builds coupon/option handles with `FIXEDCOUPON.NEW`,
`FLOATINGCOUPON.NEW`, `BONDOPTION.NEW`, `CAPLET.NEW` and `SWAPTION.NEW`.
Use `CALIBRATIONQUOTE.NEW`, `CALIBRATE.GSRVOLATILITY`, and
`GSRCALIBRATIONRESULT.GET` to fit and inspect results; parameter tables have
columns factor, knot, lower, upper. `GSRCALIBRATIONRESULT.GET.MODEL` returns a
model usable for both option pricing and Monte Carlo. Worksheet value/result
handles are process-local; fitted model data retains archive support.
The optional pricing settings table accepts `quadratureOrder` and `estimateError`.

## Stochastic local volatility

`GSRSLVModelData_` extends a `MultiFactorGSRModelData_` with normalized
CIR variance and a positive local leverage surface. It shares dated curves,
g/H inputs, projection spreads and rate observations with the Gaussian model.
This is a single-currency rates model; equity/FX composition and SABR dynamics
require separate models.

Under the bank-account measure its state is

`dx = Y H dt + Sigma dW`, `dY = Sigma Sigma' dt`,
`Sigma = L(t,H'x) sqrt(v) diag(g)`,
`dv = kappa (1-v) dt + volOfVol sqrt(v) dZ`.

Here rate drivers have correlation R, x and Y start at zero, and variance starts
at its long-run mean of one. The full joint rate/variance correlation must be
PSD; singular matrices are supported. Bond prices are
`P(t,T) = P0(T)/P0(t) exp(-B'x - B'YB/2)` and the short rate is `f0(t) + H'x`.
Leverage changes both diffusion and the HJM drift through Y. The construction
follows Hyer's curve-state design in section 13.7; the normalized variance and
full-truncation scheme are also used in Schlenkrich's
[quasi-Gaussian implementation](https://github.com/sschlenkrich/QuantLib/blob/7353bf8e84f981934163fa7fb07fae2e68b5d4d3/ql/experimental/templatemodels/qgaussian/quasigaussianmodelT.hpp).

`GSRLeverageData_` stores leverage values with **short-rate shift rows** and
**ACT/365 time columns**. Both axes increase strictly; times are nonnegative and
values are strictly positive. Negative shifts are valid. Interpolation is bilinear
with flat boundary extrapolation. The shift is H'x, so it excludes f0(t).

The solver freezes leverage and variance at each internal step, integrates the
resulting Gaussian x/Y and bank-account increment exactly, then updates variance
with full-truncation Euler. It retains the latent variance, uses its positive part
in drift/diffusion, and reports nonnegative variance. It accepts Feller-violating
inputs without imposing a floor. The stochastic-variance transition is approximate;
check price stability by reducing `maxStep` (default 1/52 years).
Steps split at product dates, g/H knots and leverage time knots. Product dates
remain whole calendar days; internal steps may be fractional days.

Each internal step consumes n rate normals, one variance normal and one independent
normal for the integrated-rate bridge, in time-major order. Factor-aware Brownian
bridge sampling is supported. Discounting uses the simulated bank account rather
than the Gaussian endpoint shortcut. With unit leverage and zero vol-of-vol, bond
states match GSR; averaging over the integrated-rate bridge recovers the Gaussian
conditional discount.

Repeated bond maturities within a sample share one path-owned price in both
standalone SLV and its Hybrid component. HJM pricing uses the current path's x
and Y; prices are rebuilt for every path and continuation state. Projection
basis factors remain separate active quantities, including when their current
values equal the discount curve.

In dal-public, call `NewGSRLeverageData` and `NewGSRSLVModelData`; Python and Excel
expose `GSRLeverageData_New` and `GSRSLVModelData_New`. For an existing multi-factor
Gaussian model:

```python
leverage = dal.GSRLeverageData_New(
    "leverage", [-0.05, 0.05], [0.0], dal.DoubleMatrix_([[0.8], [1.2]]),
)
settings = dal.GSRSLVSettings_()
settings.kappa = 1.0
settings.vol_of_vol = 0.5
settings.variance_correlations = [-0.2, 0.1]  # one per rate factor
settings.max_step = 1.0 / 52.0
smile = dal.GSRSLVModelData_New("smile", model, leverage, settings)
```

Excel's optional settings table uses `kappa`, `volOfVol` and `maxStep`; pass
rate/variance correlations as a separate optional vector (default zero).
Model and leverage data support archive round trips. Script Monte Carlo reports
the Gaussian input risks plus `kappa`, `volOfVol` and `leverage:<row>:<column>`.
Correlations and step size are passive. Square-root and truncation boundaries use zero
subgradients; interpolation knots and payoff kinks need bump checks.

The [solver](../../dal-cpp/dal/model/gsrslv.hpp) supplies model-input AAD.
The Gaussian analytic pricing and calibration APIs accept Gaussian models only;
SLV uses the Monte Carlo interfaces below.

### European pricing and calibration

`GSRSLV_EuropeanOptionPrices` prices existing bond-option, caplet and physically
settled swaption contracts on common antithetic paths. It returns price, standard
error estimated from independent **pairs**, and a conditional refinement diagnostic.
Excel returns those quantities in three columns, in that order.

Future fixing/start or end/payment lags use conditional simulation from the full
exercise state: rate factors, covariance state, latent CIR variance and bank account.
At a future fixing, the coupon's payment bond discounts its cashflow; the bank-account
ratio brings it back to exercise. Average these signed values **before** taking the
option's positive part. Coupons fixing at exercise and future coupons fixing at
start and paying at end use direct bond formulas. Fixings between evaluation and
exercise are retained; historical fixings before evaluation require supplied data
and are outside this interface.

`conditional_paths` defaults to 64 and must be divisible by four. Independent
inner antithetic pairs vary across outer pairs; calibration and bumps reproduce the
same streams. `conditional_error` compares the full inner estimate with the average
of two half-budget option values. It indicates finite-inner Jensen bias, rather than
bounding it. Increase the inner budget and check refinement for lagged instruments.

Start with the Gaussian g-bucket fit, then construct the SLV model.
`Calibrate_GSRSLV` fits selected `kappa`, `volOfVol` and
`leverage:<row>:<column>` coordinates with explicit bounds and scales. It first
fits stochastic-volatility coordinates, then leverage nodes, then jointly polishes
the same objective. Gaussian g/H, correlations, curve snapshots and leverage axes
stay fixed. A single leverage surface cannot fit every multi-tenor smile exactly.

The objective is the sum of `((modelPrice - marketPrice) / priceScale)^2`, plus optional
prior and smoothing penalties. Priors measure normalized changes from the original
input. Smoothing compares neighboring normalized leverage changes, weighted by the
inverse shift/time gap; unselected nodes have scale one. The anchor remains fixed
through every pass and quote bump. Hyer's section 7.4 motivates the metric and prior;
section 14.7 also warns that trade-dependent calibration can weaken cross-product
price and risk consistency. The
[Quasi-Gaussian Monte Carlo calibrator](https://github.com/sschlenkrich/QuantLib/blob/7353bf8e84f981934163fa7fb07fae2e68b5d4d3/ql/experimental/templatemodels/qgaussian2/mccalibrator.hpp)
is a reference for bounded coordinates and explicit calibration instruments.

Given price-quote objects in `quotes`:

```python
fit_settings = dal.GSRSLVCalibrationSettings_()
fit_settings.pricing.paths = 16384
fit_settings.validation.paths = 32768
fit_settings.solver.prior_weight = 0.1
parameters = [
    dal.GSRSLVCalibrationParameter_("volOfVol", 0.1, 1.5),
    dal.GSRSLVCalibrationParameter_("leverage:0:0", 0.2, 2.0),
]
fit = dal.Calibrate_GSRSLV(smile, quotes, parameters, fit_settings,
                         held_out=held_out_quotes)
```

Inspect convergence, fit tolerance, numerical validation and held-out tolerance
separately. Validation uses a distinct seed, half `maxStep`, and at least twice the
fit's inner budget. Its numerical estimate combines the fit/fine price difference,
conditional refinement differences and sampling uncertainty at
`validation_sigma` standard deviations (default three); it is not a rigorous bound
on continuous-time bias. Tight price scales need more paths and smaller steps.
Results also expose residuals, sampling errors, active bounds and quote-Jacobian
rank/conditioning. Weakly identified parameters, especially kappa with few
expiries, need fewer selected coordinates or a prior.

Set `use_aad_jacobian = True` to differentiate frozen-path prices and combine them
with exact prior and smoothing derivatives. Finite differences remain the default
and an independent check. AAD uses local subgradients at payoff, truncation and
interpolation boundaries; compare bumps when the fit approaches these boundaries.
These kinks can stall high-dimensional fits at coarse path budgets. Increase paths,
simplify selected coordinates and inspect convergence before using the fitted model.

### Market volatility quotes

`VolQuote_(name, option, volatility, price_scale, convention="NORMAL", shift=0)`
accepts caplets and physical swaptions with fixed strikes. Volatilities are annualized
decimals: 0.01 Normal means 100 rate basis points; 0.20 Black means 20%. `BLACK`
requires positive forward and strike; `SHIFTED_BLACK` requires both to be positive
after adding the explicit shift. A shift is allowed only with `SHIFTED_BLACK`.
Bond options continue to use price quotes.

`VolQuotes_Get_Prices(snapshot, quotes)` reports forward, discounted annuity,
price and annualized-volatility vega. Discount/projection cashflows define the market
forward and annuity, independently of model convexity. Quote schedules have future
fixings at or after exercise. `Calibrate_GSRSLVMarket` accepts these quotes and optional
held-out quotes with the same parameter/settings objects and diagnostics as the
price-based fit. Residual scales remain explicit prices per unit notional.

```python
market_quotes = [dal.VolQuote_("caplet", caplet, 0.01, 0.0005)]
fit = dal.Calibrate_GSRSLVMarket(smile, market_quotes, parameters, fit_settings)
```

### Calibrated quote risk

`GSRSLV_QuoteRisk(smile, quotes, parameters, targets, fit_settings)` bumps market
**price** quotes and recalibrates the regularized objective. It includes the change
in fitted parameters. Every bump uses the original prior, fixed instruments,
bounds, grid and random numbers. It compares two bump sizes and reports refinement
differences and active-set stability. Failed convergence is an error; a
rank-deficient quote Jacobian needs a positive prior weight. Stability diagnostics
do not replace independent path and step-size checks. Zero price quotes use
nonnegative one-sided bumps.

For curve market-quote risk, construct `GSRCurveQuoteRisk_New` from the exact
`GSRCurveData_` snapshot, its bound `RatePricingMarket_`, available
`RateQuoteRiskProvenance_`, and discount/projection component keys. The bridge
checks exact live Kind/state admission before component recomputation, then
source fingerprints, snapshot values and parameter coordinates, and restores
the curve inverse's tolerance normalization. Pass it as `curve_risk` to include
both direct curve effects and SLV recalibration. Snapshot nodes alone provide no
curve market-quote provenance. Strikes and schedules stay fixed.
Unsupported or historical state reports `QUOTE_RISK_STATE_SCHEME_NOT_SUPPORTED`
with `field=gsr.curve.source`; a valid source remains usable after a rejected call.

`GSRSLV_MarketQuoteRisk` instead bumps annualized volatility quotes, with units
`NORMAL_VOL` or `LOGNORMAL_VOL`. On curve bumps, it converts the unchanged volatility
quotes on each shifted discount/projection snapshot before recalibrating. Price
scales and the original prior stay fixed. Zero volatility uses nonnegative one-sided
bumps. Both risk APIs use full refits; a Gauss-Newton inverse alone omits the
residual-curvature term of the regularized objective.

In C++, the corresponding dal-public calls are `PriceGSRSLVEuropeanOptions`,
`CalibrateGSRSLV`, `BuildGSRCurveQuoteRisk`, `GSRSLVQuoteRisk`, `ConvertVolQuotes`,
`CalibrateGSRSLVMarket` and `GSRSLVMarketQuoteRisk`. Excel uses existing
option/quote handles, four-column label/lower/upper/scale tables and key/value
settings. `GSRSLVCALIBRATIONRESULT.GET` and `GSRSLVQUOTERISKRESULT.GET` expose
diagnostics; their model/calibration getters return reusable handles. Result and
curve-bridge handles are process-local; fitted model data supports archives.

## C++ and Python examples

The C++ example in [`dal-cpp/examples/models/gsr_swap_swaption/`](../../dal-cpp/examples/models/gsr_swap_swaption/)
and [Python example](../../dal-python/examples/014.gsr_swap_swaption.py) build
an input USD OIS `YieldCurve_`, snapshot it into `GSRCurveData_`, and supply
piecewise constant `g = 0.02` and `H = 1.0`. Their curve tables compare input
discount factors with GSR bond prices at every non-anchor node. This is an
exact initial-curve fit; the example does not calibrate the volatility inputs.
The C++ example constructs core data types and calls `Script::MCSimulation`
directly; it builds with `DAL_BUILD_PUBLIC=OFF`.

Both examples price a standard one-year forward payer swap starting on
2027-09-28, with unit notional and a 3% fixed rate. Its floating leg fixes two
business days before each quarter starts and pays ACT/360 Libor coupons on
2027-12-28, 2028-03-28, 2028-06-28, and 2028-09-28. Its fixed leg pays
semiannual 30/360 coupons on 2028-03-28 and 2028-09-28. The swap script has
four payment events; it does not settle the entire swap at its start.

The examples also price a cash-settled European payer swaption expiring on
2027-09-28. Its exercise payoff uses the matching one-year swap rate and fixed
annuity. The examples print each script with `DebugScriptProductTree` in C++ or
`Product_DebugTree` in Python. Their tables show the input and GSR discount
factors, volatility, and product PVs. For the standard swap, they compare GSR
Monte Carlo PV with `PriceRateTrade`/`PriceRateTrades` using the original
`YieldCurve_` discount curve for both discounting and 3M forwarding. The
static price is also checked against
`P(0,start) - P(0,maturity) - K * sum(fixed DCF * P(0,payment))`.
The GSR and static swap prices agree within a Monte Carlo tolerance of
`2e-4` per unit notional.

The [third-party comparison benchmark](../../dal-python/benchmarks/README.md#gsr-swap-and-swaption)
reuses this curve and standard swap to compare static IRS pricing with
QuantLib and rateslib, both with reused cashflows and fresh cashflows. It also
compares the GSR European swaption with QuantLib's GSR Sobol Monte Carlo and
Gaussian1d numerical integration. Rateslib has no
corresponding GSR short-rate swaption engine, so that benchmark reports it as
unsupported.

After building the Release-linux workspace, run:

```bash
build/Release-linux/dal-cpp/examples/models/gsr_swap_swaption/gsr_swap_swaption
DAL_PY_SITE=$(dal-python/.venv/bin/python -c 'import site; print(site.getsitepackages()[0])')
PYTHONPATH="build/Release-linux/dal-python:$DAL_PY_SITE" dal-python/.venv/bin/python -S dal-python/examples/014.gsr_swap_swaption.py
```

### Three-factor SLV calibration and pricing

The [C++ example](../../dal-cpp/examples/models/gsr_slv_calibration/)
and [Python example](../../dal-python/examples/016.gsr_slv_calibration.py) use the
inputs and print aligned tables for the complete workflow:

1. Calibrate an OIS yield curve from three deposits and six OIS swaps, using the
   AAD Jacobian. Snapshot the **calibrated result** at curve and product dates;
   discounting and forecasting both use this curve.
2. Build three correlated GSR factors: level, slope and curvature, with distinct
   maturity loadings. Fit three level-factor g buckets to **15 ATM caplets**:
   five expiries from 1Y to 3Y, each with 3M, 6M and 12M accruals. Slope/curvature g,
   H and correlations remain fixed.
3. Fit three leverage nodes to **15 smile caplets**: the same five expiries at
   ATM and strikes 50 rate basis points above/below the initial forward.
   Gaussian inputs and CIR parameters remain fixed.

Both volatility stages share their 6M ATM quotes. These are illustrative market
quotes with unit notional. Normal volatilities are
annualized decimals, displayed in rate basis points. Gaussian/SLV price scales are
`0.0001` / `0.0005` per unit notional. Dates and ACT/365 accruals are explicit;
the 18M and 30M expiry labels use 547 and 912 calendar days.

The SLV fit uses 16,384 paths and validates with 32,768 independently seeded
paths and half the time step. Both programs check convergence, fit tolerance,
numerical validation and a held-out strike. The held-out error estimate adds
three pair standard errors to the absolute residual. Tables show fitted parameters,
quote residuals and antithetic-pair standard errors. Both programs then price a
1Y ATM caplet and a physically settled 1Y into 2Y ATM payer swaption. The swap
starts at exercise, with annual coupons fixing at period start and paying at
period end; its floating PV telescopes to `1 - P(expiry,end)`.

The product table compares the European MRG32 estimate with plain and AAD script
prices on identical Sobol paths and contracts. Scripts pay the exercise-date
value of those same claims. The AAD table reports active curve-node, g/H, CIR,
leverage and strike derivatives **holding calibration fixed**. Calibrated quote
DV01 requires the calibration chain rule. Derivatives smaller than `1e-12` are
omitted; smaller displayed price differences are rounded to zero. Real-market
use needs suitable conventions, quote scales and further path/step refinement.

The C++ target requires `DAL_BUILD_PUBLIC=ON` and links dal-public. After building
the workspace with Python enabled, run:

```bash
cmake --build build/Release-linux --target gsr_slv_calibration
build/Release-linux/dal-cpp/examples/models/gsr_slv_calibration/gsr_slv_calibration
DAL_PY_SITE=$(dal-python/.venv/bin/python -c 'import site; print(site.getsitepackages()[0])')
PYTHONPATH="build/Release-linux/dal-python:$DAL_PY_SITE" dal-python/.venv/bin/python -S dal-python/examples/016.gsr_slv_calibration.py
```

To measure the path kernels, enable benchmarks and build the target:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build build/Release-linux --target script_mc_perf
build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf --gsr
build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf --gsr-european
build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf --gsr-slv
build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf --gsr-slv-calibration
build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf --gsr-market-calibration
```

## Enhanced GSR-SLV (Andersen QE-M and Per-Factor Leverage)

For regimes with strong Feller-condition violations ($2\kappa < \eta^2$) or
opposing cross-tenor skews at the same expiry,
`dal-cpp/dal/model/gsrslvenhanced.hpp` provides `GSRSLVEnhancedModelData_`,
`PriceGSRSLVEnhanced`, and `CalibrateGSRSLVEnhanced`:

- **Variance discretization (`GSRSLVVarianceScheme_`)**:
  `AndersenQE` implements the Andersen (2008) quadratic-exponential CIR
  transition with exact first two conditional moments and Schur-complement
  correlated rate increments ($R - \rho_v \rho_v^\top$ plus the exact CIR
  Brownian integral), eliminating coarse-step Feller drift while preserving
  `FullTruncationEuler` as an explicit comparison mode.
- **Per-factor leverage (`GSRFactorLeverageData_`)**:
  supports shared scalar leverage (`FromScalar`, degenerate with
  `GSRLeverageData_`), per-factor surfaces indexed by the common short-rate
  shift $L_i(t, H(t)^\top X)$ (decoupling opposing cross-tenor skews without
  cross-factor correlation collisions), and per-factor surfaces indexed by each
  factor's own coordinate $L_i(t, H_i(t) X_i)$ (allowing curve-shape twists at
  zero short-rate shift to alter relative factor volatility).
- **Pricing, compiled JIT AAD, and calibration**:
  `PriceGSRSLVEnhanced` compiles the whole-path `AndersenQE` /
  `FullTruncationEuler` stepper and per-factor bilinear leverage surface into
  an AVX2/AVX-512 SIMD JIT kernel (`AAD::Jit::RecordScope_` + `CompileWide()`,
  reporting `usedCompiledJit_`) with an unbiased $C^\infty$ smooth delta
  control variate across strikes and clean scalar fallback when `AADET` is
  selected. `CalibrateGSRSLVEnhanced` computes exact pathwise reverse-mode
  AAD Jacobians via that compiled SIMD kernel (`useJitAadJacobian_ = true` by
  default, `2.5–3.2×` faster than finite differences on B1/B2 benchmarks),
  supports spatial/temporal leverage smoothing (`smoothingWeight_`), prior
  regularization, staged leverage-first warm starts (`staged_`), and
  independent-seed half-step numerical validation.

Regression coverage lives in `dal-cpp/tests/model/test_gsr_slv_enhanced.cpp`
(scalar degeneracy, Feller-violation drift reduction, opposing cross-tenor skew
calibration, and own-coordinate curve-shape sensitivity) and
`dal-cpp/tests/model/test_gsr_hjm_parity.cpp` (200-entry one- and two-factor
GSR–HJM bond log-price covariance parity and 30 European swaption and delayed
caplet reference checks).
