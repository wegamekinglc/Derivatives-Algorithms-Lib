# Production Profiling

## Native Production Profiling

`DAL_ENABLE_AAD_PROFILING=ON` enables the C++ diagnostics in
`dal/math/aad/profiling.hpp`. The default is OFF. The definition propagates
through exported CMake targets, and the installed package reports
`DAL_CPP_AAD_PROFILING`. Use matching headers and libraries. This option changes
profiling/task helper layouts; it leaves native number, node and tape layouts
unchanged and is independent of lifetime diagnostics.

An explicit, thread-affine scope collects one request:

```cpp
#include <dal/math/aad/profiling.hpp>

AAD::ProfilingData_ data;
const auto result = [&] {
    AAD::ProfilingScope_ profile(&data);
    return Script::MCSimulation<AAD::Number_>(prepared, modelData, paths);
}();
// Inspect data after the request and all its tasks have finished.
```

`ProfilingAvailable()` identifies the build setting. Creating a scope in an
OFF build throws. An ON build without an explicit scope skips clocks, tape
scans and array measurement callbacks. Default OFF production paths omit the
diagnostic calls and task collectors. A scope borrows its report; keep the
report alive until scope destruction and task draining. Nested scopes require
separate reports. Read or copy completed reports after their scopes end.
Unwinding and unfinished tasks leave `complete_` false. Measurement overflow
sets `invalidMeasurement_`; missing CPU clocks remain explicitly unavailable.

Ordinary MC and LSM record preparation, worker initialization, path
forward/recording, payoff, suffix/prefix reverse, waiting and reduction.
LSM also records training, regression and pricing replay. `taskGroups_` owns
the individual task reports, including regression helper tasks.
Scope wall time is an interval; worker interval sums are cumulative work,
not request latency. `WAIT` includes tasks executed by `ActiveWait`.
Phase self wall time excludes nested spans in the same report; it does not
exclude task windows belonging to another report. Phase intervals overlap and
must not be added as independent costs.

CPU fields use actual thread CPU clocks on supported platforms. Scope
`cpuNanoseconds_` includes its nested work. `selfCpuNanoseconds_` excludes
same-request task scopes executed inside it on the same thread. Summing
available self CPU values across a completed task tree avoids that duplicate
counting and describes the observed scope intervals, including diagnostics.
It excludes pool/framework work outside those intervals. Independent profiling
requests are not subtracted from each other. CPU values and wall values have
distinct availability and inclusion rules.

Tape samples occur after AAD initialization and after each path payoff,
before reverse/rewind. `highWater_` retains componentwise maxima of these
observations; its fields need not come from one simultaneous snapshot.
Sampling is not a per-instruction peak tracker. `blockAllocations_` counts
successful native block-list array allocations during the scope; reuse does
not increment it. `allocatedArrayBytes_` excludes allocator/list overhead.

`memory_` separates observed path, selected workspace, result and LSM regression
arrays. Live bytes use array sizes; capacity bytes use retained capacities.
Path measurements include sample objects and their owned vectors. Workspace
measurements include Gaussian buffers, exposed evaluator variables/vectors and
fuzzy replay arrays. Regression measurements include coexisting training and
validation rows and backward working arrays. These are selected array payloads:
private evaluator seeds/stacks, model/RNG caches, solver temporaries and
diagnostic storage are excluded. Their maxima are not a complete valuation
memory total or process RSS. Memory metadata collection has no separate timed
phase; its cost is included in the enclosing scope/window.

The existing `script_mc_perf` executable adds an explicit JSON-lines mode:

```bash
script_mc_perf --production-profile short 8192 aad compiled cold 4 0 0 1
script_mc_perf --production-profile local-vol 8192 aad compiled phases 1 16 0 1
script_mc_perf --production-profile lsmc-bs 8192 aad tree warm 1 0 512 3
```

Arguments are scenario, pricing paths, `double|aad`, `tree|compiled`,
`cold|warm|phases`, outputs, surface grid, training paths and repetitions.
Equity scenarios are `short`, `long`, `local-vol`, `hybrid-bs`, `hybrid-gsr`,
`lsmc-bs` and `lsmc-local-vol`. The hybrid equity cases observe one BS equity daily under a
constant 5% rate or one-factor GSR rates (2% Gaussian volatility, unit loading,
and equity/rate correlation -0.25), respectively. They use a zero surface grid.
Rate scenarios `gsr-swap-1f`, `gsr-swap-2f`, `gsr-swap-3f`, `gsr-swap-4f`, `hybrid-gsr-swap`,
`hybrid-gsr-swap-3f`, `slv-swap-1f`, `slv-swap-3f`, `hybrid-slv-swap-1f` and
`hybrid-slv-swap-3f` observe a 5Y swap, 3M Libor and dated OIS bond at 17 quarterly
dates. `gsr-bond-1f`, `gsr-bond-3f`, `hybrid-gsr-bond-1f`, `hybrid-gsr-bond-3f`, `slv-bond-1f` and
`hybrid-slv-bond-1f` observe only the bond. They use separate OIS/3M curves,
piecewise g/H inputs and a zero surface grid. Gaussian GSR cases include a
delayed payment; standalone and Hybrid SLV pay at the final event.
Ordinary cases accept 1/4/16/64 outputs with different strikes
for equities or payoff scales for rates; they execute
sequential single-output requests with the same model inputs and Sobol paths.
AAD channel width remains one. Passive requests report zero active parameters
and no risks. LSM cases accept one output and keep the Frozen policy; the
existing `--lsmc-replay` interface retains its policy options and workloads.

Cold timing includes fresh model/product data and script preparation. Warm
timing reuses prepared inputs after an untimed full request; it still includes
worker/model initialization. Phases use the cold boundary and explicit scopes.
All modes run validation before timing, so cold is not process-first startup.
The short BS fixture validates each output's price and four risks against
analytic fixed-path formulas. Long/local-vol fixtures use common-path finite
differences at two steps, as do the hybrid and rate fixtures; LSM uses tree/compiled
fixed-path comparisons. SLV uses steps of `2e-6` and `1e-6` to resolve local
derivatives of its piecewise variance paths; other directional fixtures use
`1e-5` and `5e-6`. The scaled derivative tolerance remains `1e-6`.
Independent checks use up to 256 pricing paths. Each timed result also matches
an untimed request at the full path count, with every requested risk checked.
Startup messages go to stderr; request/result/scope/phase records go to stdout.
Use uninstrumented Release binaries for throughput comparisons and measure
profiling overhead separately. External process resource tools include the
untimed validation and warm-up when reporting lifetime peak RSS.

For a structural scan through the same production AAD worker, select
`structure` with one ordinary output, 1–64 paths and one repetition:

```bash
script_mc_perf --production-profile long 8 aad compiled structure 1 0 0 1
rng_perf --sobol-profile 366 8192 fast 1
```

Structure mode needs no profiling build. It scans the initialized prefix and
each completed payoff graph before reverse, then checks price and every risk
against the ordinary request. Its request `wall_ns` is zero. The `edges` field
counts logical dependencies. The `stored_edges` field counts separate edge
slots because the node itself holds inline operands. For these scalar graphs,
`tape_live_bytes = nodes × node_bytes + stored_edges × edge_bytes`. The report
also includes occupied and allocated bytes. Known risk-input roots and the shared
payoff-zero root are counted separately. Remaining zero-argument nodes are
`constant_leaf_candidates`: this includes transient initialization and random
draw constants, without a reachability or removability claim. Reverse-operator
graphs are rejected because their output slots need a different classification.
Snapshots describe one worker's retained prefix and current path, not the sum
over paths or workers. Tree and compiled evaluators can have different counts.

The selected Sobol mode takes dimensions, paths, `uniform|fast|precise` and
repetitions. Each sample constructs a fresh sequence at path zero outside the
timed fill loop. An untimed complete-stream replay checks finiteness and emits
a reproducible 64-bit fingerprint of all coordinates. `fast` uses the current
default inverse normal; `precise` includes its polishing step. Compare matched
dimensions and path counts across at least ten interleaved processes, using
best-of-N and the repository noise policy. Uniform versus normal cost is an
informational decomposition, not a measured SIMD speedup.
