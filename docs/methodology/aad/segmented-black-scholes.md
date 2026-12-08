# Segmented Black–Scholes Paths and Monte Carlo

The Black–Scholes adapters apply
[segmented path recomputation](segmented-paths.md) to compiled script payoffs.
The fixed-path adapter takes an explicit Gaussian vector. The Monte Carlo
adapter owns sampling, request-local lanes and ordered aggregation.

## Compiled Black–Scholes paths

Include `dal/script/segmentedpath.hpp` to explicitly prepare and evaluate one
fixed Gaussian path with `Script::BlackScholesSegmentedPath_`. Preparation fixes
the timeline, observation identities, historical fixing snapshot, compiled
program and smoothing. Parameters are fresh numerical inputs in the existing
Black–Scholes order, `spot, vol, rate, div`, followed by `ConstVarNames()`.
`ParameterLabels()` names that complete gradient axis. The returned value is
the prepared payoff variable selected by `PayOffIdx()`.

```cpp
Script::ScriptValuationSettings_ valuation;
valuation.evaluationDate_ = Date_(2026, 10, 1);
const Script::ScriptProductData_ product(
    "", {Cell_("SCALE"), Cell_(Date_(2027, 1, 7))},
    {"2", "pay PAYS SCALE * FIX(EQ[DAL196_TEST])"});
auto prepared = std::make_shared<const Script::BlackScholesSegmentedPreparation_>(
    Script::PrepareBlackScholesSegmentedScript(product, valuation));
const Script::BlackScholesSegmentedPath_ path(prepared);
AAD::SegmentedPathSettings_ settings;
settings.segmentSteps_ = 64;
const auto result = path.Evaluate({100.0, 0.2, 0.03, 0.01, 2.0}, {0.3}, settings);
```

The caller supplies exactly `SimDim()` finite Gaussian entries after any random
transform or Brownian bridge. The request retains that vector and never draws
during replay. A time-zero sample emits the original spot exactly and consumes
no draw. `Dimensions().steps_` counts samples, which can include time zero.
The immutable `AAD::BlackScholesStepPlan_` also exposes these resumable model
samples independently through `Advance(sampleId, logSpot, parameters, gaussian)`.

Every boundary retains log spot, persistent script scalars, vector lengths and
entries, and observations whose last consuming event has not finished. Vector
bounds are proved from the prepared acyclic statements, including history and
both branches. Historical constant dependence is freshly recorded once in
initialization. Cumulative payment variables remain readable by later events;
delayed payments use the prepared discount maturities. Each step computes only
its own typed model coefficients and sample, without retaining a full active
model initialization or scenario.

Passive and active passes use the same prepared fuzzy bytecode. Exact trace
slots record hard decisions, smoothing intervals, fuzzy branch regimes, extrema
choices including ties, and vector reduction lengths/choices. Skipped instructions
retain zero sentinels. Ordinary compiled execution uses a separate compile-time
policy with tracing disabled.

`PrepareBlackScholesSegmentedScript` enables compiled native AAD and accepts
valuation settings, an optional fixing snapshot, optional product settings and
optional smoothing. It also resolves and compiles historical-only products,
which have zero future transitions but can retain script-constant dependence.
The factory returns a move-only `BlackScholesSegmentedPreparation_` with a private
constructor. Only this preparation type enters the kernel. `Prepared()` exposes
a const ordinary-script view for independent comparison; generic `PrepareScript`
results cannot establish the model's provenance and cannot be passed directly.
The kernel rejects EXERCISE, validates model/script
parameter and driver shapes, and shares only immutable data across requests.
Its owning value/gradient result survives tape cleanup. Budgets and mode/nesting
rules follow [the generic segmented kernel](segmented-paths.md#kernel-and-reverse-replay).

The fixed-path C++ adapter does not select a Monte Carlo strategy or change
ordinary script valuation. Capacity statistics cover the declared tape and
checkpoint components; immutable preparation, drivers, results and kernel
scratch require separate accounting. Growing vector state or wide exact traces
can erase a capacity advantage. The explicit
`tape_perf --financial-segmented-path --case running --mode segmented-warm`
benchmark compares complete requests for short, running-observation and
live-fixing/payment paths in cold and reused-tape regimes.

For the 2,048-sample reference cases at segment length 64, tape plus checkpoints
uses about 25% less capacity. An independent C++ heap probe finds about 38% lower
request peaks and about 6.2% lower totals after including immutable preparation,
adapter storage and caller inputs. Warm requests take about 2.6–2.7 times the full
graph time. The 16-sample case has no total-memory advantage. These measurements
describe an explicit memory/latency tradeoff, not a strategy-selection rule.

## Segmented Black–Scholes Monte Carlo

Include `dal/script/segmentedmontecarlo.hpp` for the explicit
`Script::EvaluateBlackScholesSegmentedMonteCarlo` request. With the immutable
path prepared above:

```cpp
Script::SegmentedMonteCarloSettings_ mc;
mc.firstPath_ = 7;
mc.useBb_ = true;
mc.path_.segmentSteps_ = 64;
const auto mean = Script::EvaluateBlackScholesSegmentedMonteCarlo(
    path, {100.0, 0.2, 0.03, 0.01, 2.0}, 128, mc);
```

`MeanValue()` and `MeanGradient()` are normalized by the positive path count.
`ParameterLabels()` names the fixed-path model/script axis. All result data is
owned after task draining and tape cleanup. Ordinary `MCSimulation` retains its
raw price sum and normalized-risk convention.

Settings select sobol, mrg32 or irn, optional Brownian bridge and an optional
Sobol-only `scrambleKey_`. `firstPath_` is an absolute zero-based offset applied
with `SkipNormalTo`. `normalPrecision_` accepts `Default`, `Fast` or `Precise`;
`Default` uses Fast for every generator. Select `Precise` for the precise
conversion of MRG32 or IRN draws. See [normal precision](../monte-carlo/sampling.md#monte-carlo-normal-precision).
There is no additional 2048 Sobol offset. Each path draws
its transformed Gaussian vector once and retains it through replay. Time-zero
samples consume no Gaussian; zero-dimensional and historical-only products
allocate no RNG; their offsets obey size_t range admission without a Sobol
direction limit. Their inclusive last path index must fit, so a single path at
SIZE_MAX is valid; requests with drivers retain RNG exclusive-end limits.
Historical constant dependence, vectors, old fixing observations
and readable cumulative/delayed payments follow the compiled fixed-path semantics.

Fixed 32-path batches accumulate in path order; individual batch sums are reduced
in batch order and normalized once. Numerical results are bitwise reproducible
across worker counts for the same build, platform and floating-point environment.
At most `min(pool threads, 64, batch count)` exclusive request-local lanes execute
in a wave. Their RNG/Gaussian storage survives drained waves, so IRN seeking moves
forward instead of restarting from its seed per batch. IRN skip work still depends
on lane count. Inputs/settings are snapshotted before submission; concurrent
callers do not share lane storage.

Invalid inputs, settings, ranges, nesting and checkpoint plans are rejected before
task/result allocation. Recording-capacity admission occurs on each executing
thread. Submission or worker failure drains all accepted tasks before propagating
the error. Double-precision batch/aggregate sums must be finite; an ideal
higher-precision mean can exist even when this sum contract rejects it.

`Execution()` records count/offset, generator/bridge/shift/precision settings, batch/segment
sizes, admitted lane count and maximum per-path tape/checkpoint/cleanup payload.
Those maxima can depend on earlier retained tape capacity and are not process
limits or simultaneous aggregate peaks. Complete MC memory also includes
preparation, adapter, lanes, coordinator and results. Fixed-path measurements above
do not establish MC memory savings. The focused command
`tape_perf --financial-segmented-mc --case running --mode segmented --threads 4`
measures complete MC requests; `full` selects the ordinary native MC comparison.
Segmentation remains explicitly selected.

For 128 Sobol paths over 2048 daily fixings at h=64, focused Release measurements
on an i9-13900HX show warm C++ allocation payload peaks of 7,119,391/6,440,755 bytes
(ordinary/segmented, one thread) and 16,896,567/13,258,387 bytes (four threads).
The approximately 9.5%/21.5% reduction costs about 8.1x/7.3x complete-request warm
latency. Short 16-step requests show negligible warm memory improvement and
about 3.4–8.6x latency. Cold short four-thread probes can use more memory as
different workers create retained tapes. These observations include preparation,
adapter, request storage, tapes and consumed results; they exclude allocator
metadata, direct C allocations, stacks, common runtime infrastructure and RSS.
Shared-host paired sampling and per-worker retained capacity limit generalization.
