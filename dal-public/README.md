# DAL Public C++ Facade

`dal-public` builds `DAL::public`, a convenience facade over `DAL::cpp` for
scripted products, model construction, Monte Carlo valuation, random generation,
curve construction/calibration, and host repository helpers.

## Compatibility Contract

The facade is developer-facing but not ABI-isolated. Its headers expose core DAL
handles, curves, models, diagnostics, and value types, and installed includes
retain the current `<dal-public/src/...>` spelling. Consumers should build against
matching `DAL::cpp` and `DAL::public` packages.

The installed packages support normal CMake consumption:

```cmake
find_package(dal-public 1.0 CONFIG REQUIRED)
add_executable(my_pricer main.cpp)
dal_cpp_apply_msvc_runtime(my_pricer)
target_link_libraries(my_pricer PRIVATE DAL::public)
```

`dal-publicConfig.cmake` resolves `DAL::cpp` as a dependency. See the
[installation guide](../docs/installation.md#installed-cmake-packages) for staging
and out-of-tree consumer commands. On MSVC,
`dal_cpp_apply_msvc_runtime` applies the configuration-aware runtime ABI stored
in `DAL_CPP_MSVC_RUNTIME_LIBRARY`; it is a no-op on other toolchains.

## Surface

| Header family                                                                         | Purpose                                                        |
|---------------------------------------------------------------------------------------|----------------------------------------------------------------|
| `dal-public/src/global.hpp`                                                           | Runtime initialization and evaluation date                     |
| `dal-public/src/script.hpp`, `dal-public/src/models.hpp`, `dal-public/src/value.hpp`  | Script product, model, and Monte Carlo workflow                |
| `dal-public/src/random.hpp`                                                           | Pseudo-random and Sobol matrix fills                           |
| `dal-public/src/curveprotocol.hpp`, `dal-public/src/curveinstrument.hpp`              | Curve conventions and quoted instruments                       |
| `dal-public/src/curvedata.hpp`, `dal-public/src/curvespec.hpp`                        | Curve construction and single/staged calibration               |
| `dal-public/src/curvepricing.hpp`                                                     | Typed rate-cashflow pricing, node risk, and quote-space DV01   |
| `dal-public/src/calibrationinstrument.hpp`, `dal-public/src/scriptcurvequoterisk.hpp` | Same-source curve/OIS calibration, owning audit and quote DV01 |
| `dal-public/src/xccycalibration.hpp`                                                  | Cross-currency calibration                                     |
| `dal-public/src/xccymontecarlo.hpp`                                                   | Typed stochastic XCCY model, staged candidate and phased MC    |
| `dal-public/src/xccymontecarlobasket.hpp`                                             | Prepared XCCY baskets, covariance and owning partials          |
| `dal-public/src/earlyexercisepde.hpp`, `dal-public/src/earlyexercisepderisk.hpp`      | Owning Bermudan/American prices and fixed-plan repricing risk  |
| `dal-public/src/interp.hpp`                                                           | Linear interpolation helper                                    |
| `dal-public/src/repository.hpp`                                                       | Host-environment repository operations                         |

The [public API guide](../docs/public-api.md#c) lists the entry points and gives a
minimal valuation example.
The [basket calling recipe](../docs/methodology/script_calibration_contract.md#calling-prepared-xccy-mc-baskets)
covers C++, Python and Excel; the public `xccy_script_monte_carlo_basket` example
is enabled by `DAL_PUBLIC_BUILD_EXAMPLES`.

Script product and valuation settings expose named `FIX(index[,date])`
pricing in tree/compiled and price/AAD modes. `NewScriptProduct` keeps its
three-argument form and accepts a typed contract as a fourth argument;
`ValueByMonteCarlo` keeps its old three-to-eight-argument calls and adds a
required typed valuation argument with optional simulation settings.
Explicit dates avoid global date access, and non-null fixing snapshots are
authoritative even when empty. Product defaults identify legacy `SPOT()`;
model-sourced named fixings bind to their own model output by index name.
Correlated BS and hybrid models accept several configured future EQ indices;
BS accepts one. See the
[field/default contract](../docs/methodology/script_engine.md#public-c-settings)
and executable [core settings example in `dal-cpp/examples/products/script_settings/`](../dal-cpp/examples/products/script_settings/).

`DescribeScriptProduct` provides `dal.script-product/2` for ordinary event
scripts without reading market data or the global date. Physical stream
contracts use `dal.script-amc-product/1`.
`ExplainScriptValuation` provides valuation JSON /1
using default price preparation with history access but no workers; every
call prepares independently. `ExplainScriptSimulation` provides simulation
JSON /1 from a full double valuation on exercise products (plain products
skip the run) with per-exercise-event statistics.
Product archive v3 preserves the original contract, default index, and selected
regression features, and retains v1 and v2 readers. Legacy debug JSON /1 rejects
FIX, scalar EXERCISE and nonempty default indices with a Describe /2 migration hint. See
[archives and diagnostics](../docs/methodology/script_engine.md#product-archive-and-diagnostics).

`dal-public/src/curvespec.hpp` exposes generic joint multi-curve calibration
through `CalibrateJointMultiCurveBundle`.

Quote-space risk freezes calibration provenance for single-curve, generic joint
multi-curve, sequential same-currency multi-curve, joint XCCY or staged XCCY
basis fits. It verifies bound component fingerprints and aggregates portfolio
price-per-decimal quote sensitivities and DV01.
See the [quote-space DV01 contract](../docs/public-api.md#c-quote-space-dv01).

`dal-public/src/europeanpderisk.hpp` exposes the closed owning European PDE
price/rate/volatility/strike-risk request. It shares the full native financial
program with the example and reports detached per-step solve diagnostics.
See [the financial contract](../docs/methodology/aad/european-pde-risk.md#owning-financial-request).

## Examples

Facade examples live in `examples/` and link `DAL::public`. In the workspace,
enable both `DAL_BUILD_PUBLIC` and `DAL_PUBLIC_BUILD_EXAMPLES`. Each program
name below is its build target, CTest entry and installed executable name.
For the three names ending in `_public`, the linked source directory omits
that suffix.

| Program                                                                    | Shows                                                                          |
|----------------------------------------------------------------------------|--------------------------------------------------------------------------------|
| [aad_public_risk](examples/aad_public_risk/)                               | Owning weighted-risk results and reporting coordinates                         |
| [early_exercise_pde_risk_public](examples/early_exercise_pde_risk/)        | Bermudan/American risks and a PARTIAL result with per-row availability         |
| [market_iv_local_vol_public](examples/market_iv_local_vol/)                | Public market F/D model construction, valuation and inspection                 |
| [valuation_lab_public](examples/valuation_lab/)                            | Ten valuation scenarios with Python and Excel checks                           |
| [script_calibration](examples/script_calibration/)                         | Deposit calibration, fixed coupon pricing and explicit parameter rebinding     |
| [script_curve_quote_risk](examples/script_curve_quote_risk/)               | Explicit snapshot admission, fixed-contract Price/raw/DV01 and owning failures |
| [compounded_ois_script](examples/compounded_ois_script/)                   | Mixed historical/future OIS, explicit holiday, delayed payment and native AAD  |
| [compounded_ois_quote_risk](examples/compounded_ois_quote_risk/)           | Four observation modes, frozen audit schedule and fixed-contract quote DV01    |
| [interpolate_curve_script](examples/interpolate_curve_script/)             | Thirteen direct swap/FRA scripts fitted with three log-discount schemes        |
| [gsr_script_calibration](examples/gsr_script_calibration/)                 | Gaussian BondOption fit, same-path plain/AAD prices and native partials        |
| [xccy_script_calibration](examples/xccy_script_calibration/)               | Direct XCCY source cashflows fitted by the staged curve calibrator             |
| [xccy_script_monte_carlo](examples/xccy_script_monte_carlo/)               | Same-source stochastic XCCY fit, phased MC and a raw spot partial              |
| [xccy_script_monte_carlo_basket](examples/xccy_script_monte_carlo_basket/) | Prepared mixed-mapping basket, covariance, owning partials and JSON            |

The market F/D program uses the same fixture as the separate core
`dal_market_iv_local_vol_example`. The core PDE risk program builds as
`early_exercise_pde_risk`. The [valuation guide (中文)](../docs/valuation-examples.zh-CN.md)
shows how to run individual scenarios and compare them with Python and Excel.

From the repository root, build and run the deterministic curve examples:

```bash
cmake --preset core-dev -DDAL_BUILD_PUBLIC=ON -DDAL_PUBLIC_BUILD_EXAMPLES=ON
cmake --build build/core-dev --target script_calibration script_curve_quote_risk compounded_ois_script compounded_ois_quote_risk interpolate_curve_script xccy_script_calibration --parallel
ctest --test-dir build/core-dev -R '^(script_calibration|script_curve_quote_risk|compounded_ois_script|compounded_ois_quote_risk|interpolate_curve_script|xccy_script_calibration)$' --output-on-failure
```

For example, run the interpolation program directly at
`build/core-dev/dal-public/examples/interpolate_curve_script/interpolate_curve_script`;
installation places it in `bin/`. Multi-configuration generators add the
configuration directory, such as `Release`, to the build-tree run path.
These programs are CTest `examples` smoke tests. Their small stochastic
budgets demonstrate interfaces; they do not establish full numerical acceptance
or calibrated quote risk. See the [script calibration guide](../docs/methodology/script_calibration_contract.md)
for supported execution modes and statistical limits, and the
[native AAD guide](../docs/methodology/aad/examples.md#public-facade-and-owning-results) for the risk example.

`aad_public_risk` and `valuation_lab_public policy` also run a
[first-order comparison](../dal-cpp/examples/README.md#comparing-first-order-monte-carlo)
on the same product and model handles. Rows marked `core MC` time the core
simulation and identify the executed backend via `SimResults_::aad_`.
The facade's price map exposes PV and derivatives only. The programs
cross-check the core delta against the corresponding facade result.
The [core examples](../dal-cpp/examples/README.md) retain their locations and
depend only on `DAL::cpp`.

The [compounded OIS guide](../docs/ccy-curves/compounded-ois.md) gives the
explicit table and route recipe, four observation modes and full/PV-only
fixed-contract quote risk. `compounded_ois_script` shows legacy `/1` native
partials; `compounded_ois_quote_risk` separately shows signed quote DV01,
complete recalibration and owning rejection. Their axes and units differ.

## Build and Test

The standard core profile builds and tests this component:

```bash
cmake --preset core-dev
cmake --build build/core-dev --parallel
ctest --test-dir build/core-dev --output-on-failure
```

For a focused public-facade check:

```bash
build/core-dev/dal-public/dal_public_tests --gtest_filter=PublicApiTest.*
```

The repository also carries an installed-package consumer under
`tests/installed-consumer/`.
The [OIS SDK recipe](../docs/installation.md#installed-ois-consumers) first
checks `dal_installed_core_ois` with `DAL_CONSUMER_CORE_ONLY=ON` and no
facade SDK; after matching public installation it also checks
`dal_installed_public_ois`. Owning records do not isolate the ABI: rebuild
core, facade and bindings together against matching layouts/configuration.

Opt-in projection benchmarks use `DAL_PUBLIC_BUILD_BENCHMARKS=ON`.
`valuation_perf` measures history, script preparation and portfolio scenario
workflows. `compounded_ois_audit_perf` measures 22/26-column conversion and a
separate owning evaluation from frozen tables and existing source; initial
schedule/source construction is outside that timer. See
[timing and memory limits](benchmarks/README.md).

Public tests register `ScriptApiConsumer` for legacy and typed calls.
Core examples register `ScriptSettingsExample` independently.

### Standalone builds

Building the facade against a matching installed `DAL::cpp` always requires
RapidJSON. `DAL_PUBLIC_RAPIDJSON_INCLUDE_DIR` must point to the directory
containing `rapidjson/document.h`.

- **`DAL_PUBLIC_BUILD_TESTS=OFF`** — With those dependencies, you can build
  the library from a copy of `dal-public/` alone. Leave examples and benchmarks
  off. CMake skips Google Test, test fixtures and repository test scripts.
- **`DAL_PUBLIC_BUILD_TESTS=ON` (default)** — Use a full checkout and supply
  Google Test. The tests look up RapidJSON separately through
  `DAL_PUBLIC_TEST_RAPIDJSON_INCLUDE_DIR`, which can point to the same headers.
  They also use core curve and script fixtures, the quote-risk fixture source
  and script observer headers. Relative paths to the
  [basket fixture](../dal-cpp/tests/script/xccymcbasketfixture.hpp) and
  [boundary test](../tests/binding-boundary/run.cmake) require the repository layout.

See the [standalone commands and CMake variables](../docs/installation.md#standalone-public-facade-and-test-dependencies).

## Bindings

`dal-python` and `dal-excel` build on this facade. They may use core types needed
to bind the exposed signatures, so a public-facade change should be checked across
C++, Python, and Excel surfaces together.

Both bindings retain their legacy script signatures, and their old valuation
wrappers use default preparation through the public facade. Each binding also
projects the script settings and Describe/Explain diagnostics in its own form:
Python exposes keyword-only settings classes, `MonteCarlo_ValueWithSettings`,
`Product_Describe`, `ScriptValuation_Explain`, and `ScriptSimulation_Explain`;
Excel exposes immutable settings handles, `PRODUCT.NEWWITHSETTINGS`,
`MONTECARLO.VALUEWITHSETTINGS`, `PRODUCT.DESCRIBE`, `SCRIPTVALUATION.EXPLAIN`,
and `SCRIPTSIMULATION.EXPLAIN`.

DAL is distributed under the repository [MIT license](../LICENSE).
