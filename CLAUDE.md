# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository. Keep this as operational guidance for agents; keep public project orientation in [README.md](README.md), and put method-level explanations under `docs/methodology/`.

This file is the agent-facing source of truth for build/test commands, workspace CMake options, and the architecture map. Sibling agent guides — [AGENTS.md](AGENTS.md) (Codex), [.github/copilot-instructions.md](.github/copilot-instructions.md) (GitHub Copilot) — keep per-audience specifics and link back here rather than duplicating. Coding and test conventions live in [.claude/rules/](.claude/rules/) (linked below); published setup and architecture docs live in [docs/](docs/).

## Build Commands

```bash
# Default Linux build (configures core + public C++ + examples and portable
# Excel tests when GTest is available via the Release-linux preset, installs
# into build/stage/Release-linux, and runs CTest excluding benchmarks and examples).
# Pass --full for Python plus benchmarks, --benchmarks for benchmarks only, or
# --generate to regenerate Machinist sources.
bash ./build_linux.sh

# Named developer presets (they declare their own binary directories)
cmake --preset core-dev
cmake --build build/core-dev --parallel
ctest --test-dir build/core-dev --output-on-failure
# full-dev adds Python and benchmarks; distribution omits tests, examples and benchmarks.

# Manual build (top-level workspace) -- Release-linux/Debug-linux do not declare a
# binaryDir, so pass -S/-B explicitly (this is what build_linux.sh does) and use
# cmake --build / cmake --install instead of raw make.
cmake --preset=Release-linux -S . -B build/Release-linux
cmake --build build/Release-linux -j32
cmake --install build/Release-linux

# Debug build
cmake --preset=Debug-linux -S . -B build/Debug-linux
cmake --build build/Debug-linux -j32
cmake --install build/Debug-linux

# Windows (x64 Visual Studio developer shell)
build_windows.bat
build_windows.bat --full-tests
```

The top-level `CMakeLists.txt` is a thin workspace that selects sub-projects via options. The agent-critical subset:

- `DAL_CPP_BUILD_TESTS` (default `ON`) — build the `dal-cpp` test suite
- `DAL_PUBLIC_BUILD_TESTS` (default `ON`) — build the `dal-public` test suite
- `DAL_CPP_BUILD_BENCHMARKS` — build the core benchmarks. The CMake default is `ON`, the `base` preset sets it to `OFF`, and `full-dev` enables it. Use `--benchmarks` or `--full` with `build_linux.sh`.
- `DAL_BUILD_PYTHON` (default `OFF`) — build `dal-python` (pybind11 + Python package)
- `DAL_PUBLIC_BUILD_EXAMPLES` — build facade examples; defaults to `DAL_CPP_BUILD_EXAMPLES` in a workspace
- `DAL_PUBLIC_BUILD_BENCHMARKS` (default `OFF`) — build facade projection benchmarks
- AAD uses the built-in native implementation only. Removed `DAL_USE_ADEPT_AAD`, `DAL_USE_XAD_AAD`, and `DAL_USE_CODIPACK_AAD` options reject when enabled; see [native AAD configuration](docs/installation.md#native-aad-configuration).
- `DAL_ENABLE_SANITIZERS` (default empty, i.e. instrumentation off) — semicolon-separated sanitizer list (e.g. `"address;undefined"` or `"thread"`); GCC/Clang only, applies `-fsanitize=<list>` to the compile and link of every target in the workspace, plus compile-only `-fno-omit-frame-pointer`

The full workspace option table (sub-project, example, native-arch, and MSVC-runtime toggles) lives in [docs/installation.md](docs/installation.md#common-cmake-options).

CMake installs into a per-preset stage directory (`CMAKE_INSTALL_PREFIX=${sourceDir}/build/stage/${presetName}` in `CMakePresets.json`); `build_linux.sh` installs into `build/stage/Release-linux/`, placing binaries in `bin/`, libraries in `lib/`, and headers in `include/` under that stage directory.

## Running Tests

CTest runs the enabled workspace tests. The main Google Test executables include

- `dal_cpp_tests` — core library tests (built from `dal-cpp/tests/`)
- `dal_public_tests` — public-API tests (built from `dal-public/tests/`)
- `dal_excel_portable_tests` — Excel binding contract tests on non-Windows hosts,
  when `DAL_BUILD_EXCEL_PORTABLE_TESTS` and `DAL_EXCEL_BUILD_TESTS` are enabled
  and Google Test is available; this does not build an XLL

```bash
# Run all registered tests (build_linux.sh puts the build tree at build/Release-linux)
ctest --test-dir build/Release-linux --output-on-failure

# Run a single binary directly (build tree)
./build/Release-linux/dal-cpp/dal_cpp_tests
./build/Release-linux/dal-public/dal_public_tests

# Run a single test suite
./build/Release-linux/dal-cpp/dal_cpp_tests --gtest_filter=<SuiteName>.*

# Run a single test
./build/Release-linux/dal-cpp/dal_cpp_tests --gtest_filter=<SuiteName>.<TestName>

# Focused script tree-walk/compiled evaluator parity checks
./build/Release-linux/dal-cpp/dal_cpp_tests --gtest_filter='ScriptCompiledParityTest.*:ScriptCompiledParityFuzzTest.*'
```

With Python bindings and tests enabled, CTest runs `dal_python_pytest` with
the configured interpreter and build-tree package. See the
[verification commands](docs/installation.md#verification).

CTest also registers configuration-script tests that are not part of the GoogleTest binaries: `dal_native_aad_configuration`, `dal_aad_profiling_configuration`, and `dal_optional_excel_configuration` (top-level `tests/`). The installed-consumer check under `tests/installed-consumer/` is driven by CI.

For script engine performance changes, build and smoke-run the benchmark (benchmarks are off in the `base` preset, so enable them explicitly):

```bash
cmake --preset=Release-linux -S . -B build/Release-linux -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build build/Release-linux --target script_mc_perf -j 4
./build/Release-linux/dal-cpp/benchmarks/script_mc_perf/script_mc_perf
```

The paired regression gate runs in the twice-daily scheduled benchmark workflow and lives in `.github/scripts/check_benchmark_regressions.py`; see [.codex/references/benchmark-workflow.md](.codex/references/benchmark-workflow.md#scheduled-workflow-reproduction) for reproducing it locally.

## Code Style

Formatting follows `.clang-format` (LLVM-based):
- 4-space indentation, 150 column limit
- `PointerBindsToType: true` (use `T*` not `T *`)
- Braces attach style (`BreakBeforeBraces: Attach`)

There is no CI format gate; run `clang-format` on touched files before publishing.

The full conventions live in the [code style guide](.claude/rules/code-style.md); test conventions in the [unit test style guide](.claude/rules/unit-test-style.md).

## Architecture

This is a C++17 quantitative finance library with AAD (Automatic Adjoint Differentiation) support, organized as a multi-project workspace.

```
Derivatives-Algorithms-Lib/
├── CMakeLists.txt          (thin workspace selecting sub-projects)
├── dal-cpp/                DAL::cpp — core library (always built)
├── dal-public/             DAL::public — public API, depends on DAL::cpp
├── dal-python/             DAL::python — pybind11 + Python package, depends on DAL::public
└── dal-excel/              DAL::excel — Excel add-in, depends on DAL::public (Windows-only)
```

The dependency graph is `dal-cpp ← dal-public ← {dal-python, dal-excel}`. Each sub-project owns its own `CMakeLists.txt` and stands alone as a buildable target. The published deep-dive — component boundaries, runtime ownership, and execution flows — is [docs/architecture.md](docs/architecture.md).

**Core library (`dal-cpp/`)** — built as the `dal_cpp` target (alias `DAL::cpp`):
- `dal-cpp/dal/math/` — numerical algorithms: interpolation, optimization, PDE solvers, random number generation, matrix ops, root finding, AAD
- `dal-cpp/dal/script/` — expression scripting engine using visitor pattern (parser → AST nodes → simulation/evaluation), with compiled evaluation by default, explicit `compiled=false` for tree-walk evaluation, and legacy-text, JSON, and Unicode-tree debug dumps
- `dal-cpp/dal/model/` — financial models
- `dal-cpp/dal/curve/` — yield/discount curve handling
- `dal-cpp/dal/calibration/` — market quotes, observations, units, validation and calibration reports
- `dal-cpp/dal/time/` — dates, calendars, schedules, and day-count bases
- `dal-cpp/dal/protocol/` — market and contract conventions (accrual, payment, coupon, option types, collateral)
- `dal-cpp/dal/currency/` — currency definitions and static data
- `dal-cpp/dal/indice/` — index interfaces, fixing stores and immutable snapshots, and name-driven parsers
- `dal-cpp/dal/risk/` — risk reports, aggregation and bounded quote hedging
- `dal-cpp/dal/concurrency/` — thread pool and concurrent queue
- `dal-cpp/dal/storage/` — storable objects, archives and persistence. CMake excludes `dal-cpp/dal/storage/_repository.cpp` from the source list because `dal-cpp/dal/storage/globals.cpp` includes it directly.
- `dal-cpp/dal/platform/` — compile-time configuration, constants, host and process initialization
- `dal-cpp/dal/io/` — Excel driver/import helpers
- `dal-cpp/dal/string/`, `dal-cpp/dal/utilities/` — string type plus algorithms, dictionary, and environment/composite helpers
- `dal-cpp/dal/auto/` — auto-generated code (Machinist output, glob-included into the library)
- `dal-cpp/dal/benchmarks/` — shared benchmark harness header (`bench.hpp`)
- `dal-cpp/tests/` — Google Test files compiled into the `dal_cpp_tests` binary
- `dal-cpp/test-support/` — test-only helpers shared across suites
- `dal-cpp/examples/` — standalone example programs (AAD, Monte Carlo vanillas and exotics, finite difference, curve and cross-currency calibration, yield-curve Jacobian and quote risk, interpolation, scripting, concurrency, Sobol, Excel export, underdetermined optimization)
- `dal-cpp/benchmarks/` — standalone performance benchmark programs, one executable per target (24 total: matrix, script, tape, jacobian, pde, rng, interp, json, krylov, banded, cholesky, specialfunctions, black, iv_brent, script_mc, jit, curve_calibration, xccy, xva, ycinstrument, threadpool, stacks, rate_risk, quote_risk). Each registers under the CTest `benchmark` label. CI discovers them with `ctest -N -L benchmark`. The Linux build script excludes benchmark and example labels with `-LE "benchmark|examples"`. The paired regression script gates a 9-target subset. `script_mc_perf` compares tree-walk and compiled script evaluation. `json_perf` and the optional active interpolation profiles are informational.
- `dal-cpp/externals/` — git submodules for Google Test, RapidJSON, Machinist, pybind11, and Eigen
- `dal-cpp/config/` — Machinist input (`dal.ifc`, `dal.mgl`)
- `dal-cpp/cmake/` — `Platform.cmake` and helpers

**Public API (`dal-public/`)** — built as the `dal_public` target (alias `DAL::public`):
- `dal-public/src/` — C++ wrapper layer that depends only on `DAL::cpp`'s public headers
- `dal-public/tests/` — public-API tests compiled into `dal_public_tests`
- `dal-public/examples/` — separate facade examples
- `dal-public/benchmarks/` — separate facade projection benchmarks

**Python bindings (`dal-python/`, off by default)** — depends on `DAL::public`:
- `dal-python/src/bindings/` — pybind11 binding module
- `dal-python/src/dal/` — Python package (`__init__.py`, `api.py`)
- `dal-python/tests/` — pytest-based tests

**Excel add-in (`dal-excel/`, Windows-only, off by default)** — depends on `DAL::public`:
- `dal-excel/src/` — Excel binding sources
- `dal-excel/auto/` — Machinist output for Excel `xl_*` wrappers
- `dal-excel/tests/` — Excel-specific tests, also built as portable binding
  contract tests on non-Windows hosts when enabled and Google Test is available

**Code generation** — `dal-cpp/config/dal.ifc` is processed by the Machinist tool. On Linux, regeneration is opt-in: `build_linux.sh --generate` (or `cmake --build build/Release-linux --target dal_generate` on a configured tree) runs Machinist twice; `build_windows.bat` always rebuilds Machinist and refreshes generated sources before configuring:
- once with `-d ./dal-cpp/dal` to produce core enum and serialization files under `dal-cpp/dal/auto/`
- once with `-d ./dal-excel` to produce Excel public-function stubs under `dal-excel/auto/`

**External dependencies** (`dal-cpp/externals/`, git submodules):
- `googletest/` — Google Test framework
- `rapidjson/` — JSON parsing
- `machinist/` — code generation tool
- `pybind11/` — Python bindings (used by dal-python)
- `eigen/` — linear algebra

## Methodology

Detailed documentation of the quantitative methods implemented in this library:

- **Automatic Adjoint Differentiation (AAD)** — [AAD methodology](docs/methodology/aad/README.md)
- **Structural Jacobians** — [Support plans and native rate-trade execution](docs/methodology/aad/structural-jacobians.md)
- **Scoped Passive Constants** — [Core GSR Monte Carlo opt-in and limits](docs/methodology/aad/passive-constants.md)
- **Yield Curve Construction** — [Yield curve construction](docs/yield-curves/construction.md)
- **Underdetermined Search** — [Underdetermined search](docs/methodology/underdetermined_search.md)
- **Cross-Currency Calibration** — [Cross-currency calibration](docs/ccy-curves/pricing-calibration.md)
- **Interpolation** — [Interpolation](docs/methodology/interpolation.md)
- **Matrix and Linear Algebra** — [Matrix and linear algebra](docs/methodology/matrix.md)
- **Log-Discount Curve** — [Log-discount curve](docs/yield-curves/log-discount.md)
- **PDE Framework, Grid Construction, and Coordinate Maps** — [PDE framework](docs/methodology/pde/framework.md)
- **Bermudan and American PDE Pricing and Risk** — [Early-exercise PDE](docs/methodology/pde/early-exercise.md), including deterministic carry, dated events, LCP residuals, owning prices and fixed-plan full-repricing native partials across core/public C++, Python and Excel; numerical qualification has fixed fixture/scale/level scope
- **Yield-Curve Jacobian and Inverse-Jacobian Risk** — [Yield-curve Jacobian](docs/yield-curves/jacobian-risk.md)
- **Rate-Trade Node Risk and Portfolio Aggregation** — [Node-risk methodology](docs/yield-curves/node-risk.md)
- **Generic Joint Multi-Curve Quote DV01** — [Joint quote-risk methodology](docs/yield-curves/joint-quote-risk.md)
- **Script Engine** — [Script engine](docs/methodology/script_engine.md), including named FIX observations with historical preparation, valuation settings and Describe/Explain diagnostics, tree-walk, fuzzy AAD, compiled evaluation, parity coverage, product debug dumps, and benchmarks
- **Core Script Calibration Contracts** — [Script calibration contracts](docs/methodology/script_calibration_contract.md), including immutable contract data, typed bindings, quote/observation axes and persistence
- **Dupire Local Volatility** — [Dupire local volatility](docs/models/dupire.md)
- **Constrained Market IV Surfaces** — [Market IV surfaces](docs/models/market-iv-surface.md), including global SSVI certificates, analytic Dupire, owning snapshots and full quote refits
- **Market-Grid Local-Volatility Qualification** — [Independent numerical gates](docs/methodology/monte-carlo/market-iv-local-vol-validation.md), including canonical grids, fixed Brownian coordinates, SE-only stopping and evidence reuse
- **Black / Bachelier Vanilla Pricing** — [Black / Bachelier vanilla pricing](docs/models/black-scholes.md)
- **Numerical Quadrature** — [Numerical quadrature](docs/methodology/quadrature.md)
- **Random Number Generation and Path Construction** — [Random and path generation](docs/methodology/monte-carlo/sampling.md)
- **Dates, Calendars, and Schedules** — [Dates and calendars](docs/methodology/dates.md)
- **Index Names and Parsing** — [Index parsing](docs/methodology/index_parsing.md)

Notable fundamental changes are recorded in [CHANGELOG.md](CHANGELOG.md).

## Rules to follow

- **coding style**: [Code style guide](.claude/rules/code-style.md)
- **unit test style**: [Unit test style guide](.claude/rules/unit-test-style.md)

Documentation guidance:
- Keep `README.md` concise and user-facing; link to detailed methodology instead of duplicating it.
- Put script engine evaluator details in [docs/methodology/script_engine.md](docs/methodology/script_engine.md), especially tree-walk vs compiled behavior, AAD/fuzzy behavior, parity tests, and benchmark scope.
- Update [CHANGELOG.md](CHANGELOG.md) only for notable behavior, API, methodology, or performance-facing changes.

## Specialist agents

`dal-orchestrator` selects the route for each task using the
[DAL agent contracts](.claude/agents/README.md#roles-and-routing).
`dal-doc-writer` reconciles documentation against the current implementation and
determines whether a change belongs in [CHANGELOG.md](CHANGELOG.md).
