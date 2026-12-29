# JIT and AADET engines

DAL uses JIT by default for automatic differentiation. Both engines accept the
same `AAD::Number_`, recording scopes, seed vectors and checkpoint operations.
The engine setting is independent of a script's `compiled_` flag and of a
curve solver's choice of analytic or bumped Jacobians.

## Selecting an engine

Set `DAL_AAD_ENGINE=AADET` before launching a C++, Python or Excel process to
select AADET throughout DAL. The environment is read once at first use.
The C++ process default and scoped override accept `JIT` and `AADET`
case-insensitively.

```cpp
#include <dal/math/aad/engine.hpp>
#include <dal/script/settings.hpp>

void Configure() {
    Dal::AAD::SetDefaultEngine("JIT");
    {
        const Dal::AAD::EngineScope_ useReference("AADET");
        // Record, differentiate or calibrate within this scope.
    }
    Dal::Script::MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    simulation.aadEngine_ = "AADET";
}
```

`CurrentEngine()` reports the preference. Scopes nest, restore on exceptions
and propagate to tasks submitted to the DAL pool. Independently created
threads start from the process default. Set the default before launching
concurrent work. Monte Carlo settings capture the current preference when
created. A prepared product keeps that selection for replay. Rebuild clients
that exchange settings or simulation results across binary boundaries.

## Execution and limits

- **Native reverse sweeps** use the live tape for arbitrary C++ computations.
  JIT generates a scalar or vector reverse loop, specializing common widths
  and using a variable-width kernel for the others. The scalar loop reads
  [inline operands](tape-storage.md#native-tape-storage) directly from the
  node and updates shared destinations in expression order. In a chain of
  products with a trailing unit operand, the scalar loop can pass an
  accumulated value to the preceding node in a register. It checks for
  aliases and reverse-window boundaries before continuing. The 4-, 8- and
  16-lane loops read [packed weights](tape-storage.md#native-tape-storage)
  from a single edge slot for eligible updates. Nonfinite weights use a
  per-lane zero check. The eight-lane loop tests both four-lane vectors
  for a nonzero seed and reuses the loaded values for propagation.
  Both signs of zero are inactive. For a packed update the eight-lane
  loop can pass the accumulated adjoints to the preceding node in
  registers. It stays within the current reverse range and reloads the
  result if another operand also targets that node. Kernels are shared across
  threads and read current local derivatives from the caller's tape. Every
  new market point still runs the original calculation. Checkpoint ranges and
  reverse events delimit sweeps. Implicit solvers and numerical pullbacks
  retain their own algorithms. Segmented replay can omit additions of
  constant zero cashflows. It keeps active zeroes and reverse-event outputs.
- **Curve calibration** can compile residuals and their analytic Jacobians
  for eligible swap strips, joint curve fits and cross-currency calibrations.
  For eligible single-curve swap strips with matching collateral and no base
  curve, DAL builds a graph of distinct discount intervals and common leg
  prefixes from the actual schedules. Each solver iteration evaluates that
  graph at the new parameters. Mixed instruments, projection routing,
  schedules with no shared prefixes and strips above 32,768 coupons skip
  this optimization. When a compiled kernel is unavailable, the solver
  can still compute an analytic Jacobian with tape sweeps.
- **Second-order recordings** use a dual-adjoint kernel with checked large
  sums. Extended-precision and shared-graph sweeps compile traversal and
  operator dispatch while preserving C++ compensated arithmetic and retries.
  Native reverse and second-order kernels each have a fixed 4 KiB code
  buffer per compiled shape, independent of the number of nodes. After
  emission DAL releases the assembler and makes the buffer read-only
  and executable. Sweep statistics count the emitted instructions in bytes.
- **Whole-path compilation** combines model evolution, compiled script
  events and their derivatives in a single kernel. Eligible paths include
  Black–Scholes, correlated equities, Gaussian short rates (GSR), GSR-SLV
  and hybrid models, including hybrid local volatility. For GSR, the kernel
  reads prepared step and bond coefficients and values payments including
  delayed settlement. After reducing the path gradients, DAL differentiates
  model initialization once to recover market risks. For independent
  random numbers (IRN), ordinary Script MC gives each worker a generator
  positioned at the start of its chunk.

  LSMC can compile training paths, hard pricing and first-order replay
  separately, including eligible multivariate regressions and GSR swaptions.
  Both first-order policy modes use the same frozen base replay.
  `RetrainedBump` adds the effect of retraining on bumped inputs.
  Training and pricing keep disjoint path ranges. Randomized Sobol
  sampling also uses separate shifts for training and pricing. Each
  pricing replicate keeps its own offset and shift across policy bumps.
  Check the [phase diagnostics](#observing-execution) for the kernel
  used at each stage.

  Rounding can change which branch a hard `IF` selects. Both forward-only
  and reverse-mode JIT kernels trace comparison inputs through nested
  functions and across event dates. For each use of a shared loop body,
  this includes initial values, state carried between iterations and
  loop outputs.

  In these expressions, the JIT preserves division and rounds products
  before addition or subtraction. It evaluates `POW`, `EXP` and `LOG`
  per lane with `std::pow`, `std::exp` and `std::log`.
  Even `x ^ 3` can round differently from `x * x * x`. In `EXP(x ^ p)`,
  both operations use scalar rounding whether `p` is fixed or varies by
  path.

  For an eligible [fixed spot barrier](../script_engine.md#tree-walk-and-compiled-evaluation)
  `K`, the forward-only JIT can compare the model's log spot directly.
  Starting at `std::log(K)`, it takes up to eight `std::nextafter` steps
  to find adjacent `double` values whose rounded `std::exp` results give
  different answers to the original comparison. The threshold for `>` is
  the last log spot that fails the test. For `>=` it is the first that passes.
  If the search fails, the JIT keeps the original test on `std::exp`.

  Before emission, the compiler folds finite constants, eliminates
  algebraic identities and shares identical passive subexpressions. It can
  precompute reciprocals of eligible market-only divisors during preparation.
  The compiler tracks dependence on market inputs separately from
  dependence on random draws. A correlated shock with fixed loadings needs
  a forward value but no adjoint. Each worker binds the current inputs and
  computes market-only expressions once for reuse across batches. The
  reverse pass still accounts for their input sensitivities.

  Wide kernels process four paths per AVX2 pack or eight per AVX-512 pack.
  DAL selects the wider target when AVX-512F, DQ, VL and FMA are available.
  Set `DAL_JIT_ISA=AVX2` before launching the process to select four lanes.
  Workers generate tiles of packed normal draws and reduce results in
  chunk order. Only live lanes in the final pack can trigger fallback.
  Looped paths keep a date-indexed sample array only when an inline event
  requires it, including cross-date observations.

  The shared LRU cache matches the graph, instruction set and execution
  mode. Its default limits are 64 entries and 16 MiB of generated code.
  Set `DAL_JIT_CACHE_MAX_ENTRIES` and `DAL_JIT_CACHE_MAX_CODE_BYTES` before
  first use, or call `AAD::Jit::ConfigureKernelCache(entries, bytes)` to
  resize the cache and evict excess entries. Either limit set to zero
  disables retention. A kernel exceeding the byte limit can still run
  for the current request.

  Eligible passive script literals are bound at execution,
  so changing a strike or barrier can reuse a kernel. Literals embedded in
  the graph remain part of the cache key.

  Ordinary first-order path kernels admit up to 32,768 graph slots and
  64 MiB of estimated aggregate worker storage. Unrolled GSR and equity
  paths allow up to 512 time samples. Repeated steps can compile as loops
  and handle longer paths. The raw first-order script API uses general
  sweeps to preserve direct batch collectors' summation order. Unsupported
  operations, guard failures and explicit profiling also select general
  evaluation. A failed attempt contributes no partial results.

Native emission requires a Linux or Windows x86-64 build (GCC, Clang or MSVC),
AVX2 at runtime and permission to make generated code executable. Set
`DAL_ENABLE_AAD_JIT=OFF` in CMake for a portable AADET build. If native code
cannot be generated, AADET remains available. Explicit AADET skips native
compilation. Eligible [compiled scripts](../script_engine.md#tree-walk-and-compiled-evaluation)
can use a forward-only JIT kernel even when AAD is disabled. Finite differences
and hand-written analytical formulas keep their original implementations.

## Script path selection

Prepared Script MC kernels can replay a compiled historical prefix before
the live events. Known observations come from the valuation snapshot.
Historical decisions stay hard, settled payments are discarded and script
constants keep their derivatives through carried scalar and vector state.
Scripts with historical events use general replay for exercise and
second-order risk. Eligible [second-order requests](monte-carlo-second-order.md)
without history can compile tangent directions in groups of up to eight.
This includes eligible [frozen exercise policies](frozen-exercise-risk.md)
when no recording capacity limit is set.

The market-IV local-volatility model supports forward pricing with its
prepared surface, term carry and discounts. Quote refits can share one path
kernel across trades with matching observation slots. The sampler retains
the requested block boundaries and compensated sums for paired estimates.
Different observation projections or insufficient kernel workspace use
the original sampler. The market-IV model remains price-only.

Eligible portfolio trades share the market path and common discount
expressions. The Jacobian evaluates one reverse seed per distinct compiled
output slot, then restores the requested row order. Equal market values
alone cannot merge two independent trade constants. Portfolios with
historical vector state retain ordered general replay.

Two optional `MonteCarloSettings_` fields control prepared Script MC kernels.
Both default to false.

* `adaptiveJit_` checks the compatible kernel cache first for forward-only
  or first-order execution. On a miss, a bounded table tracks cumulative
  path requests by graph, ISA and execution mode. A large request or
  repeated small requests trigger compilation once demand reaches eight
  times the graph node count, clamped to 256 through 4096. A table collision
  resets that estimate. Until then the request uses general evaluation and
  reports the decision in `fallback_`. Explicit AADET selection takes precedence.
* `jitCheckpoint_` reduces reverse storage in first-order loop kernels.
  For a loop of at least 64 steps, each block spans at most the rounded-up
  square root of the step count. The kernel saves the carried state at each
  boundary and recomputes one block at a time during reverse execution.
  This reduces the number of saved step frames from linear to square-root
  growth at the cost of another forward traversal. Random input storage and
  shared model data are separate. Short loops and unrolled paths retain
  their ordinary storage.

## Observing execution

`AAD::JitAvailable()` reports build and CPU support.
`AAD::SweepStatistics()` returns cumulative counts on the **calling thread**
for JIT and AADET reverse windows, generated code bytes and time spent
creating sweep kernels. Count deltas around a request for a local measurement.
Worker counters stay on their own threads. Shared kernels are charged only to
the thread that creates them.

Read `aad_` on `Script::SimResults_` for Script MC, LSMC and AMC, on
`CalibrationMcResult_` for calibration, and on each weighted or Jacobian
portfolio batch. The shared `Script::AadExecution_` describes pricing or
replay. `WholePath()` confirms execution of a generated path kernel.

| `Backend()` | Execution                                              |
|-------------|--------------------------------------------------------|
| `JIT`       | Generated path kernel, including forward-only pricing  |
| `JIT_SWEEP` | Recorded paths with a generated reverse sweep          |
| `AADET`     | General AAD execution with the native tape interpreter |
| `DOUBLE`    | General passive execution                              |

`engine_` retains the AAD engine label and stays empty for passive pricing.
Explicit AADET selection leaves `fallback_` empty. A rejected JIT attempt
reports the reason and clears kernel metadata, including after a runtime
guard fails. Budgeted portfolio replay uses the general recording path.

For generated paths, `isa_` and `lanes_` identify the SIMD target.
`codeBytes_` counts emitted code. `workspaceBytesPerWorker_` estimates
kernel scratch, tiles and private accumulation storage. It excludes shared
models, training data and allocator overhead. `forwardSpills_` and
`reverseSpills_` count register spills. `compileSeconds_` covers graph
setup and compilation or cache lookup. `cacheHit_` describes the kernel
lookup. CalibrationMC reports `planReused_` and zero new compile time when
evaluation uses a previously prepared plan. For two generated affine
views, code sizes and spills add, worker storage takes the larger value,
and the reuse flags require both views.

To inspect individual phases, include `<dal/script/jitdiagnostics.hpp>`
and collect events around one or more calls.

```cpp
Dal::Script::JitDiagnostics_ trace;
{
    const Dal::Script::ScopedJitDiagnostics_ observe(&trace);
    const auto result = Dal::Script::MCSimulation<Dal::AAD::Number_>(
        product, model, paths, valuation, settings);
}
for (const auto& event : trace)
    std::cout << event.phase_ << " " << event.execution_.Backend()
              << " " << event.execution_.fallback_ << '\n';
```

The scope is local to the calling thread. Nested scopes temporarily replace
the outer collector. LSMC and AMC emit separate training, replay and
policy valuation decisions. CalibrationMC separates plan creation and
evaluation. Public portfolio replay reports each group or Jacobian block
on its coordinator after the workers finish. Collection adds no per-path
events.

See the [paired experiment](../../../dal-cpp/benchmarks/jit_perf/README.md)
for the numerical checks, measurements and hardware-dependent comparison.
