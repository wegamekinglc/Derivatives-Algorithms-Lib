# Dupire Calibration Quote Adjoints

This guide follows a first-order pullback from adjoints on a frozen calibrated
surface to its input volatility spreads. Use the
[fixed-plan European quote Greeks](dupire-second-order.md) for Vega and
Hessian products through a specific local-volatility PDE.

## Discrete Dupire Calibration Pullback

The C++ functions in `dal/model/dupirerisk.hpp` map numeric local-volatility
node adjoints to additive implied-volatility spread quotes. Quote rows are
strikes and columns are maturities. Spreads use absolute decimal volatility;
`0.01` is one volatility point. Surface rows are spots and columns are model
times, matching `LocalVolSurfaceData_`.

The public header `dal-public/src/dupirerisk.hpp` also accepts `BSModelData_`
as a flat base IVS, preserving its spot, rate and dividend yield. Python exposes
the same frozen boundary with built-in and custom IVS inputs; see the
[Python quote-risk interface](../../python/README.md#dupire-quote-risk).

```cpp
#include <dal/model/dupirerisk.hpp>
#include <dal/model/ivs.hpp>

AAD::MertonIVS_ base(100.0, 0.2, 0.08, -0.1, 0.15);
DupireRiskInputs_ inputs{{75.0, 105.0, 135.0}, {0.4, 1.2},
                         Matrix_<>(3, 2, 0.0), {60.0, 100.0, 140.0}, 10.0,
                         {0.5, 1.0}, 0.5};
const auto calibration = CalibrateDupireWithRisk(base, inputs);
const auto& surface = *calibration.Surface();
DupireParameterAdjoints_ seeds{
    calibration, Matrix_<>(surface.vols_.Rows(), surface.vols_.Cols(), 1.0)};
const auto risk = PullbackDupireCalibration(calibration, seeds);
// TotalAdjoints() differentiates the sum of surface nodes in this example.
```

`CalibrateDupireWithRisk` copies configuration and the display name before
sampling. Its immutable snapshot owns the base IVS samples needed by the
existing central-difference stencil and ATM band selection, deterministic
carry, complete quote/grid definition and numeric calibrated surface.
The snapshot and direct `DupireCalib<double>` use one compiled scalar
stencil so that callers with different floating-point contraction settings
obtain the same node values for the same base samples and quotes.
Subsequent pullbacks use those samples after the original IVS changes or is
destroyed. The derivative holds these inputs fixed and follows the discrete
`1e-4` relative strike/time stencil with the original base-band boundary copies.

The caller supplies numeric surface adjoints. A separate native recording
replays calibration, validates its primal surface and adds each output seed,
including copied boundary aliases. The seed's complete calibration identity
must match; dimensions and display names alone cannot establish compatibility.
When ordinary active replay fails the primal check, a checked replay uses scalar
call prices with the original active-expression derivatives after checking
call-level rounding disagreement. It propagates the discounted Black-leg
rounding bounds through the maturity difference, strike slope, curvature and
carry numerator to bound the local volatility. Both the active value and a
fresh scalar calibration must lie inside this interval before the scalar
local-volatility value becomes the replay primal, with derivative one along
the active expression. This covers contraction across call prices and stencil
operations while preserving the numeric calibration. Unresolved intervals and
larger disagreements fail explicitly; the final surface check remains
relative/absolute `1e-12` before reverse propagation.
Zero and negative seeds are supported. Nonfinite quotes/seeds, invalid grid
spacing, unresolved or nonpositive call curvature and nonpositive local
variance fail explicitly. Independent nested recordings remain unsupported.

An optional `DupireDirectQuoteAdjoints_` carries the quote definition and an
additional numeric contribution. Its ordered quote axes and values must match.
`CalibrationAdjoints()`, `DirectAdjoints()` and `TotalAdjoints()` preserve the
separate contributions to `C_quote^T g_surface + g_direct`. No path averaging or
reporting conversion is applied here. Results own ordinary numeric matrices,
the calibration snapshot, method `NativeAADCalibrationVJP` and unit `decimal-vol`.

The owning common C++ boundary in `dal-public/src/calibrationrisk.hpp` and its
Python factories also
accept this snapshot and preserve these layouts, direct-quote identity,
method and units. It returns the same passive result type as captured curve
provenance; see the [common calibration interface](../../yield-curves/jacobian-risk.md#common-passive-c-calibration-pullback).

## Hybrid Valuation to Dupire Quotes

`dal-public/src/dupirerisk.hpp` connects an existing `ValueByMonteCarloWithRisk`
result to its calibration snapshot. Select the local-volatility component by
name and use the snapshot's surface when constructing the Hybrid model:
`NewDupireModelData(name, calibration, index, currency, factor, maxStep=1/12)`
provides a detached one-factor model with `equity` and `rate` components,
preserving the frozen spot and deterministic carry. Python and
[Excel](../../excel/README.md#dupire-quote-risk) expose the same convenience.

```cpp
#include <dal-public/src/dupirerisk.hpp>

// valuation was produced with calibration.Surface() in component "equity".
const auto quoteRisk = PullbackDupireScriptRisk(valuation, calibration, "equity");
const auto& quoteGradient = quoteRisk.QuoteRisk().TotalAdjoints();
const auto& retainedPrice = quoteRisk.Valuation().Values();
```

The adapter restores the result's retained numeric model snapshot, checks its
complete model axis and the selected component's surface, and maps raw model
ordinals to spot-major/time-minor seeds. Runtime component ordering determines
the mapping; display labels and report factors cannot replace it. All surface
inputs must be selected, including coordinates whose computed risk is zero.
Missing inputs, changed grids/values, inconsistent model coordinates,
price-only execution and unsupported valuation methods fail explicitly.

The operation performs a separate calibration reverse after the existing
valuation. It does not run Monte Carlo or reread history. Direct quote inputs
are **PV adjoints**, with any cashflow discount already included; they are
added once without another discount or path normalization. To combine compatible
trades, extract each seed with `ExtractDupireParameterAdjoints`, sum their raw
matrices after checking `calibration_.Matches`, and call the core pullback once.

The wrapper retains the passive valuation and quote result. Its method joins
the source method with `ThenNativeAADCalibrationVJP`. An expired source produces
zero calibration risk. A `NativeAADWithRetrainedPolicySecant` source keeps that
mixed-method label: multiplying its model-coordinate secant by the calibration
Jacobian does not establish a full quote-bump/recalibrate/retrain estimator.

## Automatic C++ Dupire Risk Requests

`dal-public/src/dupireriskrequest.hpp` plans and executes one scalar Hybrid
valuation followed by the frozen Dupire quote pullback:

```cpp
#include <dal-public/src/dupireriskrequest.hpp>

DupireScriptRiskRequest_ request;
request.numPaths_ = 257;
request.quotes_.inputs_ = Vector_<String_>{"quote:3", "quote:0"};
request.quotes_.reportFactors_ = Vector_<>{0.01, 0.01};
request.valuation_.evaluationDate_ = Date_(2026, 9, 12);
const auto plan = PlanDupireScriptRisk(product, model, calibration, "equity", request);
const auto result = ValueByMonteCarloWithDupireRisk(plan);
const auto perVolPoint = result.QuoteRisk().ReportedJacobian();
```

The passive owning plan exposes the complete input axis, every required surface
coordinate in native order, quote selection and numeric payload before history
resolution or worker submission. It seals product/model/settings data, including
nested surfaces and correlations. Mutating or destroying caller data does not
change later execution. This entry accepts exact native Hybrid graphs with BS
or local-vol equities, constant correlation and one flat domestic rate provider.
Target spot, dividend, rate, surface grids and surface values must match the
calibration. Custom archive types are rejected before serialization.

An explicit `DupireQuoteBinding_` associates a script constant ordinal with a
source-scoped quote ID. Both must be unique, and their native values must agree.
The caller declares that dependency; matching display names cannot infer it.
Required constant columns follow all mandatory surface columns in binding order.
Their fixed-surface partials are added once after calibration mapping. Checked
external `CalibrationDirectQuoteAdjoints_` are an alternative; supplying both
forms rejects. External Dupire direct identity compares quote axes and values,
independently of the fixed base IVS.

`request.quotes_.numericPayloadBudgetBytes_` bounds the combined retained numeric
result: one scalar value, S surface derivatives, B bound-constant derivatives
and three full Q-quote contribution matrices, or `8 * (1 + S + B + 3 * Q)` bytes.
Subset and empty quote selections retain the same payload for fixed bindings.
The budget excludes source/archive/metadata, plan/input storage, getter copies
and temporary worker/tape/VJP arrays; it is not a process-memory limit.

`PlanDupireScriptRisk` captures an omitted evaluation date without reading
global fixings. An explicit fixing snapshot is authoritative even when empty.
Without one, each call to `ValueByMonteCarloWithDupireRisk` captures the
required global history after successful preflight.

`RecalibrateDupireScriptRisk` returns a new plan and leaves the original
unchanged. It reuses the plan's fixing snapshot or freezes the required
global fixings available at recalibration. This includes the original fixings
for [delayed payments](../script_engine.md#retained-observations-and-payment-dates)
through the payment date. Valuing or recalibrating the new plan never rereads
global history.

If a required fixing is missing, recalibration still returns a plan.
Valuation preparation raises `MissingFixing` before worker submission.
The error reports `source=ExplicitSnapshot` for a supplied or frozen snapshot
and `source=GlobalSnapshot` for a plan without one.

Empty quote selection preserves the native smoothed estimator and all mandatory
valuation derivatives. The scalar valuation retains fixed-calibration provenance.
The combined method preserves expired and mixed-policy labels. Result getters
expose passive values and detached report projections without history lookup,
valuation or another reverse.
