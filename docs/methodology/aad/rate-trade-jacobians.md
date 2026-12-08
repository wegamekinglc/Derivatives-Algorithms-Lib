# Rate-Trade Jacobians

Compute a trade PV Jacobian over an ordered axis of native curve parameters.
The compressed route uses the [structural Jacobian planner](structural-jacobians.md)
with supports proved from consumed curves, base dependencies and trade
conventions.

## Rate-trade dependency provider

[`dal/curve/ratestructuraljacobian.hpp`](../../../dal-cpp/dal/curve/ratestructuraljacobian.hpp)
provides `CaptureRateStructuralJacobian`, `PlanRateStructuralJacobian` and
`SameRateStructuralJacobianStructure` for the closed deposit, FRA, future, OIS,
IRS, basis-swap and XCCY trade families. Capture takes ordered trades, the
current `RatePricingMarket_` and an explicit ordered input axis. A
`RateCurveParameterCoordinate_` contains a market component key and its
zero-based free-parameter ordinal, using the same layout as
`DescribeCurveFreeParameters`. LogDF anchors are pinned; PWLF left/right
parameters are distinct coordinates.

The provider resolves the same consumed curve roots as pricing and follows their
complete exact-family base closure. Each row conservatively includes every
requested coordinate belonging to a consumed curve or reachable base. It uses
full component blocks, including a forecast with a currently zero contribution.
Interleaving component coordinates preserves their actual input column positions.
For example, with axis `[C, D, A, E, B]`, bases `C -> B` and `E -> A`, an IRS
using forecast C/discount A has support `[0, 2, 4]`; a deposit discounted on D
has `[1]`; an FRA using forecast E/discount A has `[2, 3]`. These rows need two
greedy colors.

```cpp
#include <dal/curve/ratestructuraljacobian.hpp>

const Dal::Vector_<Dal::RateCurveParameterCoordinate_> axis = {
    {"C", 0}, {"D", 0}, {"A", 0}, {"E", 0}, {"B", 0}
};
const auto descriptor = Dal::CaptureRateStructuralJacobian(trades, market, axis);
const auto plan = Dal::PlanRateStructuralJacobian(descriptor);
```

Here `trades` and `market` are the caller's current immutable request snapshots.
Check `Available()` and `Reason()` before constructing a numeric plan when
unavailable proof is an expected outcome. Unknown or derived curve classes,
missing consumed curves, incomplete base graphs, unresolved XCCY routing,
unregistered XCCY consumed roots and unrepresentable parameter layouts report
unavailable proof. `RowSupport` and plan construction reject it. Missing input
keys, duplicate physical independent coordinates and out-of-range represented
parameter ordinals are invalid requests and throw, including later malformed
coordinates following an unsupported curve. Referenced alias keys are allowed
when each physical independent input appears only once on the axis.

The immutable descriptor owns `InputAxis`, `OutputAxis`, supports and complete
structural records. Copies share this payload; reassign moved-from descriptors
before use. It retains no curve, convention, market handle, Number, tape or raw
pointer. Metadata survives source cleanup and permits concurrent const use.
Empty input/output axes keep their requested shape. Availability proves
dependence; it does not guarantee that current pricing succeeds, for example
when a required historical fixing is missing.

Before reuse, capture the current request again and compare its descriptor with
`plan.Descriptor()` using `SameRateStructuralJacobianStructure`. Equality checks
ordered identities, curve definitions/free-parameter layouts, base and alias
topology, resolved routes, trade/convention fields, actual generated payment,
accrual and observation geometry, valuation time and fixing availability. A
fixing exactly at valuation is included even when the historical-request list
is empty. Curve numerical values may change under matching structure; trade or
fixing scalar changes may conservatively invalidate reuse. Shape, names,
addresses and hash equality alone are insufficient.

Capture does not color a second plan merely to validate a cache hit. Only cold
or invalidated requests construct numeric color/recovery metadata. Capture and
planning provide passive metadata; the execution functions below record current
pricing and return its derivatives.

## Complete rate-trade Jacobians

[`dal/curve/rateparameterjacobian.hpp`](../../../dal-cpp/dal/curve/rateparameterjacobian.hpp)
provides explicit dense and compressed execution:

```cpp
#include <dal/curve/rateparameterjacobian.hpp>

const auto dense = Dal::RateTradeParameterJacobian(trades, market, axis);
const auto descriptor = Dal::CaptureRateStructuralJacobian(trades, market, axis);
const auto plan = Dal::PlanRateStructuralJacobian(descriptor);
Dal::RateJacobianExecutionSettings_ settings;
settings.vectorAdjoints_ = true;
settings.adjointWidth_ = 2;
const auto compressed = Dal::ExecuteRateStructuralJacobian(
    trades, market, plan, settings);
```

Both results own `prices_`, `jacobian_`, `inputAxis_` and `outputAxis_`. The matrix
has one row per positional trade and one column per requested free parameter;
empty dimensions and repeated trade rows retain their shape. Prices keep each
trade's actual PV currency. Derivatives use native curve parameter units and
that row's PV currency; the operation performs no quote mapping, FX spot delta
or currency conversion.

The seven closed deposit, FRA, future, OIS, IRS, basis-swap and XCCY swap families
use the existing pricing formulas, schedules, fixings and routing. Curves must use the
four exact native representations: piecewise-constant forwards, piecewise-linear
forwards, log-discount nodes or zero-rate nodes. Every transitive base is rebuilt
actively, preserving shared curves. Selected free parameters are independent;
an unselected curve still transmits risk from a selected base.

Dense execution uses the direct full-support planner. Strict compressed execution recaptures the
current complete structure and requires equality with the supplied plan before
binding or seeding. Matching numeric curve changes re-record current derivatives;
changed trade terms, geometry, fixings, layouts or routing require a fresh plan.
Unavailable proof or stale identity raises an exception. Choose dense execution
explicitly when appropriate.

The explicit cached-plan overload provides dense fallback for the current request:

```cpp
const auto result = Dal::RateTradeParameterJacobian(
    trades, market, axis, plan, settings);
```

It captures current structure once. A matching proven descriptor reuses the
coloring on a fresh recording; an unavailable or mismatched descriptor executes
densely with the current trades and requested axis. Row additions, changed terms
and reordered inputs therefore retain the current complete matrix. The supplied
plan stays unchanged. Invalid inputs, failed pricing or insufficient budgets
still raise exceptions. In particular, a compressed request can fit its budget
while the larger dense fallback does not. Direction/sweep counts describe the
strategy that actually executed. The strict compressed function above retains
stale-plan rejection.

The default is scalar adjoints with width one. Vector adjoints use the requested
native width and report actual `reverseDirections_` and `reverseSweeps_`.
Proven zero rows need no reverse. Each call owns its recording scope and restores
the caller's mode, including on failure. Independent threads may share a const
plan and use separate calls; nesting inside an active recording is rejected.

`numericPayloadBudgetBytes_` caps the result and direction matrices together,
including reused plans. It excludes tape storage, price/axis metadata and RSS.
Dense requests check their full numeric extent before constructing row supports.
Invalid or duplicate physical coordinates, failed pricing, non-finite PVs or
derivatives, and insufficient budgets raise exceptions without publishing a
partial matrix.

Compare complete request costs when choosing between the two functions: include
capture for cold plans, current identity validation for reused plans, preparation,
recording, all reverse blocks, recovery, result storage and cleanup. Fewer reverse
directions alone do not establish a speed advantage.

## Choosing a strategy

Use ordinary dense execution for an unmeasured workload. It performs no
structural capture, trial requests or timing-based tuning. Compression and the
cached-plan overload are explicit choices after measuring the caller's complete
workload. Include initial plan construction and invalidation frequency when
deciding whether a cache can pay for itself.

Short cashflow portfolios can cost more with compression, including after plan
reuse: complete identity validation and recovery can exceed the saved reverse
work. Fewer colors or fewer vector blocks alone do not select a faster strategy.
Compare equivalent complete matrices, scalar/vector settings and cold/reused
requests rather than multiplying axis counts by an isolated reverse time.

The native active type provides scalar and fixed-width vector reverse execution.
There is no executable forward adapter for this closed financial path; an
input-poor/output-rich shape cannot select a theoretical forward implementation.
Weighted risk still uses its direct VJP rather than building a full matrix.
