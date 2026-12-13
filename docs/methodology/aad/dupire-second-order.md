# Fixed-Plan Dupire Quote Greeks

This request returns price, quote Vega and quote Hessian products for a
registered European call and PDE plan. See
[Dupire calibration quote adjoints](dupire-quote-risk.md) for the first-order
calibration pullback used by Hybrid Monte Carlo.

## Preparing the Plan

The core C++ header `dal/model/dupirequotesecondorder.hpp` exposes
`PrepareDupireEuropeanCallQuoteRisk` for the registered six-quote plan. Pass a
snapshot from `CalibrateDupireWithRisk`, the one-year European call struck at
105, and the fixed `{0.8, 81, 64}` log-spot grid. Preparation checks the
registered snapshot, including its exact spreads, sampled base volatilities,
grids and bands, then certifies positive stencil, PDE boundary and Thomas pivot
margins. The [core test setup](../../../dal-cpp/tests/model/test_dupire_quote_second_order.cpp)
shows how to build the registered snapshot. The
[runnable C++ example](examples.md#pointwise-second-order-aad-and-dupire-quote-greeks)
prints the quote axis, Vega and Hessian products with pointwise and shared AAD.

## Quote Axis and Hessian Products

Call `EvaluateDupireQuoteSecondOrder(plan, plan.InputAxis(), directions)` with
one row per direction and six columns. The supplied quote IDs, strikes and
maturities must match the plan axis in order. The zero-based IDs `quote:0`
through `quote:5` traverse strikes 75, 105 and 135, with maturities 0.4 and 1.2
years within each strike. The result owns the axis and the numeric data exposed
by `Risk()`. For each signed direction $v$, the directional derivative is
$g^T v$ and the corresponding row of `HessianProducts()` is $Hv$, where $g$ and
$H$ are the gradient and Hessian of the call price in the quote coordinates.
For a $+1$ seed at `quote:3` and zeros elsewhere, columns 3, 2 and 1 give
Volga, cross-tenor and cross-strike curvature, respectively.

The coordinates are additive decimal implied-volatility spreads.
`QuoteUnit()` returns `decimal-vol`. Each Vega is in price units per unit
decimal volatility, and each Hessian entry is in price units per squared
decimal-volatility unit. For reporting per volatility point, multiply Vega
by 0.01 and Hessian entries by 0.0001.

The quote identity accepts both signs of zero and returns the canonical
`+0.0` at the registered zero in `Risk().Point()`. Nonzero spreads must match
the registered binary64 representation exactly. A nonzero subnormal spread at
the registered zero is rejected even with denormals-are-zero (DAZ) enabled.
`Risk().Directions()` preserves the submitted seeds, including signed zeros.

## Floating-Point Environment

Use binary64 with round-to-nearest (`FE_TONEAREST`) and gradual underflow
for both preparation and evaluation, with DAZ and flush-to-zero disabled.
Both entry points check the rounding mode on the calling thread before
recording. A different mode or a failed rounding-mode query raises
`UNSUPPORTED_OPERATION/VALIDATION` with no direction index. The message
identifies the entry point and the active mode or query failure. The caller
controls the rounding mode and subnormal handling. A subnormal seed can still
appear in `Directions()` with DAZ enabled while contributing zero to the
directional derivative and HVP.

## AAD Execution and Budgets

The derivatives include both the quote-to-local-volatility calibration and
the local-volatility-to-price PDE rollback, with the plan's bands and grids
fixed. A zero-row, six-column request returns the price and Vega vector.
`Risk().Pointwise()` gives the original execution record for zero or one
direction. A routine one-direction request records once and performs one
native reverse sweep. The tridiagonal Thomas solves keep their primal
operation order and use an analytic tangent solve and two transposed solves
per rollback step to propagate the ordinary and directional adjoints into the
calibration graph.

The narrow Thomas and shared recordings use the same primal formula for each
matrix entry. For a coefficient of the form $a + b\sigma^2/2$, they record
the local derivatives $b\sigma$ and $b$ directly. Adjacent rows clamped to
the same endpoint of the local-volatility surface share the three coefficients.
Each row still has its own pivot and elimination step.

For shared AAD, an elimination or substitution of the form $a - bc$ with
three active operands takes one graph node. The product and the subtraction
still round separately, and both pass the usual range checks. The tangent
sweep computes the product tangent before subtracting it. The reverse sweep
updates $a$, then $b$ and $c$ in order, even when operands share a slot.
Passive operands use the ordinary multiplication and subtraction operators.

The narrow Thomas path admits nonzero seeds with maximum absolute component
in $[2^{-20}, 2^{20}]$ and minimum nonzero absolute component at least
$2^{-20}$ times that maximum. It checks derivative range and guards the
tangent and transposed solves before near-cancelled differences feed another
substitution step. A guard hit reruns the direction from the original inputs
with the scalar wide-precision tape. The execution record counts the abandoned
recording and any reverse sweep it started.

For two or more rows, `Risk().Shared()` gives the original shared AAD
execution record. A routine request records one primal graph. Two or three
rows take one tangent sweep and one reverse sweep. Four or five rows take
two of each. A tight [recording budget](second-order.md#ownership-and-budgets)
can split a two-row request into two sweeps of each kind on the same graph.

If shared recording or propagation triggers numerical protection, the driver
releases the shared graph and reruns the full request through scalar pointwise
AAD in a private arena, using wide precision for the nonzero directions and the
gradient. The public pointwise and shared arenas retain capacity independently.

The optional `AAD::SecondOrderOptions_` sets two byte limits.
`numericPayloadBudgetBytes_` covers the owning doubles for the price, point,
Vega, directions, directional derivatives and HVPs. For $M$ directions the
requirement is `AAD::SecondOrderPayloadBytes(6, M)`, or $104(1+M)$ bytes.
`recordingCapacityBudgetBytes_` bounds the active arena's tape capacity and
admitted workspace, including retained capacity in use and recording and
propagation scratch. The same cap applies to a protected rerun. A cap
violation raises `BUDGET_EXCEEDED` at the applicable stage. The limits cover
these requests' numeric payload and tape workspace, respectively. Process
memory also includes the plan, metadata and other retained arenas.
