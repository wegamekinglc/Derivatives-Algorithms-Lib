# Cross-Currency Pricing and Calibration

DAL prices fixed-notional, resettable-notional, and mark-to-market (MTM)
cross-currency swaps, and calibrates their basis either after the two currency
markets are known or simultaneously with both currency curve blocks. This note
defines the current pricing, fixing, collateral, and calibration contracts.

## Market and FX-Forward Convention

For a currency pair `(domestic, foreign)`, FX spot $S$ is quoted in domestic
currency per unit of foreign currency. With domestic and foreign discount
factors $P_d(t,T)$ and $P_f(t,T)$ and a domestic-currency basis discount factor
$P_b(t,T)$, the FX forward is

$$
F(t,T)=S\frac{P_f(t,T)}{P_d(t,T)P_b(t,T)}.
$$

The separate-basis market and calibration use domestic collateral.
For a [named cash agreement](cash-collateral.md), including a third
collateral currency, supply effective discount curves for both currencies.
Those curves already include the basis adjustment.

The domestic and foreign discount curves used by an XCCY instrument come from the
collateral selectors on its two rate-index conventions. Projection-enabled
indices request a tenor forward curve. Other indices forecast on their
discount curve.

### Strict curve routing

An explicit `CurveBlock_` can require an exact route for each request. Pass
`true` after the day basis to the C++ constructor or `CurveBlockNew`. In Python
use the map overload of `CurveBlock_New` with `strict_routing=True`. In Excel
set the sixth argument of `CURVEBLOCK.NEW` to `TRUE`. Each currency block has
its own setting.

With strict routing, a GC discount request requires a GC binding. A 3M
projection requires both the specified discount collateral and the 3M
forecast curve. `HasForward` checks only the tenor. `Forward` checks both
keys. `FwdLibor` uses OIS as its collateral. The block rejects a missing
binding even if an instrument has a separate funding curve. Currency checks
apply when constructing either kind of block.

The default permits OIS discount fallback and uses the selected discount
curve when a projection is absent. Single-curve constructors retain this
behavior. XCCY scripts always require explicit routes for live projections.
The setting belongs to the market, so the same archived instrument can be
used with different market blocks. Staged calibration, frozen market inputs
and native AAD use the selected block policy. Forward bindings are keyed by
tenor alone, so a block has one forecast curve per tenor across its collateral
types.

The [strict routing example](../../dal-cpp/examples/curves/strict_curve_routing/)
first requests USD 3M from an OIS-only block. Default routing returns
4.020232%, while the strict block reports the missing tenor. Adding USD 3M
and EUR 6M projections gives a native par spread of −10.861320 bp. The
reloaded script produces the same quote. Its AADET derivative with respect
to the basis curve's constant forward rate agrees with native central
differences at −0.99986943 bp/bp.

```bash
cmake --build build/Release-linux --target strict_curve_routing
ctest --test-dir build/Release-linux -R '^strict_curve_routing$' -V
```

## Cashflow and Notional Modes

Let $N_f$ be the constant foreign notional, $N_{d,0}$ the configured domestic
notional, and $X_i$ the observed or forward FX fixing for the reset effective
date of domestic coupon period $i$. DAL creates FX resets from the second
domestic period onward. The three `XccyNotionalMode_` values are:

- `FIXED`: $N_{d,i}=N_{d,0}$ for every domestic period.
- `RESETTABLE`: $N_{d,0}$ applies to the first period and
  $N_{d,i}=N_fX_i$ for $i\ge1$.
- `MARK_TO_MARKET` uses the same coupon notionals as `RESETTABLE` and rolls
  principal on each reset effective date $T_i$. The domestic coupon receiver
  recovers the previous principal and advances the next one. The signed PV is
  $(N_{d,i-1}-N_{d,i})P_d(t,T_i)$. The reported `mtmDeltas_` hold the change
  in outstanding principal $N_{d,i}-N_{d,i-1}$, so this leg pays a positive change.

For example, if USD principal rises from 110 to 120, the receiver pays 10 at
reset. With both endpoint exchanges enabled, the undiscounted principal sums
to $-110+(110-120)+120=0$. Reversing the trade reverses every payment. The
initial and final exchange flags control only their respective endpoints.

Coupon PVs use the period notional, accrual fraction, projected or observed
rate, and the payment-date discount factor. Foreign coupons and notional
exchanges are converted to domestic PV with $S P_f(t,T)/P_b(t,T)$. Initial
notional exchanges are included only when the leg start date is on or after the
valuation date. Final exchanges are included when maturity is on or after the
valuation date.

A cashflow whose payment date is strictly before the valuation date is omitted.
A cashflow on the valuation date remains in the PV, regardless of the valuation
time. The same date rule applies to MTM notional adjustments: an adjustment is
omitted only when its effective date is strictly before the valuation date.

The model quote is the par spread. If the spread is on the foreign leg,

$$
s=\frac{\mathrm{PV}_d-\mathrm{PV}_f}{A_f};
$$

if it is on the domestic leg,

$$
s=\frac{\mathrm{PV}_f-\mathrm{PV}_d}{A_d}.
$$

Here $A_d$ and $A_f$ are the remaining positive spread annuities in domestic
PV units. Calibration rejects an instrument with no remaining annuity on its
quoted leg.

## Reset and Fixing Timing

`FxResetConvention_` defines a non-negative business-day fixing lag, fixing
holiday calendar, business-day convention, and fixing hour/minute. The reset
for domestic period $i\ge1$ is effective on that period's accrual start; its FX
fixing date is the lagged and adjusted effective date. `FixingIdentity_` gives
the index name and hour/minute for each domestic and foreign floating-rate
fixing. `FxIndexName(domestic, foreign)` gives the canonical FX fixing index
name `FX[foreign/domestic]`, matching the domestic-per-foreign market
convention.

At valuation time $v$:

- a fixing time before $v$ must exist in the supplied snapshot;
- a fixing exactly at $v$ uses the snapshot value when present, otherwise the
  active forward value; and
- a fixing after $v$ uses the active forward value.

Historical requests are deduplicated and include only observations that still
feed unsettled coupons, domestic notionals, or MTM reset dependencies. Missing
required observations fail with the index, timestamp, and pricing context.

## Immutable Market-Fixing Snapshot

`MarketFixingSnapshot_` is an immutable nested map
`index name -> DateTime_ -> value`. The same snapshot can contain rate and FX
observations and is retained by the calibration result. Index names must be
non-empty, timestamps valid, and observations finite. Canonical FX observations
must also be positive because reverse lookup may take their reciprocal. Rate
fixings may be zero or negative.

Direct lookup wins. If that observation is absent and the name is canonical FX,
lookup returns the reciprocal of the reverse canonical observation. When both
directions exist at the same timestamp, the snapshot requires
`abs(direct * reverse - 1) <= 1e-10`.

Core and Python map inputs can contain at most one value for each `(index name,
timestamp)` pair. The Excel parallel-array adapter rejects duplicate pairs
explicitly. Supplying a snapshot makes it authoritative, including when it is
explicitly empty. When a snapshot is omitted, staged and joint XCCY calibration
first collect and deduplicate all required historical observations across all
instruments and copy them from the process-wide fixing store once. Later global
mutations cannot change the captured solve.

## Fixed-Curve FX Spot Delta

`XccyFxSpotDelta(trade, market)` and `XccyFxSpotDeltaBatch(trades, market)`
accept the same XCCY rate trade definitions and pricing market used by
`PriceRateTrades`. In C++, include `<dal-public/src/curvepricing.hpp>`. Python
exposes both functions as `dal.XccyFxSpotDelta` and
`dal.XccyFxSpotDeltaBatch`. The batch uses one market, returns one row per
input trade in order, and preserves duplicate identifiers.

For `CurrencyPair_(USD, EUR)`, the spot unit is `USD/EUR` and the PV currency
is `USD`, the domestic currency from the trade. Delta is the signed derivative
`dPV/dS` per 1.0 move in the raw spot quote, in `EUR`. The C++ result is
`XccyFxSpotDeltaResult_` and the Python result exposes read-only fields
`instrument_id`, `pair`, `pv`, `pv_currency`, `spot_unit`, `delta`,
`delta_unit`, `status`, and `error`.

Only the market FX spot is differentiated. Discount, projection, and basis
curves retain their values, and the observed fixings remain fixed. The explicit
`RatePricingMarket_::fixings_` takes precedence, even when empty. Otherwise the
pricing request uses the nested XCCY market snapshot, or an empty snapshot if
neither is supplied. A reset fixing exactly at the valuation timestamp freezes
the reset observation when supplied. When absent, that reset uses the model FX
forward and contributes spot sensitivity through the cash flows that it drives.
Conversion of unpaid foreign cash flows remains spot-sensitive in both cases.
A fixing earlier on the same date is historical.

Trades past contractual maturity and trades with all cash flows settled return
`OK` with zero PV and Delta. The maturity cutoff applies even if the schedule
has a payment lag. While the trade is in scope, cash flows payable on the
valuation date are included.

The row statuses are `OK`, `UNSUPPORTED_TRADE_TYPE`,
`TRADE_VALIDATION_FAILED`, `MISSING_HISTORICAL_FIXING`, and
`AAD_EVALUATION_FAILED`. An unsuccessful row carries an error message and
keeps the trade identifier and any known pair. The missing-fixing message
identifies the first missing index and timestamp. Both PV and Delta are absent
on failure (`std::nullopt` in C++, `None` in Python), and the batch continues
to the next trade.

Excel provides `XCCYFXSPOTDELTA.SPILL(trade,market)` and
`XCCYFXSPOTDELTABATCH.SPILL(trades,market)`, using `RATEXCCYTRADE.NEW` and
`RATEPRICINGMARKET.NEW` handles. The result columns are
`InstrumentId`, `Domestic`, `Foreign`, `Pv`, `PvCurrency`, `SpotUnit`,
`Delta`, `DeltaUnit`, `Status`, `Error`. The batch accepts a row or column of
trade handles with optional trailing blanks. A blank trade selection returns
the header and requires a valid market handle. Failed rows leave PV and Delta
blank. A blank cell followed by a nonblank cell, an invalid handle, or an
invalid range shape returns a single Excel diagnostic.

## FX Spot Delta with Basis Recalibration

Use `XccyFxSpotRefitDeltaBatch(trades, base, step)` in C++ or Python to
hold the quoted basis spreads fixed. Pass the result of a staged
`CalibrateXccyMarket` solve in `EXACT` mode. The result owns copies of both
curve blocks (including nested base curves), calibration contracts and
quotes. Later changes to the caller's curves or instruments leave the fixed
and refitted Deltas unchanged. Both sides reuse the knot dates, solver
settings, resolved valuation time, collateral and fixing snapshot. Supply
all trade fixings in that snapshot when calibrating the base. Automatic
capture only requests historical observations needed by the calibration
instruments. The batch never reads subsequent changes to global fixings.

For spot $S$, choose an absolute step $h$ such that $0<h<S$ and both
shocked spots are finite and numerically distinct from $S$. Each nonempty
batch fits one basis curve at $S+h$ and another at $S-h$, keeping the
original contractual notionals and spreads. All trades share these fits.
If $V_i$ denotes domestic PV and $b_{+}, b_{-}$ are the two fitted curves,

$$
\Delta_i^{\mathrm{refit}} =
\frac{V_i(S+h,b_{+}) - V_i(S-h,b_{-})}{2h},
\qquad
\mathrm{Difference}_i =
\Delta_i^{\mathrm{refit}} - \Delta_i^{\mathrm{fixed}}.
$$

For USD domestic and EUR foreign, `step=0.0001` is in USD/EUR. Both
Deltas and their difference are in EUR per unit move in the raw quote.
Use a smaller step to check stability against the chosen fit tolerance.
The fixed result uses the original basis and the same AAD calculation as
[`XccyFxSpotDelta`](#fixed-curve-fx-spot-delta).

Each `XccyFxSpotRefitDeltaResult_` contains `fixed_`, `up_`, `down_`,
`refitDelta_`, `difference_` and `status_`. Each side reports PV, maximum
absolute par-spread residual in decimal units, status and error. Python
uses the corresponding read-only snake-case names. Input order and
duplicate identifiers are preserved.

- `OK` means both prices and both Deltas are available.
- `REFIT_FAILED` preserves the fixed result and the successful side.
  A side reports `NOT_CONVERGED` or `CALIBRATION_FAILED` for a shared
  solve failure, or `PRICING_FAILED` for a trade-specific error.
- A fixed-curve failure retains its original status. Successfully fitted
  sides report `NOT_PRICED` for that trade. A non-finite central difference
  or subtraction reports `NON_FINITE_DELTA`.

Unavailable numbers use `std::nullopt`, Python `None`, or blank Excel
cells. No one-sided estimate replaces the central difference. Excel
exposes [the same batch as a spill](../../dal-excel/README.md#resettable-and-joint-xccy-functions).

## Staged Basis Calibration

`CalibrateCrossCurrencyMarket` takes pre-calibrated domestic and foreign
`CurveBlock_` objects and solves only for the basis-curve parameters. For XCCY
instrument $j$ and basis parameters $b$,

$$
r_j(b)=s_j^{\text{model}}(b)-s_j^{\text{market}}.
$$

The basis curve is piecewise-constant forward in this path. Exact mode solves
the tolerance-scaled system and may retain the effective inverse Jacobian;
approximate mode minimizes the fit subject to smoothness regularization. The
result contains the basis-bearing `CrossCurrencyMarket_`, FX forwards at the
basis knots, fit diagnostics, and optional matrices.

For `nInstruments` quotes and `nBasisParameters` basis parameters, the staged
forward Jacobian has shape `nInstruments x nBasisParameters`; the effective
inverse has shape `nBasisParameters x nInstruments`.
Both matrices belong to `CrossCurrencyCalibrationDiagnostics_` on the staged
result. `instrumentNames_` labels forward-Jacobian rows and effective-inverse
columns in instrument input order. Names are labels only and may repeat; the
integer position is authoritative. `parameterKnotDates_` labels
forward-Jacobian columns and effective-inverse rows in `spec.knotDates_` order,
which is the piecewise-constant basis curve's right-forward parameter order.

## Joint Domestic, Foreign, and Basis Calibration

`CalibrateJointXccyMarket` solves one residual system over three ordered groups:

1. every domestic `JointCurveDeclaration_`, in declaration order;
2. every foreign declaration, in declaration order; and
3. the `XccyBasisCurveDeclaration_`.

Within each declaration, parameter columns follow its representation:

| Parameterization         | Columns per declaration                        |
|--------------------------|------------------------------------------------|
| `PIECEWISE_CONSTANT_FWD` | right-hand forwards in knot order              |
| `PIECEWISE_LINEAR_FWD`   | left/right forward pair at each knot           |
| `LOG_DISCOUNT`           | future-knot log discount factors               |
| `ZERO_RATE`              | future-knot continuously compounded zero rates |

Residual rows use the same group order: domestic instrument groups, foreign
instrument groups, then XCCY quotes. `parameterRanges_` and `residualRanges_`
name every contiguous slice and give its zero-based `offset_` and `size_`.
`jacobianAtSolution_` therefore has shape `total residuals x total parameters`.
The smoother is block diagonal by declaration; cross-block Jacobian entries
come from pricing and curve routing, not regularization.

The result retains both solved currency blocks, the basis curve, FX forwards,
the fixing snapshot, group and joint diagnostics, market/model/residual vectors,
ranges, and optional forward/effective-inverse Jacobian matrices.
`effJacobianInverse_` has shape `totalParameters x totalResiduals`. Both
matrices live on the top-level joint result rather than inside the domestic,
foreign, or XCCY group diagnostics.

## Analytic and Bumped Jacobians

Both staged and joint calibration accept `ANALYTIC` and `BUMPED`. A
default-constructed staged `CrossCurrencyCalibrationOptions_` selects
`ANALYTIC` and requests both matrices. The one-argument staged overload is
equivalent to passing those defaults. At the accepted exact solution, the
exposed forward matrix is the unscaled analytic residual Jacobian. Staged
diagnostics record this as `jacobianScaling_ = "unscaled"`.

The effective inverse is the weighted pseudoinverse formed from the solver's
tolerance-scaled Jacobian at that same solved state; it is not the literal
inverse of the exposed forward matrix. Staged diagnostics record
`effJacobianInverseScaling_ = "solver_scaled"` and
`residualTolerance_ = spec.tolerance_`. For a raw decimal quote perturbation
$\Delta q$, write $E$ for the effective inverse. The parameter move is

$$
\Delta x = E\,\Delta q / \mathrm{residualTolerance}.
$$

Exact analytic calibration may produce both matrices. Exact bumped calibration
produces only the effective inverse. Approximate calibration produces neither,
and the forward/inverse options can suppress their computations independently.
The staged availability fields describe that outcome without requiring callers
to infer intent from an empty matrix:

| Solve mode    | Jacobian mode | Requested forward Jacobian | Requested effective inverse |
|---------------|---------------|----------------------------|-----------------------------|
| `EXACT`       | `ANALYTIC`    | `available`                | `available`                 |
| `EXACT`       | `BUMPED`      | `not_available_for_mode`   | `available`                 |
| `APPROXIMATE` | `ANALYTIC`    | `not_available_for_mode`   | `not_available_for_mode`    |
| `APPROXIMATE` | `BUMPED`      | `not_available_for_mode`   | `not_available_for_mode`    |

For either matrix, a false compute flag takes precedence and reports
`not_requested`. Unavailable matrices use an empty numeric carrier. A requested
exact inverse is additionally verified against the at-solution residual
response (J/T x E must reproduce the identity to 1e-7); a rank-deficient or
ill-conditioned quote map fails that check and reports
`not_available_for_mapping` with an empty matrix rather than publishing a
finite-but-wrong inverse.

Joint XCCY analytic calibration is fail-fast. Every domestic and foreign
declaration must satisfy the joint curve AAD gates, including `ACT_365F`, a
supported curve representation and templated instrument route, and consistent
discount/forward slot usage. Every XCCY plan mode (`FIXED`, `RESETTABLE`, and
`MARK_TO_MARKET`) is supported when its plan and fixing identities are valid.
If any analytic gate fails, the exception identifies the ineligible currency,
declaration, instrument, or reset. Select `BUMPED` explicitly to run the same
valid residual system without the analytic eligibility requirement.

## Surface Availability

- **Core/public C++:** staged XCCY has full options and both matrices on
  `CrossCurrencyCalibrationDiagnostics_`; joint XCCY has full options and both
  top-level matrices. The public facade has read-only helpers for each.
- **Python:** staged XCCY has both overloads, options, matrices, axes, scaling,
  and availability metadata under `result.diagnostics`, with
  trailing-underscore and snake-case aliases. Joint XCCY has options, named
  ranges, a forward Jacobian, and an effective inverse at the result top level.
- **Excel:** staged settings select the Jacobian mode and independent compute
  flags; `XCCYCALIBRATIONRESULT.GET` exposes both matrices, both axes,
  tolerance, scaling, and availability. Joint settings expose both matrices
  through `JOINTXCCYCALIBRATIONRESULT.GET`.

## Examples

The three standalone programs under `dal-cpp/examples/` exercise the staged,
joint, and pricing surfaces declared in `dal-cpp/dal/curve/xccycalibration.hpp`
and `dal-cpp/dal/curve/xccyjointcalibration.hpp`. The snippets below condense
their real call sequences; class and enum names, factory functions, and
include paths match the current source. See the citations in each example.

### Staged basis-only calibration

`xccy_curve_calibration` performs staged basis-only calibration against
supplied domestic and foreign curve blocks and prints fit diagnostics,
including the FX spot and maximum residual, plus elapsed time. See
[`dal-cpp/examples/curves/xccy_curve_calibration/`](../../dal-cpp/examples/curves/xccy_curve_calibration)
for a runnable version.

```cpp
// from dal-cpp/examples/curves/xccy_curve_calibration/xccy_curve_calibration.cpp
#include <dal/platform/platform.hpp>
#include <dal/platform/initall.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/xccycalibration.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/date.hpp>
#include <dal/utilities/timer.hpp>

using namespace Dal;

RegisterAll_::Init();
const Date_ today(2024, 1, 15);
XGLOBAL::SetEvaluationDate(today);

// Pre-calibrated domestic and foreign CurveBlock_ objects are inputs; only the
// basis-curve parameters are solved. The example builds them with the file-local
// MakeXccyBlock helper on top of NewDiscountPWLF.
CrossCurrencyCalibrationSpec_ spec;
spec.today_              = today;
spec.basisPair_          = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
spec.domesticCurveBlock_ = MakeXccyBlock("usd_ois", "USD", today, 0.02);
spec.foreignCurveBlock_  = MakeXccyBlock("eur_ois", "EUR", today, 0.01);
spec.fxSpot_             = 1.10;
spec.knotDates_          = {Date::AddMonths(today, 6), Date::AddMonths(today, 12), Date::AddMonths(today, 24),
                            Date::AddMonths(today, 60), Date::AddMonths(today, 120)};

// Each CrossCurrencySwap_ carries its market-implied par spread on the foreign
// leg; the example prototypes every swap against a quote market to derive them
// before calibration. maturities and marketSpreads are parallel vectors.
for (int i = 0; i < static_cast<int>(maturities.size()); ++i) {
    spec.instruments_.push_back(
        Handle_<CrossCurrencySwap_>(new CrossCurrencySwap_(MakeXccySwap(today, marketSpreads[i], maturities[i]))));
}

Timer_ timer;
timer.Reset();
const auto result = CalibrateCrossCurrencyMarket(spec);
const auto elapsedMs = timer.Elapsed<milliseconds>();
// result.diagnostics_ exposes residuals_, marketRates_, modelRates_, and the
// optional effJacobianInverse_ and jacobian_ matrices described above.
```

### Joint domestic, foreign, and basis calibration

`xccy_mtm_calibration` builds known domestic, foreign, and basis curves,
derives self-consistent quotes, supplies an immutable fixing snapshot for an
already-started MTM swap, and recovers five declaration blocks across the
domestic, foreign, and basis groups in one joint calibration. It prints the
convergence residual, Jacobian shape, block ranges, and parameter-recovery
errors. See
[`dal-cpp/examples/curves/xccy_mtm_calibration/`](../../dal-cpp/examples/curves/xccy_mtm_calibration)
for a runnable version.

```cpp
// from dal-cpp/examples/curves/xccy_mtm_calibration/xccy_mtm_calibration.cpp
#include <dal/platform/platform.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/xccyjointcalibration.hpp>
#include <dal/indice/fixingsnapshot.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/time/datetime.hpp>

using namespace Dal;

const Date_ today(2025, 1, 16);
const DateTime_ valuationTime(today, 9, 0);
const CurrencyPair_ pair(Ccy_("USD"), Ccy_("EUR"));

// Already-started MTM swap: one historical fixing each for the domestic rate,
// foreign rate, and FX index. MarketFixingSnapshot_ is the immutable map the
// joint solver retains on the result.
MarketFixingSnapshot_::values_t observations;
observations["USD-JOINT-3M"][historicalFixing] = 0.040;
observations["EUR-JOINT-3M"][historicalFixing] = 0.030;
observations[FxIndexName(pair)][historicalFixing] = 1.20;
const Handle_<MarketFixingSnapshot_> fixings(new MarketFixingSnapshot_(observations));

// domestic_, foreign_, and basis_ each carry declarations and instrument
// groups; the example builds them with five knots per curve and quotes the
// basis swaps off a known truth market.
JointXccyCalibrationSpec_ spec;
spec.valuationTime_      = valuationTime;
spec.pair_               = pair;
spec.collateralCurrency_ = pair.domestic_;
spec.fxSpot_             = 1.10;
spec.domestic_           = domestic.declaration_;
spec.foreign_            = foreign.declaration_;
spec.basis_              = basis;
spec.fixings_            = fixings;
spec.tolerance_          = 1.0e-10;
spec.initialGuess_       = 0.005;

const JointXccyCalibrationResult_ result = CalibrateJointXccyMarket(spec);
// result.converged_, jointMaxAbsResidual_, jacobianAtSolution_,
// parameterRanges_, and residualRanges_ cover every declaration block; the
// example cross-checks recovered parameters against the known truth.
```

### Pricing fixed, resettable, and MTM swaps

`xccy_reset_pricing` prices future fixed, resettable, and MTM swaps against
piecewise-constant discount, projection, and basis curves, validates their
reset and notional behavior, and prices an already-started MTM swap from an
immutable snapshot of historical domestic-rate, foreign-rate, and FX fixings.
See [`dal-cpp/examples/curves/xccy_reset_pricing/`](../../dal-cpp/examples/curves/xccy_reset_pricing)
for a runnable version.

```cpp
// from dal-cpp/examples/curves/xccy_reset_pricing/xccy_reset_pricing.cpp
#include <dal/platform/platform.hpp>
#include <dal/platform/initall.hpp>
#include <dal/curve/xccycalibration.hpp>
#include <dal/curve/xccypricing.hpp>
#include <dal/indice/fixingsnapshot.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/time/datetime.hpp>

using namespace Dal;

RegisterAll_::Init();
const Date_ today(2025, 1, 16);
const DateTime_ valuationTime(today, 9, 0);

// Config selects one of FIXED, RESETTABLE, or MARK_TO_MARKET notional handling;
// BuildXccyCashflowPlan returns the period and reset schedule the pricer walks.
const CrossCurrencySwapConfig_ config = Config(XccyNotionalMode_::Value_::MARK_TO_MARKET);
const XccyCashflowPlan_ plan = BuildXccyCashflowPlan(start, maturity, config);

// XccyMarketView_ bundles discount, forward, and basis curve slots plus FX
// spot. The example fills view.domestic_ and view.foreign_ from
// Tape::JointCurveBlock_<double> records built out of a CrossCurrencyMarket_.
XccyMarketView_<double> view;
view.valuationTime_      = market.ValuationTime();
view.pair_               = CurrencyPair_(market.DomesticCcy(), market.ForeignCcy());
view.collateralCurrency_ = market.CollateralCurrency();
view.fxSpot_             = market.FxSpot();
view.domestic_           = &domestic;
view.foreign_            = &foreign;
view.basis_              = market.BasisCurve();

// ResolveXccyNotionals fills the per-period domestic notionals and the
// mtmDeltas_ vector of changes in outstanding principal. PriceXccyParSpread
// returns the par basis spread on the configured quoted leg. The example
// asserts the direct pricer agrees with CrossCurrencySwap_::Precompute.
const Handle_<MarketFixingSnapshot_> fixings(new MarketFixingSnapshot_());
const XccyResolvedNotionals_<double> notionals = ResolveXccyNotionals<double>(plan, view, *fixings);
const double parSpread = PriceXccyParSpread<double>(plan, view, *fixings);
```

The same joint-calibration workflow is available through the dedicated
[Python interface](../python/README.md), with a runnable
[`007.xccy_joint_calibration.py`](../../dal-python/examples/007.xccy_joint_calibration.py).

### Rolling principal in native and script pricing

[`xccy_mtm_principal`](../../dal-cpp/examples/curves/xccy_mtm_principal/)
receives USD 3M against EUR 6M on a two-quarter swap with zero spread, zero
basis and no payment lag. It exports the trade with `NewXccyScriptInstrument`,
reloads the JSON and compares `EvaluateXccyScript` with `PriceXccyContract`.

```bash
cmake --build build/Release-linux --target xccy_mtm_principal
ctest --test-dir build/Release-linux -R '^xccy_mtm_principal$' -V
```

With spot 1.10 USD per EUR and a flat zero EUR curve, the USD payment at
the August 4, 2027 reset depends on the USD curve. At 4% the receiver recovers
110 USD and advances 113.514709 USD, paying 3.514709 USD net. At −2% the
receiver collects 1.716332 USD net. Each currency uses the same curve for
forecasting and discounting, so each floating loan prices at par and both
implementations report zero swap PV to rounding precision.

## Performance Smoke Surface

`xccy_perf` emits 24 unique timing rows. They cover four pricing cases (future
fixed, resettable, and MTM plus started MTM), staged calibration including the
reset-aware analytic case, and joint calibration. The separate scheduled
Linux and Windows benchmark workflow executes this target; it is not in the
paired base/head regression allowlist. Its role is execution-smoke and
reporting coverage rather than a regression threshold gate.

## See Also

- [Yield-curve construction](../yield-curves/construction.md) — curve declarations and single or
  multi-curve calibration.
- [Yield-curve Jacobian](../yield-curves/jacobian-risk.md) — Jacobian layouts and
  inverse-Jacobian risk.
- [Underdetermined search](../methodology/underdetermined_search.md) — exact and approximate
  solver behavior.
