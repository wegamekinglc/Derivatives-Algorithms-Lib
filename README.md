# DAL - Derivatives Algorithms Library

[![CMake Linux CI](https://github.com/wegamekinglc/Derivatives-Algorithms-Lib/actions/workflows/cmake-linux.yml/badge.svg?branch=master)](https://github.com/wegamekinglc/Derivatives-Algorithms-Lib/actions/workflows/cmake-linux.yml)
[![CMake Windows CI](https://github.com/wegamekinglc/Derivatives-Algorithms-Lib/actions/workflows/cmake-windows.yml/badge.svg?branch=master)](https://github.com/wegamekinglc/Derivatives-Algorithms-Lib/actions/workflows/cmake-windows.yml)
[![Scheduled Benchmarks](https://github.com/wegamekinglc/Derivatives-Algorithms-Lib/actions/workflows/benchmarks.yml/badge.svg?branch=master)](https://github.com/wegamekinglc/Derivatives-Algorithms-Lib/actions/workflows/benchmarks.yml)
[![Codacy Grade](https://app.codacy.com/project/badge/Grade/9c84afd2bb534c6c87584e5d6e4cc420)](https://app.codacy.com/app/wegamekinglc/Derivatives-Algorithms-Lib)
[![Coverage Status](https://coveralls.io/repos/github/wegamekinglc/Derivatives-Algorithms-Lib/badge.svg?branch=master)](https://coveralls.io/github/wegamekinglc/Derivatives-Algorithms-Lib?branch=master)

A C++17 quantitative finance library with built-in Automatic Adjoint Differentiation (AAD). Features include yield curve construction, cross-currency pricing and calibration, Monte Carlo simulation, finite difference PDE solvers, a scripting engine for exotic payoffs with tree-walk and compiled evaluators, and parallel model evaluation.

## CI

Pull requests with source, configuration, or build changes build and test the
native AAD compiler matrix below. Documentation-only changes run the
documentation integrity check and stable Linux/Windows gates without starting
the compile or sanitizer jobs. Pushes to `master` (merges and direct
master pushes) run a lean GCC 14 + Clang 20 subset,
because the pull request already covered every combination. GitHub publishes
one status badge per workflow; open a workflow run for per-job results.
Path-matched pull requests run [Python wheel CI](.github/workflows/dal-python-ci.yml)
for installed-package tests on Linux, Windows, and macOS (Intel and Apple
Silicon); PyPI publication remains in
the tag-only [release workflow](.github/workflows/dal-python-release.yml).

Benchmarks run in a separate [scheduled workflow](.github/workflows/benchmarks.yml)
at 06:00 and 18:00 Asia/Shanghai every day, with manual dispatch available.
Linux compares the current `master` commit with its first parent and runs the
Python and native regression checks. Windows runs benchmarks built with MSVC.
Both jobs request JIT by default. Individual cases can select AADET or fall
back to it. The Windows `environment.json` records a fixed `aad_backend` label
of `aadet`. Use [execution diagnostics](docs/methodology/aad/engines.md#observing-execution)
to identify the backend used by a case.
Results remain in the workflow summaries and 30-day artifacts.
Benchmark failures do not block pull-request or push CI.

| Platform                   | Compiler | Native AAD |
|----------------------------|----------|------------|
| Ubuntu (`ubuntu-latest`)   | GCC 13   | ✓          |
| Ubuntu (`ubuntu-latest`)   | GCC 14   | ✓          |
| Ubuntu (`ubuntu-26.04`)    | GCC 15   | ✓          |
| Ubuntu (`ubuntu-latest`)   | Clang 18 | ✓          |
| Ubuntu (`ubuntu-latest`)   | Clang 19 | ✓          |
| Ubuntu (`ubuntu-latest`)   | Clang 20 | ✓          |
| Windows (`windows-latest`) | MSVC     | ✓          |

- The GCC 14 native AAD leg additionally runs gcov coverage, tracked by Coveralls.
- Windows legs additionally build the `dal-python` bindings and the `dal-excel` add-in.
- Separate Linux jobs cover native diagnostic OFF/ON and Python bindings with
  generated-source verification, documentation integrity, a warning-clean
  build, and ASan/UBSan/TSan spot tests.

## Quick Start

The Linux script [clears the staging directory](docs/installation.md#linux-workspace-build)
before installing if the prefix resolves under `build/`.

```bash
git clone --recursive git@github.com:wegamekinglc/Derivatives-Algorithms-Lib.git
cd Derivatives-Algorithms-Lib
bash build_linux.sh
```

The Linux script builds the core and public C++ libraries and their examples,
stages the install under `build/stage/Release-linux`, and runs CTest, including
portable Excel binding tests when Google Test is available. Use `--full` to
add Python bindings and core benchmarks. The script excludes example and
benchmark tests from its CTest run. To run the examples separately, use
`ctest --test-dir build/Release-linux -L examples --output-on-failure`.
See the [installation guide](docs/installation.md) for other build profiles
and platforms.

## Architecture

```text
dal-cpp (DAL::cpp)
  └─ dal-public (DAL::public)
       ├─ dal-python
       └─ dal-excel
```

The native dependency graph is `dal-cpp ← dal-public ← {dal-python, dal-excel}`.
`dal-public` is a developer-facing convenience facade over core DAL types; it is
not an ABI-isolated compatibility boundary.

| Sub-project   | Purpose                                            |
|---------------|----------------------------------------------------|
| `dal-cpp/`    | Core library: math, curves, models, scripting, AAD |
| `dal-public/` | Public C++ convenience facade over `DAL::cpp`      |
| `dal-python/` | pybind11 Python bindings                           |
| `dal-excel/`  | Excel `.xll` add-in (Windows-only)                 |

Core domains in `dal-cpp/dal/`:

- **math/** — Interpolation, optimization, PDE solvers, random numbers, matrix ops
- **math/aad/** — Built-in Automatic Adjoint Differentiation with scalar/vector adjoints
- **curve/** — Yield curve construction, piecewise forward rates, calibration
- **calibration/** — Market quotes, observations, validation and calibration reports
- **script/** — Expression scripting engine for exotic payoffs, with tree-walk and compiled evaluation modes
- **model/** — Financial models (Black-Scholes, GSR, Hybrid), local-volatility surfaces, and Dupire calibration
- **time/** — Dates, calendars, schedules, and day-count bases
- **protocol/**, **currency/**, **indice/** — Market/contract conventions, currency data, and index/fixing management
- **risk/** — Risk reports, aggregation and [bounded quote hedging](docs/yield-curves/quote-hedge.md)
- **storage/** — Storable objects, archives, and repository integration
- **concurrency/** — Thread pool for parallel Monte Carlo
- **platform/**, **io/**, **string/**, **utilities/** — Infrastructure: configuration, host init, Excel I/O helpers, strings, dictionaries
- **auto/** — Machinist-generated enums and serialization (do not hand-edit)

## Examples

### C++

The [core C++ example catalog](dal-cpp/examples/README.md) groups programs into
products, curves, models and numerical methods, with build targets and run instructions.

The [scripted Monte Carlo example](docs/public-api.md#scripted-monte-carlo)
constructs a product and Black-Scholes model through the public C++ facade,
then calls `ValueByMonteCarlo`. The runnable
[European](dal-cpp/examples/methods/european_mc/) and
[American/Bermudan](dal-cpp/examples/methods/american_put_mc/) C++ examples compare
Monte Carlo prices with analytic or PDE references.

More examples: [Python](dal-python/examples), [Excel](dal-excel/examples), [C++](dal-cpp/examples). The C++ Monte Carlo script examples show both tree-walk and compiled evaluator output where applicable.

Cross-currency examples:

- [reset-aware pricing](dal-cpp/examples/curves/xccy_reset_pricing)
- [staged basis calibration](dal-cpp/examples/curves/xccy_curve_calibration)
- [joint domestic/foreign/basis calibration](dal-cpp/examples/curves/xccy_mtm_calibration)
- [Python joint calibration](dal-python/examples/007.xccy_joint_calibration.py)

Quote-space DV01 examples:

- [C++ single-curve quote risk](dal-cpp/examples/curves/quote_risk)
- [Python single-curve quote risk](dal-python/examples/009.quote_risk.py)
- [Excel worksheet recipe](dal-excel/examples/008.quote_risk.md)
- [Generic joint multi-curve worksheet recipe](dal-excel/examples/009.generic_joint_quote_risk.md)

The quote-risk workflow freezes calibration provenance for exact single-curve,
generic joint multi-curve, sequential same-currency multi-curve, joint XCCY or
staged XCCY basis fits. It aggregates portfolio price-per-decimal quote
sensitivity and DV01 by actual PV currency. Fingerprints reject stale curve
state. For discount and forward quote risk, see the
[sequential multi-curve workflow](docs/yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting).

The [compounded OIS workflow](docs/ccy-curves/compounded-ois.md) uses one frozen
None/Lookback/ObservationShift/Lockout schedule through direct native pricing,
same-source EXACT calibration, fixed-contract signed quote DV01 and signed
par-rate quote sensitivities in bp/bp. Separate
core/public/Python examples and owning 22/26-column audits expose the same
financial contract while retaining legacy `/1` inputs and defaults.

### Script Engine Modes

Monte Carlo script valuation defaults to the compiled evaluator (`compiled=true`).
Pass `compiled=False` in Python or `compiled=false` in C++ to select tree-walk
evaluation. Unset flags also select compiled execution; payoff values and AAD risks
are expected to match tree-walk results up to normal floating-point noise.

For implementation details and parity coverage, see [Script Engine methodology](docs/methodology/script_engine.md#tree-walk-and-compiled-evaluation). To compare runtime locally, build and run the `script_mc_perf` benchmark target:

```bash
bash ./build_linux.sh --benchmarks
./build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf
```

### Script FIX Settings and Diagnostics

Public C++ supports typed product and valuation settings for unquoted
`FIX(index[,date])`, explicit dates/snapshots, and BS/Hybrid EQ bindings while
preserving old call signatures. See the
[settings contract](docs/methodology/script_engine.md#public-c-settings) and
[runnable core C++ example in `dal-cpp/examples/products/script_settings/`](dal-cpp/examples/products/script_settings/).
[fix_mc](dal-cpp/examples/methods/fix_mc) is a runnable Monte Carlo example covering
historical fixings (global store or explicit snapshot), future fixings
(simulated model paths), mixed payoffs, and the evaluation-date fixing policy.

`DescribeScriptProduct` describes ordinary event scripts without reading market
data or the global date. It returns `dal.script-product/2` for those scripts
and `dal.script-amc-product/1` for [physical exercise into cash flows](docs/models/gaussian-short-rate.md#physical-exercise-into-cash-flows).
`ExplainScriptValuation` returns
`dal.script-valuation/1` from one default price preparation: it may read history,
submits no workers, and does not cache the next valuation.
`ExplainScriptSimulation` returns `dal.script-simulation/1` from a full
double valuation on exercise products (plain products skip the run and
report an empty event array) with per-exercise-event statistics. Python projects the
same settings and diagnostics through keyword-only settings classes,
`Product_Describe`, `ScriptValuation_Explain`, and `ScriptSimulation_Explain` — see
[Historical and Future FIX](dal-python/README.md#historical-and-future-fix).
Excel exposes settings handles with `PRODUCT.NEWWITHSETTINGS` /
`MONTECARLO.VALUEWITHSETTINGS` plus the chunk-valued `PRODUCT.DESCRIBE`,
`SCRIPTVALUATION.EXPLAIN`, and `SCRIPTSIMULATION.EXPLAIN` — see
[Excel FIX Settings and Diagnostics](docs/excel/script-settings.md).

### Script Product Debug Dumps

Legacy script dumps include the s-expression listing
(`DebugScriptProduct` in C++, `Product_Debug` in Python), a versioned JSON AST
for machine consumers (`DebugScriptProductJson` / `Product_DebugJson`, schema
`dal.script-product/1`, rejecting FIX, scalar EXERCISE or nonempty default indices), and a
width-aware Unicode tree with an ASCII fallback
(`DebugScriptProductTree` / `Product_DebugTree`). See
[Product Debug Outputs](docs/methodology/script_engine.md#product-debug-outputs)
for the formats.

### Excel

See the [Excel interface chapter](docs/excel/README.md) for worksheet formulas
and handle conventions. Python examples are in the
[Python interface chapter](docs/python/README.md).

## Documentation

- **[Installation Guide](docs/installation.md)** — Canonical setup workflows
- **[Architecture Guide](docs/architecture.md)** — Components, ownership, and execution flows
- **[C++ Public API Guide](docs/public-api.md)** — public facade entry points
- **[Python Interface](docs/python/README.md)** — Python bindings and examples
- **[Excel Interface](docs/excel/README.md)** — worksheet functions and handles
- **[Contributing Guide](CONTRIBUTING.md)** — Development and review workflow
- **[Documentation Index](docs/README.md)** — All methodology and component guides
- **[Web UI](https://github.com/wegamekinglc/dal-web)** — portfolio management UI (separate repository)

Methodology notes (see the index above for the full list):

- [Automatic Adjoint Differentiation](docs/methodology/aad/README.md) — recording, numerical operators, Monte Carlo and financial risk
- [Yield Curve](docs/yield-curves/construction.md) and [Yield-Curve Jacobian](docs/yield-curves/jacobian-risk.md) — discount curves, calibration, inverse-Jacobian transforms, and production quote-space DV01
- [Cross-Currency Pricing and Calibration](docs/ccy-curves/pricing-calibration.md) — fixed, resettable, and MTM swaps; immutable fixing snapshots; staged basis and simultaneous domestic/foreign/basis calibration
- [Interpolation](docs/methodology/interpolation.md) — linear, log-linear, cubic interpolators
- [PDE](docs/methodology/pde/README.md) — finite-difference framework, European pricing/adjoints, deterministic-carry Bermudan/American prices, and owning fixed-plan risk across C++/Python/Excel
- [Script Engine](docs/methodology/script_engine.md) — expression scripting, fuzzy AAD evaluation, and compiled evaluator parity
- [Monte Carlo](docs/methodology/monte-carlo/README.md) — simulation, LSM, sampling, RQMC, and AAD
- [Models](docs/models/README.md) — Black/Bachelier pricing, Black-Scholes, correlated-equity and hybrid simulation, and Dupire calibration
- [Matrix](docs/methodology/matrix.md) — matrix and linear algebra

## License

MIT License — see [LICENSE](LICENSE)

## References

- Tom Hyer, *Derivatives Algorithms: Volume 1: Bones* ([repo](https://github.com/TomHyer/DA_Bones_Mirror))
- Antoine Savine, *Modern Computational Finance: AAD and Parallel Simulations* ([repo](https://github.com/asavine/CompFinance))
- Antoine Savine, *Modern Computational Finance: Scripting for Derivatives and xVA* ([repo](https://github.com/asavine/Scripting))
- Brian Huge and Jesper Andreasen, *Finite Difference Methods for Financial PDEs* ([repo](https://github.com/brnohu/CompFin))
