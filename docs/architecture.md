# DAL Architecture

DAL is a C++17 quantitative-finance workspace with a core numerical engine,
developer-facing adapters, and Python and Excel delivery surfaces.

## Components and Dependency Direction

```text
dal-cpp (DAL::cpp)
  └─ dal-public (DAL::public)
       ├─ dal-python (_dal / dal)
       └─ dal-excel (.xll, Windows)
```

The native build dependency direction is:

```text
dal-cpp <- dal-public <- {dal-python, dal-excel}
```

| Component     | Responsibility                                                                                       |
|---------------|------------------------------------------------------------------------------------------------------|
| `dal-cpp/`    | Math, AAD, curves, models, scripting, Monte Carlo, PDEs, random generation, storage, and concurrency |
| `dal-public/` | Convenience builders and valuation/calibration entry points over core DAL types                      |
| `dal-python/` | pybind11 module plus small Python convenience wrappers                                               |
| `dal-excel/`  | Excel conversion, object repository, and Machinist-generated worksheet registration                  |

`DAL::cpp` and `DAL::public` are exported as installable CMake packages.
Non-Windows core builds can also register `dal_excel_portable_tests` against
the public facade when portable Excel tests are enabled and Google Test is
available. These exercise binding contracts without building the Windows XLL.
`DAL::public` is not an ABI-isolated layer: its headers expose core handles and
concrete value types, so consumers remain coupled to compatible core headers and
libraries.

Python and Excel production sources include DAL contracts only through
`dal-public/src/` and link `DAL::public`. Shared calendar operations,
interpolation construction/evaluation, model construction, serialization, and
repository access belong to that facade. Bindings convert arguments and results
and expose methods on the facade's value types. `types.hpp` provides shared
values; `host.hpp` provides environment and conversion contracts for generated
Excel adapters. CMake checks production and generated sources for direct core
includes and rejects direct core links. Native observer hooks used by Excel
tests live under `dal-excel/tests/support/` and are compiled into the XLL only
when tests are enabled.

Core C++ examples live under `dal-cpp/examples/`, use core APIs and depend on
`DAL::cpp`. The [core catalog](../dal-cpp/examples/README.md) groups them by primary
purpose into `products/`, `curves/`, `models/` and `methods/`.
`DAL_CPP_BUILD_EXAMPLES=ON` enables them independently of
`DAL_BUILD_PUBLIC`. They must not include or link the public facade, including
through shared helpers or conditional targets.

Examples using facade builders or valuations live under `dal-public/examples/`
and link `DAL::public`, which depends on `DAL::cpp`. `DAL_PUBLIC_BUILD_EXAMPLES`
controls these targets within the public component. See the
[facade catalog](../dal-public/README.md#examples) for target and CTest names,
the [AAD examples](methodology/aad/examples.md) for risk workflows and the
[installation guide](installation.md#common-cmake-options) for defaults.

## Core Organization

The main core namespaces live under `dal-cpp/dal/`:

| Area                    | Contents                                                                                                     |
|-------------------------|--------------------------------------------------------------------------------------------------------------|
| `math/`                 | Vectors, matrices, interpolation, root finding, integration, optimization, random generation, PDE primitives |
| `math/aad/`             | Selectable JIT and AADET reverse sweeps with scalar/vector adjoints                                                 |
| `curve/`                | Discount/forward curves, calibration instruments, single- and multi-curve solvers                            |
| `calibration/`          | Market quotes, observations, units, validation and calibration reports                                       |
| `script/`               | Product preprocessing, parsing, domain analysis, tree-walk/compiled evaluation, Monte Carlo                  |
| `model/`                | Black-Scholes, correlated equities, hybrid composition, Dupire calibration, implied/local volatility         |
| `time/`                 | Dates, calendars, schedules, and day-count bases                                                             |
| `protocol/`             | Market and contract conventions: accrual, payment, coupon, option types, collateral                          |
| `currency/`             | Currency definitions and static data                                                                         |
| `indice/`               | Index interfaces, fixing stores and immutable snapshots, name-driven parsers                                 |
| `risk/`                 | Risk reports, aggregation, [bounded quote hedging](yield-curves/quote-hedge.md), and [xVA exposure/valuation adjustments](methodology/xva.md) |
| `storage/`              | Storables, archives, process-wide dates/fixings, and repository integration                                  |
| `concurrency/`          | Lazy process-wide worker pool and synchronized task queue                                                    |
| `platform/`             | Compile-time configuration, constants, host and process initialization                                       |
| `io/`                   | Excel driver/import helpers                                                                                  |
| `string/`, `utilities/` | String type, algorithms, dictionary, and environment/composite helpers                                       |
| `auto/`                 | Machinist-generated enums, storables, and readers/writers                                                    |

Methodology belongs in `docs/methodology/`; local source comments document the
invariants needed to maintain a symbol safely.

## Runtime Ownership

DAL combines process-wide coordination state with thread-local numerical state.
Callers embedding the library need to preserve that distinction.

| State                                | Ownership and contract                                                                                                                                                                                                                                              |
|--------------------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Evaluation date                      | Process-wide store value. Reads use the global-store mutex; mutation, scoped overrides, and native valuation also participate in the re-entrant valuation/mutation barrier.                                                                                         |
| Accounting date                      | Process-wide store value. Reads and writes use the global-store mutex but do not participate in the valuation/mutation barrier.                                                                                                                                     |
| Fixings                              | Process-wide store. Reads and writes use the global-store mutex. Fixings mutation still does not acquire the evaluation-date barrier, so a valuation requiring one stable view must use an explicit `MarketFixingSnapshot_`.                                        |
| Market-fixing snapshot               | Immutable operation-level value retained by reset-aware pricing/calibration results. An explicit snapshot is authoritative; when omitted, staged/joint XCCY calibration gathers required historical requests and copies the process-wide store once before solving. |
| Calendar/currency/index registration | Initialized once per process by `InitGlobalData` / Python module initialization.                                                                                                                                                                                    |
| Thread pool                          | Process-wide singleton, inactive until explicit start or first task. Lifecycle and queue transitions are synchronized.                                                                                                                                              |
| AAD tape                             | One tape per executing thread (`thread_local`). Calibration guards and simulation batches rewind their thread's tape before reuse.                                                                                                                                  |
| Script compiled stacks               | Operand stacks belong to each `EvalState_`; recursive compiled evaluation reuses that state, and AAD stack values cannot outlive the task/tape that owns them.                                                                                                      |
| Excel object repository              | Host/environment-owned repository of storable handles used between worksheet calls.                                                                                                                                                                                 |

`MarketFixingSnapshot_` therefore gives one pricing or calibration operation a stable
fixing view rather than a live view of the process-wide fixing store.

### Evaluation-date synchronization

Evaluation-date access uses two native synchronization mechanisms with one
fixed lock order:

```text
valuation/mutation barrier -> global-store mutex
```

The valuation/mutation barrier is re-entrant. `ValueByMonteCarlo` holds it from
input/settings validation through preparation until all simulation work and
aggregation have completed or unwound. `ExplainScriptValuation` holds the same
barrier through preparation and diagnostic rendering. `ExplainScriptSimulation`
also holds it throughout validation, simulation and reporting. These calls
serialize even with an explicit `evaluationDate_`. An explicit date causes no
global date reads or writes; an omitted date is captured once into the settings
copy. Evaluation-date setters acquire the same barrier and then the store mutex,
so a setter on another thread waits for the operation to finish.

Evaluation-date getters acquire only the store mutex. They can therefore run on
worker or caller threads while a valuation owns the barrier and return the
stable current date. Code holding the store mutex must never attempt to acquire
the barrier.

A scoped evaluation-date override acquires the barrier before reading the saved
date and retains ownership through its full lifetime. It changes and restores
the value under the store mutex, restoring before releasing the barrier. Nested
overrides restore in LIFO order; moving the guard transfers the restoration
obligation, and exception unwinding restores the prior date.

The Python `MonteCarlo_Value`, `EvaluationDate_Get`, and `EvaluationDate_Set`
bindings release the GIL before entering their native synchronized work. Native
guards and store locks are released before the binding scope reacquires the GIL.

### Thread pool policy

Loading DAL does not create worker threads. The pool records a logical thread
count and starts lazily when work is submitted; a capacity of $N$ creates
$N-1$ background workers because the calling thread can participate through
`ActiveWait`.

The default capacity is the detected hardware concurrency. Set `DAL_NUM_THREADS`
to a positive integer before loading DAL to request a smaller limit; the value is
capped at hardware concurrency. Invalid, empty, or zero values fall back to the
hardware default. Native callers may also pass a positive count on the first
`InitGlobalData` call or explicitly restart `ThreadPool_`.

During shutdown, tasks already claimed by a worker or an `ActiveWait` caller
finish before `Stop()` returns. Tasks still queued and unclaimed are cancelled;
their futures become ready with `std::future_errc::broken_promise`. Restarting
begins a fresh generation only after claimed callers have drained and the old
queue has been reset.

### AAD tape policy

An AAD number belongs to the tape and recording frame in which it was created.
Do not transfer live AAD expressions between threads. Tape-based Monte Carlo constructs the
active model on its executing thread and owns the model, path, evaluator,
random-generator, and tape activity per worker. Curve calibration uses
`TapeGuard_` to rewind the current thread's tape on entry and exit, including
exception unwind.

## Scripted Monte Carlo Valuation Flow

```text
C++ / Python / Excel caller
  -> product and model builders
  -> ValueByMonteCarlo / MonteCarlo_Value / MONTECARLO.VALUE
  -> copy settings and resolve one explicit or global valuation date
  -> MCSimulation<double> or MCSimulation<AAD::Number_>
  -> model factory
  -> prepare: parse, collect observations, validate, allocate/init model,
       seal history, replay past state, optionally compile
  -> path batches on the DAL thread pool
  -> tree-walk or compiled evaluator
  -> PV and optional AAD risks
```

`numPath` must be positive at the public valuation boundary. The script
compiled evaluator is the default; explicit `compiled=false` selects tree-walk
execution with the same payoff/risk contract. The [AAD engine](methodology/aad/engines.md)
can compile a complete scalar path and share its code across workers. General
tape execution uses a separate recording for each worker's path batch.

Public C++ settings select the script default index, date/policy, and
immutable fixing snapshot; model-sourced FIX observations bind to the model's
supported equity or rate outputs by index name. Python projects these settings through
keyword-only native classes, and Excel through immutable settings handles;
both bindings retain their legacy signatures with default native preparation.
Each Value and Explain call prepares independently;
Describe inspects contract syntax without date, model, or history access.
Script archive v3 stores original contract text, default identity, and selected
regression features, while retaining the v1 and v2 readers. No runtime market
or prepared state is persisted. See
[script settings and diagnostics](methodology/script_engine.md#public-c-settings).

## Curve Calibration Flow

```text
instrument/convention builders
  -> validated spec, curve layout, and model-rate residuals
  -> single/staged curves: CalibrateYieldCurve / CalibrateMultiCurve
  -> staged XCCY basis: CalibrateCrossCurrencyMarket
       -> supplied domestic/foreign blocks + basis parameters + one fixing snapshot
  -> joint XCCY: CalibrateJointXccyMarket
       -> domestic declarations + foreign declarations + basis declaration
       -> one fixing snapshot + named parameter/residual ranges
  -> exact or approximate underdetermined solve
       -> eligible AAD analytic Jacobian or explicit bumped mode
  -> solved curves, diagnostics, and optional matrices
```

Exact calibration uses the weighted least-change solver and can expose the
forward Jacobian plus effective inverse Jacobian. Approximate calibration trades
fit against distance from the reference parameters. Staged multi-curve calibration
solves stages in order; staged XCCY supplies the domestic and foreign curve blocks
while fitting a basis curve, and joint XCCY stacks domestic, foreign, and basis
declarations into one residual system. See
[yield-curve construction](yield-curves/construction.md),
[yield-curve Jacobian](yield-curves/jacobian-risk.md), and
[cross-currency pricing and calibration](ccy-curves/pricing-calibration.md).

For [meeting dates and temporary spreads](yield-curves/meeting-turn-fit.md),
`PreparedEventCalibration_` fits single-period quotes with a square linear
solve on log accrual factors. The [term portfolio P&L example](yield-curves/rate-portfolio-pnl.md)
uses this fit to separate the effects of a moving curve grid, fixings and
market quotes across two closes.

## Generated Code

Machinist consumes interface/configuration markup from
`dal-cpp/config/dal.ifc` and `dal-cpp/config/dal.mgl`. The `dal_generate` target
updates both generated trees:

```text
dal-cpp/dal/auto/   core enums, storables, and readers/writers
dal-excel/auto/     worksheet registration and conversion glue
```

Regenerate both trees whenever markup changes:

```bash
cmake --build build/core-dev --target dal_generate
cmake --build build/core-dev --target dal_check_generated
```

`dal_check_generated` regenerates and fails when tracked output differs or new
untracked output appears. Generated files travel with the markup change; they
are not hand-edited.

## Public Delivery Surfaces

- C++ consumers use installed `DAL::cpp` and/or `DAL::public` targets.
- Python imports `dal`; the `_dal` module initializes DAL globals and exposes
  opaque handles plus Python-friendly builders.
- Excel uses generated worksheet functions and stores object handles in its
  repository between calls.

See the [public API guide](public-api.md) for supported entry points and the
[installation guide](installation.md) for build and package consumption.
