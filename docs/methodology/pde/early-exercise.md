# Bermudan and American PDE Pricing

`PDE::EvaluateEarlyExercisePde` prices one-dimensional Black–Scholes vanilla
calls and puts with constant nonnegative volatility and piecewise-constant,
deterministic interest rates and continuous dividend yields. Bermudan exercise
uses dated obstacle projection; American exercise uses a theta/penalty solve.
Requests and results own their passive data. The implementation is in
`dal-cpp/dal/math/pde/earlyexercisepde.hpp` and
`dal-cpp/dal/math/pde/earlyexercisepde.cpp`.

This price interface returns `double` prices and diagnostics. The separate
[core risk request](#owning-core-risk-request) adds fixed-plan full-repricing
Delta, finite-scale Gamma, Vega and carry partials. Early-exercise risk is
available through core/public C++, Python and Excel projections described
[below](#public-python-and-excel-risk-projections). For market local volatility
use the [market Dupire grid price request](#market-local-volatility). All these
requests cover passive vanilla payoffs with deterministic continuous carry.

## Market local volatility

`EvaluateMarketIvEarlyExercisePde` prices a Bermudan or American call or put
from a successful certified `MarketIvDupireResult_`. The request owns a
contract, the immutable grid and its calibration snapshot, and solver
settings. Evaluation date must equal the snapshot date. Maturity must be
covered by the volatility grid and, for a term-structure market, by the last
forward/discount knot. The snapshot supplies spot and continuously compounded
carry from piecewise-linear log forward and log discount. All times use
ACT/365F.

The spot-grid diffusion coefficient is $S_i^2\sigma(t,S_i)^2/2$. Volatility
is interpolated linearly in model time and log spot. Time before the first
volatility column uses that column. Spots below and above the source grid
use the nearest edge. The lower PDE endpoint uses the discounted intrinsic
boundary directly. The upper endpoint uses the finite-domain boundary
policy described [below](#scheme-and-defaults). Diagnostics indicate the
short-end and spatial extensions, with the PDE spot grid giving the truncation
point. The rollback time grid includes the surface, carry and exercise knots.
Surface times supplied as fractions of a year need no calendar date.
When a Rannacher damping interval has no representable interior midpoint,
the rollback preserves both knots and takes one fully implicit damped step.
The step carries the damping flag. The added-step count records only extra
substeps.

In Crank–Nicolson, the explicit operator uses local volatility at the source
time and the implicit operator uses it at the target time. Both use the carry
of their own step interval. The monotonicity, projection, complementarity and
failure contracts below apply to this request. The pricing result has method
`MarketIvAmericanThetaPenalty` or `MarketIvBermudanThetaProjection` and
reports the planned and completed interior-node coefficient evaluations.
Implicit steps count one evaluation per interior node. Crank–Nicolson steps
count two. `maxCoefficientEvaluations_` defaults to 100 million and is
checked before rollback. The solve work limit remains separate. Workspace
and result budgets cover the rollback and its diagnostics. The immutable
input grid and calibration are shared with the result.

Core C++ uses `<dal/math/pde/marketivearlyexercisepde.hpp>` and
`Dal::PDE`. The installed SDK re-exports the types and functions in
`<dal-public/src/marketivearlyexercisepde.hpp>`. Supply a dated
`EarlyExercisePdeContract_`, a `MarketIvDupireResult_`, and optional native
settings to `MarketIvEarlyExercisePdeRequest_`. In Python the equivalent is
`dal.MarketIvEarlyExercisePdeRequest_(contract, grid, settings=settings)`
followed by `dal.MarketIvEarlyExercisePdeResult_New(request)`. Results expose
the same grid, exercise, residual and failure accessors as the constant-volatility
result, along with the immutable source and local volatility work diagnostics.
See the [worksheet form](../../excel/README.md#market-local-volatility-early-exercise-pde)
and [numerical tests](../../../dal-cpp/tests/math/pde/test_market_iv_early_exercise_pde.cpp).

### Market quote risk

`EvaluateMarketIvEarlyExercisePdeQuoteRisk` takes an owning request with the
contract, certified calibration snapshot, Dupire grid request, PDE settings,
and paired quote IDs and positive steps. All bumps start from the original
snapshot. The refit shifts the mid and any bid and ask by the same amount in
the supplied unit. Results follow the snapshot's quote order.

Each bucket reports both sides at `h` and `h/2`. The central slope for each
size is `(PV+ − PV−) / (2 × step)`, in per-unit option PV per `decimal_iv` or
`premium`. A move of 0.01 in decimal IV is one volatility point, so multiply
the decimal-IV slope by 0.01 for PV per volatility point. A fitted side
reports its selected start and whether the fit signature changed relative
to the base. Check both slopes around an exercise or fit regime change.

All rollbacks use the same space grid, time steps, carry and event markers.
The largest local-volatility bound among the base and the admitted scenarios
controls the Crank–Nicolson grid. The bound includes a rounding allowance
for interpolation and coefficient assembly. It can give a finer base valuation than the
standalone price call. The standalone price and the risk base agree on the
same plan. Full implicit stepping uses the plan determined by carry, time
anchors and the requested resolution.

A Bermudan bump whose own plan needs more solve work than `max_work_units`
reports `TIME_PLAN` before it can refine the common grid. One solve per time
step determines this requirement. For American options the solve count
depends on the obstacle residual, so the solver checks the limit during
rollback.

The five explicit aggregate budget fields are `max_refits`, `max_rollbacks`,
`max_model_row_evaluations`, `max_grid_work_units` and
`max_peak_numeric_bytes`. Admission reserves up to four refits per bucket
and one rollback per side plus the base. Refits reserve the snapshot fit
setting's row-evaluation limit. For each rollback, grid work reserves the
Dupire nodes, up to two coefficient evaluations per interior node and time
step, and one solve per node and step for Bermudan or the iteration limit
for American. The storage envelope covers candidate snapshots and grids,
fit and export workspace, and the common plan and one live rollback. Under
Crank–Nicolson, the time-step ceiling comes from `max_actual_steps` and the
single-PDE storage limits. A smaller sufficient ceiling can reduce the
reservation. Execution diagnostics report admitted and actual work.

Invalid requests and insufficient aggregate budgets throw before fitting,
Dupire node evaluation or rollback. The base record explains a `BASE_FAILED` result,
whose bucket list is empty. A failed side reports `BUMP`, `FIT`, `GRID`,
`TIME_PLAN` or `ROLLBACK`. Available prices, the other bump size, and later
buckets remain readable in a `PARTIAL` result. Both sides must supply a price
for their central slope to be available.

In Python, construct
`MarketIvEarlyExercisePdeQuoteRiskRequest_(contract, snapshot, grid, quote_ids, steps, *, budget, settings=None)`
with a `MarketIvEarlyExercisePdeQuoteRiskBudget_` and call
`MarketIvEarlyExercisePdeQuoteRiskResult_New(request)`. Read `base.pv`,
`buckets`, `common_time_grid` and `execution`. Missing values are `None`.
See the [worksheet functions](../../excel/README.md#market-local-volatility-early-exercise-pde).

### Portfolio market quote risk

`EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk` takes a
`MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_`. Replace the single
contract with a nonempty vector of `MarketIvEarlyExercisePdeTrade_` records.
Each has a unique nonempty ID (DAL case-insensitive comparison), a contract
and a finite signed weight. All contracts use the snapshot evaluation date,
grid request, quote selection and PDE settings. Maturities, strikes, exercise
styles and exercise dates can differ.

The request uses an already fitted snapshot. For $B$ buckets and $T$ trades,
the five budget checks reserve $4B$ refits, $1+4B$ Dupire exports and
$T(1+4B)$ rollbacks before numerical work. Each contract builds its own
common time grid from the base and the scenarios it can admit. The peak
numeric budget covers the shared grids, retained results and timelines,
and one live rollback. The portfolio execution counts shared work once.
Its step counts sum the contract counts. Each trade's execution covers its
own planning and rollback, so its refit and Dupire counts are zero.

`trades_` follows input order. Each entry exposes `id_`, `weight_` and
unweighted `risk_` with the single-contract schema. Portfolio `base_` and
`buckets_` report weighted sums of the individual PVs and slopes in the
original quote units. Full and half steps are independent. A shared
`BUMP`, `FIT` or `GRID` failure affects every trade on that side.
`TIME_PLAN` and `ROLLBACK` failures are local to the trade. If a contributing
trade lacks a side, the portfolio side reports `AGGREGATION` and its PV and
dependent slope are absent. The opposite side and later buckets remain
available. A missing contributing base gives `BASE_FAILED`. Zero-weight
trades still consume budget and report their own failures, but their
missing values do not invalidate a weighted sum. A weighted result outside
the representable numeric range is unavailable.

See the [Python call](../../python/README.md#portfolio-market-iv-quote-risk)
and [Excel tables](../../excel/README.md#portfolio-market-iv-quote-risk).

## Dates, Carry and Units

The contract supplies explicit evaluation and maturity dates, positive strike,
`CALL`/`PUT`, and `BERMUDAN`/`AMERICAN`. The market supplies positive spot,
nonnegative decimal volatility and a nonempty carry vector. Each carry row
contains an end date, continuously compounded decimal rate and decimal dividend
yield. End dates strictly increase from after evaluation through maturity;
the last row must end exactly at maturity. A row applies from the preceding
end date, or evaluation for the first row. Negative rates and yields are
allowed when the boundary terms remain representable.

Time is calendar-day difference divided by 365, including across leap years.
There is no business-day adjustment or global evaluation-date lookup. Bermudan
exercise dates must strictly increase within `[evaluation, maturity]` and
include maturity; evaluation-date exercise is allowed. American requests must
have an empty exercise-date list.

Carry knots and exercise dates are exact time-grid events. A step never crosses
a carry knot, and Bermudan projection occurs at the event date after rolling
back to it. Additional subdivision times need not be calendar dates: their
`calendarDate_` is absent, rather than rounded to a day. The time grid is in
ascending time order, with zero-based indices. Prices, spot, strike and value
layers share the underlying's quote units, per unit underlying; no notional or
currency conversion is applied.

## Scheme and Defaults

The solver uses a uniform spot grid on `[0, upper]`. The default upper bound is
`4 * max(spot, strike)`; a supplied upper must exceed both. Interior rows use
central differences where their off-diagonal coefficients are nonnegative,
otherwise a monotone upwind drift stencil. `upwindRows_` reports this switch.
The success price is linearly interpolated from the evaluation-date value layer.

Python and Excel use the snake-case setting names below; C++ uses the
corresponding camel-case members with a trailing underscore.

| Setting                        | Default             | Meaning                                                                                 |
|--------------------------------|---------------------|-----------------------------------------------------------------------------------------|
| `grid_points`                  | 401                 | Total nodes, including both endpoints; range 5–100001                                   |
| `upper`                        | Unset               | Resolve to `4 * max(spot, strike)`                                                      |
| `ordinary_steps`               | 500                 | Positive base interval count before event splitting and refinement                      |
| `theta`                        | 1                   | Fully implicit; only 1 and 0.5 are supported                                            |
| `rannacher_intervals`          | 2                   | CN damping intervals after terminal payoff and Bermudan projections; 0–`ordinary_steps` |
| `penalty_factor`               | 100000000           | American penalty coefficient; range 1–10^12                                             |
| `absolute_tolerance`           | 1e-8                | Positive price-unit residual tolerance                                                  |
| `relative_tolerance`           | 1e-10               | Relative part of residual tolerance; in (0,1]                                           |
| `linear_backward_error_limit`  | 1e-12               | Positive componentwise linear-solve error limit; at most 1                              |
| `max_iterations_per_step`      | 100                 | Positive American iteration limit                                                       |
| `max_actual_steps`             | 100000              | Positive limit including event, damping and stability subdivisions                      |
| `max_work_units`               | 100000000           | Interior-node solve-work limit                                                          |
| `numeric_payload_budget_bytes` | 67108864 (64 MiB)   | Owning native result-capacity limit                                                     |
| `workspace_budget_bytes`       | 268435456 (256 MiB) | Native temporary-workspace limit                                                        |

**The default fully implicit scheme is first order in time.** It applies no
Rannacher splitting; `effectiveRannacherIntervals_` is zero even though the
requested setting is two. Event intervals receive proportional, rounded-up
base step counts, so `ordinary_steps` is not necessarily the actual step count.

Crank–Nicolson is explicit opt-in with `theta=0.5`. Its selected damping
intervals become two implicit half-steps. Both schemes enforce sufficient
monotonicity conditions, including under negative rates; the planner bisects
steps until those conditions hold or a step limit rejects the request. CN can
therefore require many more steps and much more diagnostic storage than fully
implicit stepping. It does not silently switch to fully implicit, disable
diagnostics or relax budgets. CN does not establish global second-order
accuracy for the American free-boundary problem.

At each spatial endpoint the boundary policy uses an envelope of discounted
intrinsic payoffs over future exercise opportunities. American envelopes also
consider eligible stationary points inside carry segments. A finite upper is
still a domain truncation: increasing it and refining space and time separately
are necessary accuracy checks.

## Original LCP Residuals

For an American step, let `A` and `b` denote the boundary-eliminated,
unit-diagonal theta system **without penalty**, and let $g$ be the intrinsic
payoff. The linear complementarity problem is

$$
V-g \geq 0, \qquad w=AV-b \geq 0, \qquad \min(V-g,w)=0.
$$

Penalty iterations are accepted only when the iterate change and all three
interior residuals satisfy the price-unit tolerance

$$
\varepsilon = \mathrm{absoluteTolerance}
  + \mathrm{relativeTolerance}\,\max(S_0,K).
$$

The reported residuals are the maximum obstacle violation
$\max_i(0,g_i-V_i)$, dual violation $\max_i(0,-w_i)$, and complementarity
residual $\max_i|\min(V_i-g_i,w_i)|$. They are measured on that original
unpenalized system, not just on the penalized linear equations. The
`normalized*` fields divide them by $\max(S_0,K)$ for reporting. The separate
linear backward-error limit also applies to every performed solve. Bermudan
steps instead report projection change/residual at exercise dates; American
dual/complementarity fields are absent there.

A small iteration change alone is insufficient. A finite penalty can leave
an LCP residual above tolerance even after its iterates stop moving; increasing
the iteration limit cannot remove that penalty bias. Conversely, residual
acceptance certifies the discrete step, not the error to a continuous-model
price. Grid spacing, time stepping, payoff interpolation, upwinding and finite
domain error remain separate.

The private tridiagonal solve retains binary64 significands with separate
integer exponents when a diffusion tail exceeds the range of one common
scale. Triangular substitution reuses the same factors, and componentwise
linear residuals use a common exponent per physical row so that tiny residuals
and denominators do not underflow together. Every solve still obeys the
configured linear backward-error limit, alongside the original LCP checks.
Exponent scratch is included in workspace capacity; solve-work remains
charged per interior node for each system and penalty iteration.

## Budgets and Failure

Planning checks the full result and workspace envelopes before rollback,
including all time/step/level records and worst-case exercise-region capacity.
An American request reserves a level for every planned step plus terminal;
each nonterminal level permits up to `ceil(grid_points/2)` disjoint runs.
This reservation can reject a request even if its eventual exercise region
would be small. Execution reports planned envelopes, actual retained capacities
and peak native workspace. Byte budgets exclude allocator bookkeeping, process
RSS, caller storage and detached Python/Excel getter copies.

Each tridiagonal solve consumes `grid_points - 2` work units, including every
penalty iteration. Raising a byte budget does not raise the work or step limits
and does not improve numerical accuracy. Refine the numerical configuration
and then admit its resource requirements explicitly.

Malformed requests raise `InvalidEarlyExercisePdeRequest`. Insufficient planned
storage or step budgets raise `EarlyExercisePdeBudgetExceeded` before returning
a result. Numerical failure during rollback returns a result with a non-success
status and failure diagnostics, including `MAX_ITERATIONS`,
`LCP_RESIDUAL_LIMIT`, `LINEAR_SOLVE_FAILURE`, `NON_MONOTONE_OPERATOR`,
`NONFINITE` or `WORK_LIMIT`.

Only `SUCCESS` publishes a price and evaluation-date values. C++ `Price()` and
`Values()` throw on a failed result; the matching Python properties do likewise.
Excel's Summary has a blank Price and its Grid has blank Value cells on failure;
`GET.PRICE` returns error text. Diagnostic getters remain available. They do
not turn a partial rollback into a valid price.

## Owning Results and Exercise Regions

The result owns the copied request, resolved upper bound, spot/time grids,
evaluation-date values, step diagnostics, execution counts and failure details.
It does not retain an active tape or call back into the source request.
Python container/nested getters and Excel tables are detached copies; reading
them performs no new valuation. Excel handles reject archive serialization.

Time-grid, step and exercise-level records are ordered by increasing target
time. `rollbackStep_` separately records the one-based backward execution order.
Each exercise level identifies a slice of the region array through zero-based
`regionOffset_` and `regionCount_`. Region rows carry inclusive `firstNode_` /
`lastNode_`, a zero-based ordinal within the level, and clipping flags. Follow
the level's slice; the region array is not independently reordered by time.
The terminal level has no early-exercise regions.

Contact requires positive intrinsic payoff and agreement with it within
$\varepsilon$, plus the step's applicable continuation/dual condition. A level
can have zero, one or several disjoint regions. These are grid contact regions,
not an interpolated scalar exercise boundary. For an unclipped run `[a,b]`,
the left boundary is bracketed by `grid[a-1]` and `grid[a]`, and the right by
`grid[b]` and `grid[b+1]`. A clipped edge supplies no outside-grid bracket.
Empty regions do not imply missing diagnostics, and zero-payoff nodes are not
reported as exercise merely because their value is zero.

## C++ Usage

This complete core-only example links `DAL::cpp` and uses explicit dates:

```cpp
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/platform/platform.hpp>
#include <dal/math/pde/earlyexercisepde.hpp>

int main() {
    Dal::PDE::EarlyExercisePdeRequest_ request;
    const Dal::Date_ today(2026, 10, 18), maturity(2027, 10, 18);
    request.contract_ = {today, maturity, 100.0, Dal::OptionType_("PUT"),
                         Dal::EarlyExerciseStyle_("BERMUDAN"),
                         {Dal::Date_(2027, 4, 18), maturity}};
    request.market_ = {100.0, 0.20, {{maturity, 0.05, 0.0}}};
    const auto result = Dal::PDE::EvaluateEarlyExercisePde(request);
    if (!result.IsSuccess()) {
        std::cerr << result.Status().String() << '\n';
        return 1;
    }
    std::cout << std::left << std::setw(12) << "Style" << std::right
              << std::setw(16) << "Price" << '\n'
              << std::string(28, '-') << '\n'
              << std::left << std::setw(12) << "BERMUDAN" << std::right
              << std::setw(16) << std::fixed << std::setprecision(8)
              << result.Price() << '\n';
}
```

For American exercise, set `exerciseStyle_` to `AMERICAN` and clear
`exerciseDates_`. The public facade header
`<dal-public/src/earlyexercisepde.hpp>` re-exports these types and the evaluator
in `Dal`; facade consumers link `DAL::public`. Core examples retain their
existing locations and core dependencies.

See the [Python example](../../python/README.md#bermudan-and-american-pde-pricing)
and [Excel worksheet recipe](../../excel/README.md#bermudan-and-american-pde-pricing)
for the same contract and owning result access.

## Owning Core Risk Request

`PDE::EvaluateEarlyExercisePdeRisk` in
`dal-cpp/dal/math/pde/earlyexercisepderisk.hpp` accepts an owning
`EarlyExercisePdeRiskRequest_`: an existing price request in `valuation_`
and `EarlyExercisePdeRiskSettings_` in `risk_`. Include
`<dal/math/pde/earlyexercisepderisk.hpp>` and link `DAL::cpp`.
The public facade aliases the same risk types; Python and Excel project these
owning records through the [binding interfaces](#public-python-and-excel-risk-projections).

The evaluator uses passive full repricing and preserves caller AAD state,
including a nonempty tape or active recording. `Method()` returns
`BlackScholesEarlyExerciseFullRepriceFixedPlan`, `RiskBasis()` returns
`NATIVE_MARKET_PARAMETER_PARTIAL`, and `AadUsed()` is false.
Schema version 1 owns the original request, base result, resolved plan,
named risk rows, scenario summaries and cumulative execution diagnostics.
Getters perform no new solves.

### Axes, Bumps and Fixed Plan

The four switches `delta_`, `gamma_`, `vega_` and `carryRisk_` default to true;
at least one must be enabled. Requested rows retain the order
`Delta, Gamma, Vega, Rate[0], DividendYield[0], ...`, with zero-based carry
indices. Carry risk requests both families for every input segment, including
adjacent segments with equal values. These are native parameter partials:
Vega is per decimal volatility, and each carry partial is per decimal rate or
dividend yield. Multiplying Vega by 0.01 gives a volatility-point exposure;
multiplying a rate partial by 1e-4 gives that carry parameter's first-order
one-basis-point P&L. It does not supply calibrated quote DV01.

Resolve the upper bound from the original price request and keep it fixed.
With spatial spacing `dx`, the default fine spot bump is `h=2*dx`;
the coarse bump is `2*h`. An explicit `spotBump_` must be an integer number
of cells, at least two and at most 2^53-1. The ratio `h/dx` may differ
from that integer by at most `8*epsilon64*max(1,abs(h/dx))`.
The complete coarse spot stencil must remain strictly inside the domain.
Volatility's coarse bump defaults to 1e-3; each segment's rate and dividend
yield coarse bump defaults to 1e-4. Their fine bumps are half those values.
Each carry vector is independently empty for defaults or has exactly one
positive finite bump per segment. Disabled-axis fields are still validated.

All admitted scenarios share one grid, dated time grid, step subdivision,
theta/damping schedule, residual tolerance and interpolation policy
(`LINEAR_SPOT`). Planning checks monotonicity across base and admitted bumps
before rollback. Changes to volatility or carry require new coefficients,
discounted boundaries and exercise decisions. A pure spot shift leaves the
fixed-grid solution unchanged. With a successful base and enough remaining
work for an equivalent solve, the engine interpolates that solution at the
shifted spot and checks contact membership there.

For a parameter bump `a`, the first derivative estimate is
`(V(x+a)-V(x-a))/(2*a)`. Gamma uses
`(V(S+a)-2*V(S)+V(S-a))/(a*a)`. Delta and Gamma share four spot scenarios;
each other admitted axis has four scenarios for coarse/fine central estimates.
The base runs first. Results and budget charges follow Spot, Volatility,
then Rate/DividendYield per segment, with coarse minus/plus and then fine
minus/plus within each axis. Independent rollbacks can run in parallel
when the remaining work covers their worst case and the workspace cap
admits multiple workers. Tighter budgets reduce concurrency or select
sequential execution.
In a nondegenerate, fully admitted request with all switches enabled and
`m` carry segments, the count is `1+4*(2+2*m)`.

Gamma is a finite-scale model approximation, not the local second derivative
of a linearly interpolated grid price. The published value is the fine
estimate only after screening. Coarse/fine disagreement is normalized by 1
for Delta, by strike for Gamma, and by inverse strike for Vega/carry.
Default tolerances are 2e-3, 2e-2 and 3e-3, respectively; equality passes.
This is a bump-stability test, not proof of continuum convergence.

### Availability and Resource Limits

`PriceAvailable()` concerns the base price independently of `IsComplete()`.
Risk `value_` is present only for `AVAILABLE` or
`AVAILABLE_EXERCISE_REGION`. A failed base, exhausted cumulative work,
failed required scenario, zero diffusion, invalid central domain, evaluation
exercise boundary/switch, nonfinite arithmetic or unstable bump comparison
leaves the affected value absent with a named status and reason.
Unavailable values are not zero or NaN.

Zero volatility executes the base only and marks requested risks
`UNAVAILABLE_DEGENERATE_DIFFUSION`. A volatility coarse bump reaching zero
is admissible; one crossing below zero makes Vega unavailable.
Contact screening concerns evaluation-time membership and, for spot risks,
the complete coarse interval's intersection with an exercise-boundary bracket.
Future contact and upwind changes remain diagnostics; they alone do not
reject a risk. A stable stencil wholly in the exercise region may publish
`AVAILABLE_EXERCISE_REGION`.

Aggregate status is `BASE_FAILED` when base pricing fails, otherwise
`WORK_LIMIT` on a cumulative-work stop, otherwise `COMPLETE` when all
requested risks are available, or `PARTIAL`. A scenario-local work failure
can leave independent later risks available. Global exhaustion preserves
completed rows and marks later scenarios not run; it does not silently
reduce the selected axes or bump scales.

Risk defaults are `maxScenarios_=129`, `maxWorkUnits_=100000000`,
`numericPayloadBudgetBytes_=67108864` and
`workspaceBudgetBytes_=268435456`. The valuation's own work/byte limits
also apply. `totalSolves_` and `workUnits_` charge every attempted scenario
including American penalty iterations. Spot reuse incurs the base solve
and work charges. To obtain actual solve and work counts, subtract the
base counts once per reused spot scenario. The benchmark command
`pde_perf --risk Bermudan17 verify 1` reports `executed_rollbacks`,
`executed_solves` and `executed_work_units` alongside the budget charges.

Count and byte envelopes are checked before rollback. Zero is a real cap.
The shared plan is charged once. Each worker summarizes and releases the
current bump before claiming another. For the parallel phase, the engine
multiplies the largest observed combined request, result and scratch
footprint by the admitted worker count. This gives the same conservative
bound regardless of which worker claims each bump. The engine compares
it with the planning and base phases separately.
Allocator bookkeeping, process RSS and caller-owned copies are outside
these byte budgets.

Malformed requests raise `InvalidEarlyExercisePdeRiskRequest`; preflight
count/byte rejection raises `EarlyExercisePdeRiskBudgetExceeded`.
Numerical or work failure returns an owning inspectable result.
`Price()` throws `EarlyExercisePdeRiskPriceUnavailable` if absent;
`RiskValue(id)` throws `EarlyExercisePdeRiskValueUnavailable` for an
unavailable selected risk, or `EarlyExercisePdeRiskUnknownRiskId` for an
unknown/unrequested ID. IDs are case-sensitive.

For a complete full-axis request, `m` carry segments yield `9+8*m`
scenarios. With four spot reuses this gives 13 rollbacks for 17 scenarios
with one segment and 21 rollbacks for 25 scenarios with two segments.
Retained storage is the full base diagnostics, shared plan and scenario/risk
summaries. Each active worker needs space for one full bump and scratch.
American worst-case exercise-region capacity can grow as nodes × time steps;
the complete interface does not have an O(nodes) memory bound. Detached
getter copies are caller-owned and are released independently.

### Core C++ Risk Usage

Given the price request in the complete example above:

```cpp
#include <dal/math/pde/earlyexercisepderisk.hpp>

Dal::PDE::EarlyExercisePdeRiskRequest_ riskRequest;
riskRequest.valuation_ = request;
const auto riskResult = Dal::PDE::EvaluateEarlyExercisePdeRisk(riskRequest);
if (riskResult.PriceAvailable())
    std::cout << "Price: " << riskResult.Price() << '\n';
for (const auto& risk : riskResult.Risks()) {
    std::cout << risk.riskId_ << ": " << risk.status_.String();
    if (risk.value_)
        std::cout << " = " << *risk.value_ << " " << risk.unit_;
    std::cout << '\n';
}
```

The include belongs with the other headers; the statements reuse `request`
inside `main`. Inspect row status even when the base price is available.
No particular request is guaranteed to return every requested Greek.
Core deterministic tests in
`dal-cpp/tests/math/pde/test_early_exercise_pde_risk.cpp` cover stencils,
availability, ownership, tape preservation and cumulative resources.
Independent financial/refinement qualification covers fixed fixtures, bump
scales and refinement levels. It does not establish a rigorous continuous-model
error bound or qualification for arbitrary inputs. The deterministic core checks
and numerical qualification do not establish cross-interface or release acceptance.

### Public, Python and Excel Risk Projections

The public C++ header `dal-public/src/earlyexercisepderisk.hpp` exports the
same owning types and validation/evaluation functions into `Dal`; it adds no
second pricing implementation. Link public consumers against `DAL::public`.

Python accepts `EarlyExercisePdeRiskRequest_(valuation, *, risk=None)`, where
`valuation` is an existing price request and `risk` is optional typed
`EarlyExercisePdeRiskSettings_`. All settings arguments are keyword-only.
Evaluate with `EarlyExercisePdeRiskResult_New(request)`. Read `price_available`
before `price`, and inspect each `risks` row's `status`, `value`, `unit`
and `interpretation`. `risk_value("Gamma")` raises if unavailable; it does
not turn absence into zero. Numbers reject Boolean and enum coercion, counts
require nonnegative integers, and bump vectors require lists or tuples of
positive finite numbers. Results support copy/deepcopy; nested records and
lists detach on access and their properties are readonly. Native evaluation
releases the GIL after copying inputs and preserves the caller's AAD tape.

Excel adds `EARLYEXERCISEPDERISKSETTINGS.NEW`,
`EARLYEXERCISEPDERISKREQUEST.NEW` and `EARLYEXERCISEPDERISKRESULT.NEW`.
Settings take headerless canonical snake_case key/value rows and optional
headerless rate/yield bump columns. An entirely blank bump column defaults
that family; a hole in a populated column is invalid. The request copies an
existing price-request handle and optional risk-settings handle. Result
`GET.SUMMARY`, `GET.PLAN`, `GET.RISKS`, `GET.STENCILS`,
`GET.SCENARIOS` and `GET.EXECUTION` expose the shared schema and cumulative
resource account; separate grid, time-grid, step and origin getters expose
the plan arrays. Unavailable optionals are blank and scalar getters raise
Error text. Handle getters return detached anonymous objects. Malformed
input/preflight rejection preserves an existing output handle; numerical
failure creates an inspectable result. Risk handles cannot be archived.

These projections preserve native market-parameter partials and finite-scale
Gamma interpretation. Portable binding tests do not establish Windows XLL
registration or worksheet acceptance.

### Runnable Risk Examples

The [core example](../../../dal-cpp/examples/methods/early_exercise_pde_risk/early_exercise_pde_risk.cpp)
links only `DAL::cpp`; the separate [public example](../../../dal-public/examples/early_exercise_pde_risk/early_exercise_pde_risk.cpp)
links `DAL::public`. Both show smooth Bermudan/American full-risk tables and
a query at an evaluation exercise-boundary bracket with PARTIAL risk.
They inspect each row before reading its value, and retain status and units.

```bash
cmake --build build/Release-linux --target early_exercise_pde_risk early_exercise_pde_risk_public
ctest --test-dir build/Release-linux -R "^early_exercise_pde_risk(_public)?$" --output-on-failure
```

The [Python program](../../../dal-python/examples/019.early_exercise_pde_risk.py)
uses the same contracts and boundary construction. The
[Excel worksheet](../../../dal-excel/examples/012.early_exercise_pde_risk.md)
provides explicit inputs, handle dependencies and COMPLETE/PARTIAL examples
with unavailable blanks and scalar errors.
