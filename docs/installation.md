# Installation Guide

This is the canonical setup guide for the DAL workspace. Component READMEs link
here instead of maintaining separate build recipes.

## Requirements

| Surface  | Requirements                                                                |
|----------|-----------------------------------------------------------------------------|
| Core C++ | Git with submodules, CMake 3.21+, a C++17 compiler, and a build tool        |
| Linux    | GCC 13+ or Clang 18+; Make or Ninja                                         |
| Windows  | Visual Studio 2022 or 2026 C++ toolchain and Ninja                          |
| Python   | CPython 3.9-3.14 with development headers (`>=3.9,<3.15`); `uv` recommended |
| Excel    | Windows and Microsoft Excel; build the XLL with `DAL_BUILD_EXCEL=ON`        |

Clone all submodules:

```bash
git clone --recursive git@github.com:wegamekinglc/Derivatives-Algorithms-Lib.git
cd Derivatives-Algorithms-Lib
```

For an existing non-recursive clone:

```bash
git submodule update --init --recursive
```

## Linux Workspace Build

> [!WARNING]
> Before installing, `build_linux.sh` recursively deletes the install prefix
> if its resolved path is under the repository's `build/` directory. This
> includes custom `DAL_INSTALL_DIR` paths and symlink targets. Use a disposable
> staging directory separate from the build tree (`DAL_BUILD_DIR`). Elsewhere,
> the script keeps the directory but installation can overwrite files.

Run the script from the repository root:

```bash
bash ./build_linux.sh
```

The default is a core development build: core and public C++ libraries, tests,
examples, and non-Windows portable Excel binding tests when Google Test is
available, with Python and benchmarks disabled. It configures
`build/Release-linux`, installs to `build/stage/Release-linux`, and runs CTest
with `-LE "benchmark|examples"`. To run the example tests from that build,
use `ctest --test-dir build/Release-linux -L examples --output-on-failure`.
It does not regenerate tracked Machinist output unless requested.

### Script options

| Option         | Effect                                                                       |
|----------------|------------------------------------------------------------------------------|
| `--full`       | Enable Python bindings and benchmarks                                        |
| `--benchmarks` | Enable native benchmark targets                                              |
| `--generate`   | Run the `dal_generate` target before the normal build                        |
| `--coverage`   | Enable coverage and produce a report with an available coverage tool         |
| `--python`     | Enable Python bindings and select an exact supported minor (for example 3.9) |

Examples:

```bash
bash ./build_linux.sh --full
bash ./build_linux.sh --python 3.9
bash ./build_linux.sh --benchmarks
bash ./build_linux.sh --generate
BUILD_TYPE=Debug bash ./build_linux.sh
```

The script uses `dal-python/.venv` for Python builds. It accepts CPython
in `>=3.9,<3.15`. Pass `--python` with 3.9, 3.10, 3.11, 3.12, 3.13 or 3.14
to select an exact minor. The script checks an existing environment and
stops on a mismatch without replacing it.

For a new environment the script prefers `uv`. If `uv` is unavailable,
`--python 3.9` selects `python3.9` on `PATH` when present. Otherwise the
script checks that `python3` matches the requested minor. With neither
`uv` nor a selector, it checks `python3` against the supported range.
The script installs `pybind11==3.1.0`, adds `pytest` and `numpy` if needed,
and configures CMake with the environment's interpreter.

Useful environment overrides are:

| Variable                 | Meaning                                                          |
|--------------------------|------------------------------------------------------------------|
| `BUILD_TYPE`             | `Release` by default; `Debug` selects the matching legacy preset |
| `DAL_BUILD_DIR`          | Override the build-tree path                                     |
| `DAL_INSTALL_DIR`        | Override the staging prefix (see the deletion warning above)     |
| `NUM_CORES`              | Override parallel build jobs                                     |
| `ADDITIONAL_CMAKE_FLAGS` | Append simple `-D...` cache overrides                            |
| `VERBOSE=1`              | Run CTest verbosely                                              |

For example, enable native AAD lifetime diagnostics:

```bash
ADDITIONAL_CMAKE_FLAGS="-DDAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS=ON" bash ./build_linux.sh
```

DAL uses its built-in native AAD implementation exclusively.

## CMake Profiles

The named development profiles make build intent explicit:

| Preset         | Contents                                                                           |
|----------------|------------------------------------------------------------------------------------|
| `core-dev`     | Core/public C++, tests, and examples; no Python or benchmarks                      |
| `full-dev`     | Core development plus Python and benchmarks                                        |
| `distribution` | Portable release libraries and install packages; no tests, examples, or benchmarks |

Configure, build, test, and install the core profile with:

```bash
cmake --preset core-dev
cmake --build build/core-dev --parallel
ctest --test-dir build/core-dev --output-on-failure
cmake --install build/core-dev
```

The install prefix is `build/stage/<preset>`. The legacy `Release-linux`,
`Debug-linux`, `Release-windows`, and `Debug-windows` presets remain available.

Release optimization is target-scoped. Builds are portable by default;
machine-specific CPU instructions are opt-in:

```bash
cmake --preset core-dev -DDAL_ENABLE_NATIVE_ARCH=ON
```

Do not enable `DAL_ENABLE_NATIVE_ARCH` for artifacts that will run on machines
with an unknown CPU baseline. Enabling it is worthwhile for local builds and
benchmark runs: it allows instructions supported by the build CPU, including
AVX2/FMA on capable x86 CPUs, in the library's numeric kernels. The shared
reductions use SSE2 in portable x86-64 builds and a scalar fallback on other
architectures. The Krylov solver's AVX2 certified-dot path requires AVX2 support
in the build configuration.

### Common CMake options

| Option                                | Base default | Description                                                                           |
|---------------------------------------|--------------|---------------------------------------------------------------------------------------|
| `DAL_BUILD_PUBLIC`                    | `ON`         | Build the public convenience facade                                                   |
| `DAL_BUILD_PYTHON`                    | `OFF`        | Build the pybind11 module                                                             |
| `DAL_PYTHON_BUILD_TESTS`              | `ON`         | Build Python binding tests when Python is enabled                                     |
| `DAL_PYTHON_BUILD_WHEEL`              | `OFF`        | Unused cache option. Use the [wheel scripts](#python-bindings) to build a wheel       |
| `DAL_BUILD_EXCEL`                     | `OFF`        | Build the Windows Excel add-in                                                        |
| `DAL_BUILD_EXCEL_PORTABLE_TESTS`      | `ON`         | Include portable Excel binding tests on non-Windows hosts                             |
| `DAL_EXCEL_BUILD_TESTS`               | `ON`         | Enable Excel component tests; portable tests also require Google Test                 |
| `DAL_CPP_BUILD_TESTS`                 | `ON`         | Build core tests                                                                      |
| `DAL_PUBLIC_BUILD_TESTS`              | `ON`         | Build public-facade tests                                                             |
| `DAL_CPP_BUILD_EXAMPLES`              | `ON`         | Build core C++ examples independently of the public facade                            |
| `DAL_PUBLIC_BUILD_EXAMPLES`           | `ON`         | Build separate public-facade examples; see initial default below                      |
| `DAL_CPP_BUILD_BENCHMARKS`            | `OFF`        | Build benchmarks                                                                      |
| `DAL_PUBLIC_BUILD_BENCHMARKS`         | `OFF`        | Build separate public projection benchmarks; requires the facade                      |
| `DAL_CPP_BUILD_NATIVE_COMPARISONS`    | `OFF`        | Build native third-party comparison workers; requires benchmarks and QuantLib         |
| `DAL_ENABLE_NATIVE_ARCH`              | `OFF`        | Tune Release code for the build machine                                               |
| `DAL_ENABLE_SANITIZERS`               | `""`         | Semicolon-separated sanitizer list for all targets (GCC/Clang only)                   |
| `DAL_USE_EIGEN`                       | `ON`         | Use Eigen for dense matrix products; `OFF` selects the built-in kernel                |
| `DAL_ENABLE_AAD_JIT`                  | `ON`         | Enable native JIT kernels on Linux and Windows x86-64 with runtime AVX2 detection     |
| `DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS` | `OFF`        | Check native active-number ownership, recording epochs and reused slots               |
| `DAL_ENABLE_AAD_PROFILING`            | `OFF`        | Enable explicit native request, task, phase and storage profiling                     |
| `MSVC_RUNTIME`                        | `dynamic`    | MSVC-only C++ runtime: `static` for `/MT` (`/MTd` in Debug), otherwise `/MD` (`/MDd`) |

`DAL_CPP_BUILD_BENCHMARKS` defaults to `ON` without a preset. The `base` preset
sets it to `OFF` and `full-dev` turns it back on. Pass
`-DDAL_CPP_BUILD_BENCHMARKS=OFF` for minimal standalone core builds.

`DAL_CPP_BUILD_NATIVE_COMPARISONS=ON` additionally requires
`DAL_CPP_BUILD_BENCHMARKS=ON` and the QuantLib 1.43 CMake package (exact
version). Set `QuantLib_DIR` to the directory containing `QuantLibConfig.cmake`
and satisfy QuantLib's own Boost dependency. Ordinary DAL builds and
benchmarks leave this option `OFF`.

On first configuration, `DAL_PUBLIC_BUILD_EXAMPLES` defaults to the current
`DAL_CPP_BUILD_EXAMPLES` value when available, or `OFF` in a standalone public
build. It is then an independent cache option. Disable both example options
explicitly when reconfiguring an existing build without examples.

`DAL_PUBLIC_BUILD_BENCHMARKS=ON` enables `valuation_perf` and
`compounded_ois_audit_perf`, which link `DAL::public` independently of core
benchmark targets. See the [public projection benchmark contracts](../dal-public/benchmarks/README.md).

### Native AAD configuration

DAL prefers [JIT](methodology/aad/engines.md) for AAD. Set `DAL_AAD_ENGINE=AADET`
before starting a process to use AADET. Builds with `DAL_ENABLE_AAD_JIT=OFF`
and machines without the required instruction set use AADET automatically.

On Linux, a shared DAL core owns one default native AAD tape per thread. Link each
extension to the same `DAL::cpp` target so that inline arithmetic and calls
into the library use the same recording. The target propagates
`DAL_AAD_SHARED_TLS` to consumers, including installed ones. If you compile
outside CMake, define this macro for every consumer of the Linux shared core
and leave it undefined for static builds and other platforms.

`DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS=ON` enables native active-number lifetime
checks and changes diagnostic number/node layouts. Its compile definition is propagated to linked
and installed consumers through the exported targets; do not combine headers
or libraries built with different settings. See
[AAD lifetime diagnostics](methodology/aad/lifetime-diagnostics.md#native-active-number-lifetime-diagnostics).

`DAL_ENABLE_AAD_PROFILING=ON` enables explicit request and task collectors, phase
timing, tape snapshots, and selected array-memory measurements. It is independent
of lifetime diagnostics and preserves the native number/node/tape layouts.
Its compile definition also propagates through exported targets; headers and
libraries must use matching settings. The installed core package exposes the
setting as `DAL_CPP_AAD_PROFILING`. Measurement starts only inside an explicit
`AAD::ProfilingScope_`; ordinary requests do not scan tape or array storage.
See [native production profiling](methodology/aad/profiling.md#native-production-profiling)
for timing relationships, memory coverage, and the benchmark CLI.

For a separate profiling build with the production benchmark:

```bash
cmake --preset=Release-linux -S . -B build/Release-aad-profiling \
  -DDAL_ENABLE_AAD_PROFILING=ON -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build build/Release-aad-profiling --parallel
```

DAL uses native AAD for valuation. The optional [XAD comparison](../dal-cpp/benchmarks/tape_perf/README.md)
links XAD only into `tape_perf`. Configurations that enable
`DAL_USE_XAD_AAD`, `DAL_USE_CODIPACK_AAD` or `DAL_USE_ADEPT_AAD` fail with a
migration error; old `OFF` values remain harmless. Remove those settings and
configure a fresh native build tree. Rebuild both DAL and its consumers instead
of combining previous external-backend binaries with native headers.

For a separate native diagnostic build:

```bash
cmake --preset=Release-linux -S . -B build/Release-aad-diagnostics \
  -DDAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS=ON
cmake --build build/Release-aad-diagnostics --parallel
ctest --test-dir build/Release-aad-diagnostics --output-on-failure
```

Native recording uses thread-local storage: each operating
system thread owns its tape, and that
storage is destroyed when the thread exits. This lifecycle does not depend on
the Python GIL. A `Number_`, `Tape_`, or tape position remains thread-affine;
create, record, propagate, and clear it on the same thread instead of moving it
to another thread.

### Optional Excel targets

The default non-Windows core workflow also builds and registers
`dal_excel_portable_tests` when Google Test is available. These tests exercise
binding functions, repository handles, and spill contracts without Microsoft
Excel and require the public facade. Set `DAL_BUILD_EXCEL_PORTABLE_TESTS=OFF`
to omit this component;
`DAL_BUILD_EXCEL=OFF` alone does not disable the portable tests.

On non-Windows hosts, `DAL_EXCEL_BUILD_TESTS=OFF`, or an unavailable
`GTest::gtest_main` after Google Test discovery, skips all Excel targets before
resolving the public library. A core build with `DAL_BUILD_PUBLIC=OFF` can
therefore keep the default portable entry enabled when Excel tests are disabled.
When portable tests are enabled and Google Test supplies that target, a missing
public target is a configuration error.

On Windows, enabling the Excel component builds the XLL and requires the public
facade even with `DAL_EXCEL_BUILD_TESTS=OFF`.

## Windows C++ and Excel

From an x64 Visual Studio 2022 or 2026 developer shell with Ninja available:

```powershell
cmake --preset Release-windows
cmake --build build/Release-windows --parallel
ctest --test-dir build/Release-windows --output-on-failure --parallel 4 -LE "benchmark|examples|slow_qualification"
cmake --install build/Release-windows
```

`Release-windows` enables the Excel add-in. Use `Debug-windows` for a Debug
configuration. The staged prefix is `build/stage/Release-windows` or
`build/stage/Debug-windows`.

> [!WARNING]
> Even with `--configure-only`, `build_windows.bat` recursively deletes `bin`,
> `lib` and `dal-cpp\externals\machinist\build` under `DAL_DIR` (the current
> directory by default). Check `DAL_DIR` before running the script. Use the
> CMake commands above if you need to keep these directories.

Run `build_windows.bat` from the repository root to regenerate sources, build,
install, and run tests. The script uses the active x64 developer shell's
toolchain. From a regular terminal, it selects the latest stable installation
with C++ build tools and falls back to Insiders if needed. Use a fresh CMake
build directory when switching toolchains. Set `CMAKE_BUILD_PARALLEL_LEVEL`
to limit concurrent jobs if Debug linking runs out of memory.

The script runs four CTest jobs by default. Set `CTEST_PARALLEL_LEVEL` to
override that limit. Run `build_windows.bat --full-tests` to include examples
and long-running qualification cases, including the 10-million-path simulations
and the fine-grid PDE risk cases.

Use Release to run the heap-allocation probes for schedules, script evaluation,
and allocation-failure recovery. These probes skip when MSVC checked iterators
are enabled because their bookkeeping adds allocations inside the STL.

Both Windows presets set `MSVC_RUNTIME=static`, so every workspace target
links the static C++ runtime (`/MT`, or `/MTd` in Debug). `MSVC_RUNTIME` is a
workspace-level cache variable in the top-level `CMakeLists.txt`; it applies
only under MSVC, defaults to `dynamic` (`/MD`, or `/MDd` in Debug), and any
value other than `static` selects the dynamic runtime. The installed package
republishes the linked runtime as `DAL_CPP_MSVC_RUNTIME_LIBRARY` — see
[Installed CMake Packages](#installed-cmake-packages).

MSVC Debug tests link the Excel bindings into the test executable so all
C++ allocations use one static debug CRT. Release tests exercise the exports
through the loaded XLL.

## Installed CMake Packages

A staged install contains headers, libraries, and relocatable package metadata
for both targets:

```text
include/
lib/
lib/cmake/dal-cpp/
lib/cmake/dal-public/
bin/                         # installed runtime/example targets when enabled
```

License notices are installed under `share/licenses/dal/` as `DAL.txt` and `Xbyak.txt`.

An out-of-tree consumer can use:

```cmake
find_package(dal-public 1.0 CONFIG REQUIRED)

add_executable(my_pricer main.cpp)
dal_cpp_apply_msvc_runtime(my_pricer)
target_link_libraries(my_pricer PRIVATE DAL::public)
```

The public package resolves `dal-cpp` transitively, including the runtime helper.
The core package publishes its runtime ABI as
`DAL_CPP_MSVC_RUNTIME_LIBRARY`. Call `dal_cpp_apply_msvc_runtime` for each
consumer target that links the installed static libraries. The helper applies
the matching configuration-aware `/MT`/`/MTd` or `/MD`/`/MDd` selection under
MSVC and is a no-op on other toolchains.

Point CMake at the staged prefix:

```bash
cmake -S /path/to/consumer -B /path/to/consumer/build \
  "-DCMAKE_PREFIX_PATH=/path/to/Derivatives-Algorithms-Lib/build/stage/<platform-preset>"
cmake --build /path/to/consumer/build
```

Replace `<platform-preset>` with the preset that produced the install, such as
`Release-linux` or `Release-windows`.

The repository's consumer smoke test is under `tests/installed-consumer/`. Run it
against an installed prefix with a separate build directory:

```bash
cmake \
  -DDAL_INSTALL_PREFIX="$PWD/build/stage/core-dev" \
  -DDAL_CONSUMER_BINARY_DIR="$PWD/build/installed-consumer-smoke" \
  -DDAL_BUILD_CONFIG=Release \
  -P tests/installed-consumer/run.cmake
```

For a generator that must be selected explicitly, add
`-DDAL_GENERATOR=Ninja` (or the required local generator).

### Installed OIS consumers

The OIS consumers can check a core SDK before the public package is installed.
From the repository root, use fresh build/install directories:

```bash
cmake -S dal-cpp -B build/ois-core-sdk -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_INSTALL_PREFIX=$PWD/build/stage/ois-sdk" \
  -DDAL_CPP_BUILD_TESTS=OFF -DDAL_CPP_BUILD_EXAMPLES=OFF -DDAL_CPP_BUILD_BENCHMARKS=OFF
cmake --build build/ois-core-sdk --parallel
cmake --install build/ois-core-sdk
cmake -S tests/installed-consumer -B build/ois-core-consumer \
  "-DCMAKE_PREFIX_PATH=$PWD/build/stage/ois-sdk" -DDAL_CONSUMER_CORE_ONLY=ON
cmake --build build/ois-core-consumer --parallel
ctest --test-dir build/ois-core-consumer -R '^dal_installed_core_ois$' --output-on-failure
```

`DAL_CONSUMER_CORE_ONLY=ON` discovers only `dal-cpp` and builds
`dal_installed_core_ois` with core headers and `DAL::cpp`. It does not require
or link `DAL::public`. Install a matching facade into that prefix separately:

```bash
cmake -S dal-public -B build/ois-public-sdk -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_PREFIX_PATH=$PWD/build/stage/ois-sdk" \
  "-DCMAKE_INSTALL_PREFIX=$PWD/build/stage/ois-sdk" \
  -DDAL_PUBLIC_BUILD_TESTS=OFF -DDAL_PUBLIC_BUILD_EXAMPLES=OFF
cmake --build build/ois-public-sdk --parallel
cmake --install build/ois-public-sdk
cmake -S tests/installed-consumer -B build/ois-sdk-consumer \
  "-DCMAKE_PREFIX_PATH=$PWD/build/stage/ois-sdk"
cmake --build build/ois-sdk-consumer --target dal_installed_core_ois dal_installed_public_ois --parallel
ctest --test-dir build/ois-sdk-consumer -R '^dal_installed_(core|public)_ois$' --output-on-failure
```

The public consumer includes facade headers and links `DAL::public`, which
resolves its matching core dependency. Both consumers check four modes, `/2`
archive identity, EXACT calibration, full/PV-only risk, fixed-contract complete
quote recalibration, signed DV01 and owning rejection after input destruction.
They apply the exported MSVC runtime helper. Multi-configuration builds need
`--config Release` on build/install and `-C Release` on CTest.

Rebuild the core, facade, consumers, Python module and XLL together when shared
OIS record layouts change. Source/default and archive compatibility do not
promise compatibility with old binary layouts. Keep installed headers, libraries,
compiler/runtime and AAD options matched, and ensure runtime library search
resolves this SDK rather than another DAL install. These consumer commands
exercise native C++ interfaces, not Microsoft Office.

### Standalone Public Facade and Test Dependencies

`dal-public` can build separately against an installed `DAL::cpp`. The installed
core and the public sources must be from compatible revisions and use matching
compiler/runtime settings. The public facade exposes core types and does not
isolate their ABI.

Building the library always requires RapidJSON. [CMake](../dal-public/CMakeLists.txt)
searches for `rapidjson/document.h` using `dal-cpp/externals/rapidjson/include`
as a hint. If needed, set `DAL_PUBLIC_RAPIDJSON_INCLUDE_DIR` to the directory
containing that header path. This include directory is private to the library.

**Library only (`DAL_PUBLIC_BUILD_TESTS=OFF`).** A copy of `dal-public/`
with its original directory name is sufficient alongside the installed core
and RapidJSON headers. Run from its parent directory, replacing the two
dependency paths with local paths. This skips Google Test, the separate
test RapidJSON lookup, shared test fixtures and repository test scripts.

```bash
cmake -S dal-public -B build/public-library -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_PREFIX_PATH=/path/to/core/install" \
  "-DDAL_PUBLIC_RAPIDJSON_INCLUDE_DIR=/path/to/rapidjson/include" \
  -DDAL_PUBLIC_BUILD_TESTS=OFF -DDAL_PUBLIC_BUILD_EXAMPLES=OFF \
  -DDAL_PUBLIC_BUILD_BENCHMARKS=OFF
cmake --build build/public-library --parallel
```

**With tests (`DAL_PUBLIC_BUILD_TESTS=ON`, the default).** Run from the
root of a full checkout with submodules initialized, the matching core staged
under `build/stage/core-dev` and a compatible Google Test package installed.
Replace the Google Test prefix with its local installation path.

```bash
cmake -S dal-public -B build/public-standalone -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_PREFIX_PATH=$PWD/build/stage/core-dev;/path/to/gtest/install" \
  -DDAL_PUBLIC_BUILD_TESTS=ON
cmake --build build/public-standalone --parallel
ctest --test-dir build/public-standalone --output-on-failure
```

The standalone tests require `GTest::gtest_main` and the four inputs below.
The tests look up RapidJSON separately. For a custom RapidJSON location,
point both `DAL_PUBLIC_TEST_RAPIDJSON_INCLUDE_DIR` and
`DAL_PUBLIC_RAPIDJSON_INCLUDE_DIR` at the same directory.

| CMake variable                              | Required content                                           | Full-checkout hint                    |
|---------------------------------------------|------------------------------------------------------------|---------------------------------------|
| `DAL_PUBLIC_TEST_RAPIDJSON_INCLUDE_DIR`     | `rapidjson/document.h`                                     | `dal-cpp/externals/rapidjson/include` |
| `DAL_PUBLIC_TEST_FIXTURE_DIR`               | `jointxccyquoteriskfixtures.hpp` and its companion headers | `dal-cpp/tests/curve`                 |
| `DAL_PUBLIC_TEST_QUOTE_RISK_FIXTURE_SOURCE` | `quoteriskbenchfixtures.cpp`                               | `dal-cpp/benchmarks/rate_risk_perf`   |
| `DAL_PUBLIC_TEST_SUPPORT_DIR`               | `script_test_observers.hpp`                                | `dal-cpp/test-support`                |

For `DAL_PUBLIC_TEST_QUOTE_RISK_FIXTURE_SOURCE`, supply the full path to the
source file. The other three variables take directories. Even with all four
set, a copy of `dal-public/` alone cannot run the suite. The
[basket test](../dal-public/tests/test_xccy_monte_carlo_basket.cpp) includes
[`dal-cpp/tests/script/xccymcbasketfixture.hpp`](../dal-cpp/tests/script/xccymcbasketfixture.hpp)
by relative path, and CTest runs [`tests/binding-boundary/run.cmake`](../tests/binding-boundary/run.cmake)
from the same checkout.

In a workspace build, `DAL_CPP_BUILD_EXAMPLES=ON` builds the core C++ examples
under `dal-cpp/examples/` using core APIs and `DAL::cpp`. They also build with
`DAL_BUILD_PUBLIC=OFF`. The [core catalog](../dal-cpp/examples/README.md) lists the
four categories and their build targets; installed programs remain in `bin/`.
`DAL_PUBLIC_BUILD_EXAMPLES=ON` separately enables
facade examples under `dal-public/examples/` when that component is built.
The `dal_script_settings_example` and
`dal_hybrid_script_example` targets register `ScriptSettingsExample` and
`HybridScriptExample` under the `examples` label independently of public
tests. Public tests register the legacy/typed-signature consumer
`ScriptApiConsumer`. After a normal core profile build, run these programs with:

```bash
ctest --test-dir build/core-dev \
  -R '^(ScriptApiConsumer|ScriptSettingsExample|HybridScriptExample)$' --output-on-failure
```

## Python Bindings

To build and test Python as part of the workspace:

```bash
bash ./build_linux.sh --python 3.9
```

For an editable package in a chosen environment, first build the C++ staging
prefix, then install `dal-python` against that prefix:

```bash
bash ./build_linux.sh
cd dal-python
uv venv --python ">=3.9,<3.15"
source .venv/bin/activate
uv pip install -e ".[test]" "--config-settings=cmake.define.DAL_INSTALL_PREFIX=/absolute/path/to/Derivatives-Algorithms-Lib/build/stage/<platform-preset>"
python -m pytest tests -v
```

Replace `<platform-preset>` with `Release-linux` for the Linux workflow above
or the matching Windows preset when building under MSVC. On Windows, activate
with `.venv\Scripts\activate`. See the
[Python component guide](../dal-python/README.md)
for the exposed API and package layout.

All package helpers use the same exact-selector contract. From `dal-python/`,
the POSIX commands are:

```bash
./build_sdist.sh --python 3.9
./build_wheel.sh --python 3.9
./run_tests.sh --python 3.9
```

The Windows PowerShell commands are:

```powershell
.\build_wheel.ps1 -Python 3.9
.\run_tests.ps1 -Python 3.9
```

The test wrappers remove their selector and forward the remaining pytest
arguments in order. Existing environments are inspected before dependency
installation; a different minor, an unsupported version, or a non-CPython
interpreter fails without mutating that environment.

Official releases remain CPython-specific, wheel-only builds for Linux x86-64
(`manylinux_2_28_x86_64`), Windows AMD64 (`win_amd64`), macOS 14+ Intel and Apple Silicon.
An annotated release tag on the current `master` commit builds CPython 3.9-3.14
on all four targets (24 wheels), with tags from `cp39-cp39` through `cp314-cp314`. Each built wheel
runs the installed-wheel Python unit suite before publication. Pull requests and
manual dispatches do not run the release workflow. The separate Python wheel CI
builds and tests `cp39-cp39` and `cp314-cp314` on all four targets (eight wheels)
for path-matched pull requests. Linux filenames always
include the 2.28 platform component and may also carry unique compatible
PEP 600 x86-64 components for older glibc baselines. Linux ARM,
musllinux, PyPy, free-threaded CPython, and sdist publication are outside this
release matrix.

## Verification

The [Linux script](#linux-workspace-build) excludes benchmarks and examples.
To run all registered tests after a manual `core-dev` build, use

```bash
ctest --test-dir build/core-dev --output-on-failure
```

Run a focused Google Test from the build tree:

```bash
build/core-dev/dal-cpp/dal_cpp_tests --gtest_filter=CalibrationTest.*
build/core-dev/dal-public/dal_public_tests --gtest_filter=PublicApiTest.*
```

For Python bindings built in the workspace with tests enabled, use the
configured interpreter and build-tree package through CTest.

```bash
ctest --test-dir build/Release-linux -R '^dal_python_pytest$' --no-tests=error --output-on-failure
```

For an installed package, activate its environment and run

```bash
(cd dal-python && python -m pytest tests -v)
```

## Code Generation

Machinist markup changes require both core and Excel generated output:

```bash
bash ./build_linux.sh --generate
```

For a configured build tree, the equivalent targets are:

```bash
cmake --build build/core-dev --target dal_generate
cmake --build build/core-dev --target dal_check_generated
```

`dal_generate` updates `dal-cpp/dal/auto/` and `dal-excel/auto/` from
`dal-cpp/config/dal.ifc` and `dal-cpp/config/dal.mgl`. Commit generated changes
with the markup that produced them. `dal_check_generated` reruns generation and
fails for either tracked diffs or new untracked files in those generated trees.

## Troubleshooting

### Missing submodule content

```bash
git submodule update --init --recursive
```

### Python cannot find DAL

Confirm that the editable install used an absolute staged
`DAL_INSTALL_PREFIX`, then check:

```bash
python -c "import dal; print(dal.__version__)"
```

### A clean Debug build appears optimized

Use a Debug preset or `BUILD_TYPE=Debug`. Release-only optimization is selected
with configuration expressions; `DAL_ENABLE_NATIVE_ARCH` controls only optional
CPU-specific tuning.

## Next Steps

- Read the [architecture guide](architecture.md).
- Choose an entry point in the [documentation index](README.md): C++, Python,
  or Excel.
- Follow [CONTRIBUTING.md](../CONTRIBUTING.md) for development workflow.
