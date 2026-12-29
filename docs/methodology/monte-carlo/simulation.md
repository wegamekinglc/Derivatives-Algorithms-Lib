# Monte Carlo Simulation and Evaluation

The public C++ call `ValueByMonteCarlo` prepares a script, builds a model,
generates future paths, evaluates payments, and returns a `PV` with optional
`d_` parameter sensitivities. [Selected second-order risk](../aad/monte-carlo-second-order.md)
adds `d2_<name>` for each selected input and, with `fullHessian_ = true`,
`d2[first,second]` for each ordered pair of distinct selected inputs.
The core driver is `MCSimulation<T_>` in `dal-cpp/dal/script/simulation.hpp`.
Scalar exercise uses the [LSM driver](lsm.md). Physical `EXERCISE INTO` uses
the [GSR cash-flow driver](../../models/gaussian-short-rate.md#physical-exercise-into-cash-flows).

## A C++ Valuation

The full runnable public-facade pattern is in the
[C++ API guide](../../public-api.md#scripted-monte-carlo). At core level, the
[American put example](../../../dal-cpp/examples/methods/american_put_mc/american_put_mc.cpp)
uses this call for both a terminal European payment and early exercise:

```cpp
#include <dal/platform/platform.hpp>
#include <dal/script/simulation.hpp>

Dal::Script::MonteCarloSettings_ simulation;
simulation.rsg_ = "sobol";
simulation.compiled_ = true;
simulation.lsmcTrainingPaths_ = 4096; // used only when the product has EXERCISE
const auto result = Dal::Script::MCSimulation<double>(
    product, modelData, 32768, Dal::Script::ScriptValuationSettings_(), simulation);
const double pv = result.aggregated_ / 32768.0;
```

Here `product` is `ScriptProductData_` and `modelData` holds the model data
for the script. The American put uses Black-Scholes. `32768` counts pricing
paths. For exercise products the separate training block has 4096 paths.
See [path partitioning](lsm.md). The public
`ValueByMonteCarlo` overload takes the analogous settings through its typed
valuation and simulation arguments.

## Preparation and Cashflows

The script preprocessor expands definitions and schedules, parses the AST, and
resolves constant variables. Model-aware preparation separates past and live
events, captures the valuation date and fixing snapshot, resolves each
`FIX` to historical or model data, and constructs a future sample timeline.
The model is allocated and initialized against that timeline and the retained
observation definitions. A future `PAYS` adds a cashflow to a receiver.
The amount is discounted from the payment date to the event date before division
by the event numeraire. For a past event, replay retains the amount if payment
is due today or later. Cash due today enters at face value, later payments
use the time-zero discount factor, and settled payments contribute nothing.
See [payment dates](../script_engine.md#retained-observations-and-payment-dates)
and the binding and today-fixing rules in
[script preparation](../script_engine.md#historical-fixing-preparation).

The factory constructs [Black-Scholes](../../models/black-scholes.md),
[correlated equity Black-Scholes](../../models/correlated-bs.md),
[single- and multi-factor GSR](../../models/gaussian-short-rate.md),
[GSR SLV](../../models/gaussian-short-rate.md#stochastic-local-volatility)
and [hybrid](../../models/hybrid-model.md) models. A
[Dupire calibration](../../models/dupire.md) supplies a local-volatility surface
for a hybrid equity component. The factory also accepts a standalone
[market-grid local volatility model](../../models/local-volatility.md#owning-market-model-in-core-c)
for passive valuation of scripts without exercise. This model rejects AAD
and early exercise.

The model interface exposes whether its numeraire
is deterministic. The future observation plan keeps exact event-to-sample
mapping rather than assuming one model sample per script event. A model path
with a non-finite or non-positive numeraire is rejected as `InvalidModelPath`.

## Explicit Compiled Double Batching

Core C++ callers can include `<dal/script/compiledsoa.hpp>` and call
`MCDoubleSimulationSoa<32>(product, &model, nPaths, "sobol", false)`.
The returned `SimResults_::aggregated_` is a sum, as in the scalar core driver;
divide by `nPaths` for PV. Widths 8, 16, 32 and 64 are supported.
Configure the pool for one worker before the call. `model` must be an exact
`AAD::BlackScholes_<double>`, and `product` must be preprocessed or prepared.
Prepared products require `compiled_ = true`, no AAD, and matching RNG/bridge
settings; their frozen history, dates, normal precision and observation grid
remain authoritative. This opt-in does not change the default engine or expose
new Python/Excel settings.

For repeated valuations of the same eligible script, construct
`PreparedSoaScript_ batched(std::move(prepared))` once and pass `batched` to
`MCDoubleSimulationSoa` on each call. The wrapper owns the prepared script and
builds its decoded instructions on the first batched call. It can be used at
any supported lane width. Each call draws its own paths and allocates its own
evaluation state. For a single valuation, the ordinary prepared entry avoids
the persistent plan allocation.

Immediate PAYS, scalar variables, ordinary arithmetic other than powers,
extrema, sqrt/log/exp and hard IF/ELSE with nested masks are supported, including
prepared named equity observations on different sample dates. Vectors, delayed
PAYS, rates/forwards, fuzzy execution, weighted objectives, LSMC and other model
types are outside this entry's domain. Unsupported requests raise `ScriptError_`
before drawing paths. Fewer than sixteen paths use the existing compiled scalar
driver after model/configuration/sample checks and can use its wider opcode
set. Invalid input and non-finite paths/payoffs still fail. No failed or partly
executed request is automatically restarted. Choose the general driver directly
for requests outside this restricted domain.

`script_mc_perf --compiled-soa WORKLOAD LANES PATHS ITERATIONS steady|cold` provides whole
request timings for vanilla, weekly and divergent workloads. Both modes include
RNG, model work, compilation, plan and workspace allocation; cold also parses
and preprocesses the script. Small requests can lose to scalar setup costs, so
select this explicit path using measurements of the intended workload.

## Random Draws and Paths

`MonteCarloSettings_` defaults to `rsg_ = "sobol"`, no Brownian bridge, no
AAD, smoothing width `0.01`, and compiled evaluation. The ordinary driver also
accepts `mrg32` and `irn`. `CreateRNG` sizes the generator to the model's
simulation dimension; a zero-dimensional model validates the method name but
does not construct a generator or bridge. `useBb_` wraps draws in a Brownian
bridge, changing the order in which normal variates drive time increments.
Multi-factor models that declare bridge support bridge each factor's time
series separately; see the [hybrid model](../../models/hybrid-model.md#brownian-bridge-and-risks).
For direction numbers, normal transforms, path seeking, and the pseudo-random
generators, see [sampling](sampling.md).

## Batches, Compiled Scripts, and AAD

Ordinary scalar and weighted paths use chunks whose size depends on the path
count, independently of the thread count. Round `ceil(nPaths / 256)` up to a
power of two, then clamp to 64..2048 paths. At most
`min(nThreads, nChunks)` persistent tasks claim chunks from a shared counter.

Independent callers can run value-only `MCSimulation<double>`
concurrently with separately prepared products and models. Keep the pool
configuration and global valuation inputs fixed until all calls finish.
Waiting callers can execute queued tasks from other valuations. For scalar
`EXERCISE`, training and hard replay use private task state and write to
disjoint path ranges before the ordered reduction. Each active ordinary
task owns its Gaussian vector, scenario, evaluator and random stream across
its chunks, including during compiled fallback. Sobol, MRG32 and
single-threaded IRN also reuse the worker RNG. Multi-threaded IRN replaces it
with an exclusive positioned clone for each batch. Each batch calls
`SkipNormalTo(firstPath)` before generating its assigned normal substream;
an IRN clone already starts at that position. Ordinary IRN AAD uses the same
sequential positioner and bounded clone dispatch.
Value-only evaluation can walk the AST or
execute a compiled per-event opcode stream. `compiled_` defaults to `true`;
unset flags also select compiled evaluation, and explicit `false` selects
tree-walk evaluation. Both modes preserve the same cashflow and error semantics. Preparation compiles once before dispatch.
The detailed opcode and observation contracts are in
[script evaluation](../script_engine.md#tree-walk-and-compiled-evaluation).

With `enableAad_ = true`, `MCSimulation<AAD::Number_>` uses the selected
[AAD engine](../aad/engines.md). On supported hosts JIT can compile the
model path, event stream and adjoints into a kernel with four AVX2 lanes
or eight AVX-512 lanes. Workers have private inputs and scratch arrays
and share the executable code.

For general tape evaluation DAL creates an active model
and tape on each worker. Model parameters and script constants are registered
once per worker; each path rewinds to a tape mark, evaluates fuzzy future
conditions, and back-propagates the path payoff. After each chunk the prefix
reverses, input adjoints are harvested and cleared, and numeric contributions are reduced
into the risk vector. The [AAD guide](../aad/monte-carlo.md#pathwise-adjoints-in-monte-carlo)
explains tape ownership and smoothing. For `EXERCISE`, the AAD meaning depends
on the [frozen or retrained policy mode](../aad/lsmc-policy-risk.md#early-exercise-aad).

Ordinary scalar and weighted AAD valuations construct the final risk labels and
lookup map once. Workers accumulate numeric payoff sums, normalized risks and,
for weighted objectives, component sums. A bounded ring holds at most 256
partials with a 16 MiB numeric payload target; an individual oversized partial
requires one slot. When every chunk fits, workers write exclusive slots and
the caller reduces them after all tasks finish. Otherwise, completing workers
reduce the ready prefix in chunk order and release slots for reuse.
For identical inputs, path count, RNG and evaluator on the same build and
floating-point environment, ordinary PVs, every Greek and weighted component
are exactly repeatable across worker counts and scheduling. LSMC uses its
separate partition and training policy.

## Interpreting a Result

An ordinary Monte Carlo PV is the average over pricing paths. Core
`MCSimulation` returns the sum in `aggregated_`, so divide it by `nPaths`;
the public `ValueByMonteCarlo` facade performs that division and returns the
`PV` key. AAD risks are
pathwise derivatives of the smoothed estimator where future script conditions
are fuzzy. Tree and compiled paths share the same model and preparation
contract. For exercise products, regression samples are excluded from pricing;
for ordinary products there is no training block. `ExplainScriptValuation`
describes preparation without simulating paths, while
`ExplainScriptSimulation` runs the double LSM valuation to report exercise
statistics. See [diagnostics](../script_engine.md#product-archive-and-diagnostics).
