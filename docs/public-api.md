# DAL C++ Public API Guide

The [market F/D example](../dal-public/examples/market_iv_local_vol/) runs
fit/grid → `NewMarketIvLocalVolModelData` → `ValueByMonteCarlo` with explicit
valuation dates, fit residuals, identities and forward/DF checks. Its build,
CTest and installed program name is `market_iv_local_vol_public`.

DAL exposes related workflows through C++, Python, and Excel. This guide
focuses on the C++ public facade and points to the dedicated [Python](python/README.md)
and [Excel](excel/README.md) chapters. It is not an exhaustive reference for
every core numerical type.

The [native AAD example catalog](methodology/aad/examples.md) maps operators, financial risk and
curvature to complete runnable programs. Numerical definitions live in methodology
chapters; Python types and worksheet cell contracts live in their language guides.

## API Layers

| Layer         | Intended use                                                                             | Compatibility contract                                                    |
|---------------|------------------------------------------------------------------------------------------|---------------------------------------------------------------------------|
| `DAL::cpp`    | Direct access to quantitative algorithms and core types                                  | Source-level core API; advanced consumers track core changes              |
| `DAL::public` | Construction, calibration, scripted valuation, random generation, and repository helpers | Convenience facade; exposes core types and does not promise ABI isolation |
| Python `dal`  | Python-friendly wrappers over the public facade                                          | Supported names are those exported by `_dal` and `dal/api.py`             |
| Excel XLL     | Worksheet functions and repository handles                                               | Supported worksheet names come from generated registrations               |

Installed C++ consumers should link imported targets instead of copying library
paths. See the [installation guide](installation.md#installed-cmake-packages).

## C++

For a same-source market-IV/Dupire model, include
`dal-public/src/marketivlocalvol.hpp`, call
`NewMarketIvLocalVolModelData(name, grid, settings)`, then pass an explicit
`Handle_<ModelData_>(model)` to `ValueByMonteCarlo`.
`InspectMarketIvLocalVolExecution(*product, *model, valuation, simulation)`
prepares without drawing paths and returns a separate report. See the
[model contract](models/local-volatility.md#owning-market-model-in-core-c)
for required settings, date/horizon checks, budgets and passive-only capabilities.

### CMake consumption

```cmake
find_package(dal-public 1.0 CONFIG REQUIRED)

add_executable(my_pricer main.cpp)
dal_cpp_apply_msvc_runtime(my_pricer)
target_link_libraries(my_pricer PRIVATE DAL::public)
```

`DAL::public` links `DAL::cpp` transitively. Link `DAL::cpp` directly when using
only core algorithms. The core package exports
`DAL_CPP_MSVC_RUNTIME_LIBRARY`; `dal_cpp_apply_msvc_runtime` applies that
configuration-aware ABI choice to a consumer target under MSVC and is a no-op
on other toolchains.

### Public facade headers

These headers provide the supported entry points. Installation also includes
implementation headers for transitive dependencies. Files named `*internal.hpp`
do not define a public calling contract.

| Header                                          | Main entry points                                                                                                                                  |
|-------------------------------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------|
| `<dal-public/src/global.hpp>`                   | `InitGlobalData`, `SetEvaluationDate`, `GetEvaluationDate`                                                                                         |
| `<dal-public/src/script.hpp>`                   | `NewScriptProduct`, `DescribeScriptProduct`, `DebugScriptProduct`, `DebugScriptProductJson`, `DebugScriptProductTree`                              |
| `<dal-public/src/models.hpp>`                   | `NewBSModelData`, `NewLocalVolSurfaceDataFromIVS`, `NewBSLocalVolModelData`                                                                        |
| `<dal-public/src/gsr.hpp>`                      | [Gaussian short-rate model](models/gaussian-short-rate.md) and `CalibrateGSRInstruments`                                                           |
| `<dal-public/src/marketivsurface.hpp>`          | Market implied-volatility surface types and `MarketIvSettings` field descriptors                                                                   |
| `<dal-public/src/marketivlocalvol.hpp>`         | Market local volatility and single-script or portfolio refit risk                                                                                  |
| `<dal-public/src/marketivearlyexercisepde.hpp>` | `EvaluateMarketIvEarlyExercisePde`, `EvaluateMarketIvEarlyExercisePdeQuoteRisk`, `EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk`              |
| `<dal-public/src/value.hpp>`                    | Monte Carlo value, named second-order selection, scalar/weighted/blocked risk, and script diagnostics                                              |
| `<dal-public/src/portfoliorisk.hpp>`            | Ordered portfolio axes and owning weighted/Jacobian results                                                                                        |
| `<dal-public/src/xvavaluation.hpp>`             | [Counterparty exposure, CSA, incremental xVA, AAD xVA risk, Bermudan AMC exposure, and multi-currency/FVA workflows](methodology/xva.md)           |
| `<dal-public/src/calibrationrisk.hpp>`          | Owning common calibration pullback and quote-risk results                                                                                          |
| `<dal-public/src/calibrationinstrument.hpp>`    | Calibration instrument construction, script contracts and fitting                                                                                  |
| `<dal-public/src/calibrationriskrequest.hpp>`   | `CalibrationRiskRequest_` and request validation                                                                                                   |
| `<dal-public/src/scriptcurvequoterisk.hpp>`     | [Same-source script curve quote risk](#same-source-script-curve-quote-risk)                                                                        |
| `<dal-public/src/dupirerisk.hpp>`               | Dupire calibration snapshots and risk                                                                                                              |
| `<dal-public/src/dupireriskrequest.hpp>`        | Sealed financial Dupire-to-quote risk requests and direct bindings                                                                                 |
| `<dal-public/src/dupirequotesecondorder.hpp>`   | Fixed-plan Dupire quote Vega, Volga and Hessian-vector products                                                                                    |
| `<dal-public/src/europeanpderisk.hpp>`          | `EuropeanPdeRiskRequest_`, `EvaluateEuropeanPdeRisk`                                                                                               |
| `<dal-public/src/earlyexercisepde.hpp>`         | `EarlyExercisePdeRequest_`, `EvaluateEarlyExercisePde`, owning prices and exercise diagnostics                                                     |
| `<dal-public/src/earlyexercisepderisk.hpp>`     | `EarlyExercisePdeRiskRequest_`, `EvaluateEarlyExercisePdeRisk`                                                                                     |
| `<dal-public/src/random.hpp>`                   | Pseudo/Sobol constructors and uniform/normal matrix fills                                                                                          |
| `<dal-public/src/curveprotocol.hpp>`            | Day-basis, tenor, collateral, rate-leg/index, currency-pair, FX-reset, and fixing-snapshot builders                                                |
| `<dal-public/src/curveinstrument.hpp>`          | Deposit, FRA, future, swap, OIS, basis-swap, and fixed/resettable/MTM cross-currency-swap builders                                                 |
| `<dal-public/src/curvedata.hpp>`                | Piecewise-linear-forward, zero-rate, and curve-block builders                                                                                      |
| `<dal-public/src/curvespec.hpp>`                | `CurveCalibrationSpecBuilder_`, `CalibrateSingleCurve`, `CalibrateMultiCurveBundle`                                                                |
| `<dal-public/src/xccycalibration.hpp>`          | Staged and joint XCCY spec builders, calibration, and joint-result accessors                                                                       |
| `<dal-public/src/xccymontecarlo.hpp>`           | [XCCY instrument valuation](methodology/script_calibration_contract.md#stochastic-xccy-model-and-phased-mc) by Monte Carlo or Gaussian integration |
| `<dal-public/src/xccymontecarlobasket.hpp>`     | [Prepared XCCY baskets](methodology/script_calibration_contract.md#calling-prepared-xccy-mc-baskets) and `PrepareXccyBasketMonteCarlo`             |
| `<dal-public/src/curvepricing.hpp>`             | Typed rate-cashflow planning, batch pricing, node sensitivity, and family registry                                                                 |
| `<dal-public/src/interp.hpp>`                   | Linear, smoothed-linear, cubic, and bilinear factories; batched evaluation                                                                         |
| `<dal-public/src/calendar.hpp>`                 | Business-day checks, stepping, adjustment, and counting                                                                                            |
| `<dal-public/src/storage.hpp>`                  | JSON serialization/deserialization and bag construction                                                                                            |
| `<dal-public/src/repository.hpp>`               | Repository store, fetch, find, erase, and size helpers                                                                                             |
| `<dal-public/src/types.hpp>`                    | Shared scalar, container, dictionary, and storable types                                                                                           |
| `<dal-public/src/host.hpp>`                     | Environment, row-reader, and host-conversion contracts                                                                                             |

The installed include path intentionally retains `dal-public/src/`. Python and
Excel adapters include DAL headers through this facade and link `DAL::public`;
the installed package supplies `dal_public_check_binding` for the CMake boundary
check. Native test instrumentation may access core internals from test sources.
The facade also uses core `Handle_`, `Date_`, curve, model, and diagnostics types
directly.

`calendar.hpp` exposes `IsBusinessDay`, `NextBusinessDay`, `PreviousBusinessDay`,
`AdjustBusinessDate`, and `CountBusinessDays`. Counting includes `begin` and
excludes `end`, returning zero when `end <= begin`.

`interp.hpp` exposes linear, smoothed-linear, and cubic one-dimensional factories,
a bilinear two-dimensional factory, and batched `Interp1Get` / `Interp2Get`
evaluation. Output-pointer overloads reuse caller storage. Cubic boundaries
default to third derivative zero on both ends; one supplied order or value
applies to both ends. Smoothing weights default to one per knot.
`Interp1NewLinearSmoothedAdjacent` uses the width of each adjacent interval.
`Interp1NewLinearSmoothed` preserves the legacy penalty and checks for
singular fits. See [smoothed linear fits](methodology/interpolation.md#smoothed-linear-fits).

`storage.hpp` exposes `WriteObjectJson`, length-aware `ReadObjectJson`, and
`NewBag`. `types.hpp` exposes shared value/container types, and `host.hpp` exposes
the environment, row-reader, and conversion contracts used by host adapters.
`repository.hpp` also provides explicit-environment `StoreRepository` /
`FetchRepository` and pattern-based `EraseRepositoryMatching`. Storing retains
earlier tags, including objects with the same type and name, preserving the
Excel adapter's current generated-default policy.

### Choosing a pricing method

See the [Python example](python/README.md#pricing-methods-and-ordered-shocks)
and [worksheet calls](excel/README.md#pricing-methods-and-ordered-shocks)
for pricing and ordered portfolio shocks.

`dal-public/src/pricingmethods.hpp` exposes `InspectPricingMethods` and
`ValueByPricingMethod`. Both take the same `PricingRequest_`. Inspection
returns candidates in preference order, each with a method, engine, maximum
risk order and a reason when unavailable. It does not run a solver or draw paths.

| Contract | Analytic | PDE | MonteCarlo |
|---|---|---|---|
| Single-date equity call or put | Black | Maturity-only rollback | BlackScholesMC |
| Multiple equity exercise dates | Unavailable | Bermudan rollback | LSMC |
| Physical `EXERCISE INTO` script | Unavailable | Unavailable | PhysicalAMC |

Equity requires a single-asset Black-Scholes model and increasing future
dates ending at maturity. Physical delivery requires standalone one- or
two-factor GSR with matching currency and evaluation date. Use the dedicated
script API when historical exercise decisions are needed.

```cpp
#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/pricingmethods.hpp>

Dal::InitGlobalData();
Dal::PricingRequest_ request;
request.evaluationDate_ = Dal::Date_(2026, 9, 28);
request.contract_ = Dal::EquityVanilla_{Dal::OptionType_("PUT"), 100.0,
                                      {Dal::Date_(2027, 9, 28), Dal::Date_(2028, 9, 28)}};
request.model_ = Dal::NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0);
request.riskOrder_ = 1;
const auto methods = Dal::InspectPricingMethods(request);
const auto value = Dal::ValueByPricingMethod(request);
```

Leave `method_` empty to use the first eligible candidate or set it to a
column name above to require that method. Invalid contracts, unavailable
requested methods and numerical failures raise an error. The result records
the selected method, engine, risk order, price and risks.

Order zero requests the price. Equity order one adds spot Delta and order
two adds Gamma. The Black path requires positive total volatility for risk.
Monte Carlo supports up to order one here. Exercise uses a frozen policy.
Physical delivery returns the script engine's named first derivatives.
Inspection covers structural compatibility. Fixing availability, solver
budgets and numerical stability are checked during valuation.

### Registering and replaying pricing engines

Include `<dal-public/src/pricingregistry.hpp>`. A caller can add a desk
pricer to the built-in methods and retain the selected engine for a market
move. The registry belongs to that caller. The direct pricing functions
keep their existing order.

```cpp
auto registry = Dal::MakePricingRegistry();
registry.Register({"desk", 40, inspectDesk, priceDesk});
const auto candidates = registry.Inspect(request);
const auto plan = registry.Select(request);
const auto base = plan.Value(request);
const auto moved = plan.Value(shiftedRequest);
```

The two callbacks take a const request. The inspector returns a
`PricingMethod_` with a nonempty reason to decline. The pricer returns a
`MethodValue_` with the advertised method and engine, requested risk order
and finite results. A thrown error stops selection or execution. Use
`registry.Value(request)` to select and execute in one call.

Higher priorities run first, with registration order breaking ties.
The built-in priorities are 30 for Analytic, 20 for PDE and 10 for MonteCarlo.
Registration IDs are unique. The registry checks `method_` and
`riskOrder_` when filtering candidates. A plan owns its callbacks and
checks eligibility again on replay. It rejects a change of risk order,
method or engine. Captured references must remain valid. A plan freezes
engine selection only. Model inputs and numerical settings come from each
request.

For another contract family, instantiate `PricingRegistry_<MyRequest_>`
with a request containing `String_ method_` and `int riskOrder_` alongside
the contract and market data. This starts with an empty registry. See the
[custom bond example](../dal-public/tests/test_pricing_registry.cpp).

### Capturing and replaying a valuation

Use `<dal-public/src/valuationsnapshot.hpp>` to keep the execution inputs
of an equity pricing request or a supported single-script Monte Carlo run.

```cpp
const auto snapshot = Dal::CaptureScriptValuation(product, model, paths, valuation, simulation);
const auto replay = Dal::ReplayValuation(snapshot.archive_, snapshot.fingerprint_);
const double difference = replay.at("PV") - snapshot.values_.at("PV");
```

Store the archive and its fingerprint together with the original
`values_` for comparison. Replay verifies the fingerprint before reading
the versioned JSON and returns freshly computed values. Only load trusted
DAL archives. The fingerprint detects accidental mismatch and does not
authenticate the source.

- `CaptureEquityValuation(request)` captures the actual built-in method
  and engine, contract, date, model, risk order, path count and PDE settings.
  Replay requires the same engine. The map has `PV` and the requested Greeks.
- `CaptureScriptValuation` captures the resolved date, product, model,
  observed historical fixings, today's fixing rule, exercise history,
  simulation settings and risk method. Replay uses explicit history even
  if the original valuation used global fixings. The map uses the same
  keys as `ValueByMonteCarlo`. Use this entry point for physical delivery.

Capture requires a model and contract supported by the DAL archive and
an execution record for script risk. Replay runs the solver or retrains
the policy from the stored inputs. Use the same DAL build, model conventions
and execution environment for numerical comparisons. The archive omits
executable code, custom registry callbacks and fitted regression coefficients.
See the [replay tests](../dal-public/tests/test_valuation_snapshot.cpp).

### Portfolio changes under market shocks

Use `dal-public/src/portfolioscenarios.hpp` with a `ScenarioPortfolio_`
containing single-currency IRS trades, European equity options or both.
The rate market supplies the common valuation time. Each option has its
own Black-Scholes model and reporting currency. Trade IDs must be unique.

```cpp
const Dal::Vector_<Dal::ScenarioShift_> shifts{
    Dal::SpotShift_{"put", 0.95, 0.0},
    Dal::LogDiscountShift_{"usd", Dal::Date_(2028, 9, 28), -0.001}};
const auto estimate = Dal::EstimatePortfolioChange(portfolio, shifts);
const auto full = Dal::RevaluePortfolio(portfolio, shifts);
```

Each call starts with the supplied market. Spot shifts multiply the target
option's current spot then add a cash amount. Curve shifts add to a dated,
non-anchor log discount factor on a standalone `DiscountLogDF_` component.
The curve key controls which IRS legs are affected. Cross-asset correlations,
curve recalibration and exercise-policy training are outside this interface.

`EstimatePortfolioChange` applies the base Delta and native IRS node
gradients to the net input moves. `RevaluePortfolio` prices the shifted
contracts in full. Both reports keep the base portfolio, ordered shifts,
before and after values, calculation mode and per-trade results. An invalid
shock rejects the request. A pricing failure or overflow when adding a trade
to its currency total leaves that trade's change absent and excludes the
affected currency's total. Other currencies remain
available without FX conversion.

### Revaluing market quotes

Use `dal-public/src/quotescenarios.hpp` when the inputs are market quotes.
For example, take an IRS that references `usd` and a Bermudan put named
`put`. Supply the original two-instrument `CurveCalibrationSpec_` in
instrument order. Leave `usd` out of the fixed curve components.

```cpp
Dal::QuoteScenarioPortfolio_ book;
book.positions_ = portfolio;
book.positions_.market_.curveComponents_.erase("usd");
book.curves_.push_back({"usd", usdSpec, {"2Y", "5Y"}});
const auto report = Dal::RevaluePortfolioWithRefit(
    book, {Dal::RateQuoteShift_{"usd", "2Y", 0.0001},
           Dal::SpotShift_{"put", 0.95, 0.0},
           Dal::VolatilityShift_{"put", 0.02}});
```

This adds one basis point to the two-year rate, cuts spot by 5% and adds
two volatility points to the put's Black-Scholes volatility. The curve
serves the IRS. The put keeps its own rate and dividend inputs. European
options use analytic pricing. Bermudans train a fresh LSMC policy when
their spot or volatility changes. Use `paths_` to set the simulation size.

Each curve accepts decimal rate shifts on deposit, FRA, IRS and OIS
quotes. For local volatility, supply a `ScenarioSurface_` with the original
Market IV fit request, Dupire grid request and model settings. Link each
`ScenarioScript_` to a surface ID. A `SurfaceQuoteShift_` moves the mid
and any bid and ask by the same amount in that quote's units. Local
volatility scripts retain the model's restriction on early exercise.
Supply historical fixings explicitly. An omitted snapshot becomes an
empty snapshot so replay cannot depend on global fixings.

The report records each step in order, including its unit and values
before and after the change. Each base curve and surface is built once.
Only a net change triggers another fit, shared by all users of that
component. Check `refittedCurves_`, `refittedSurfaces_` and
`retrainedTrades_` for the work performed on the shifted inputs. Invalid
targets and calibration failures reject the request. Trade failures
suppress the affected currency total. See the
[replay and direct repricing tests](../dal-public/tests/test_quote_scenarios.cpp).

### Explicit compounded OIS

The [calling guide](ccy-curves/compounded-ois.md) includes the executable facade
example, Python/Excel recipes and scoped resource measurement commands.

Include `<dal-public/src/calibrationinstrument.hpp>` and link `DAL::public`.
Pass an explicit `CompoundedOisScriptSpec_` and valuation to
`PrepareCompoundedOis`, construct the source with
`NewCompoundedOisScriptInstrument(tables)`, and call
`EvaluateCurveScriptInstrument(instrument, request)`. The request contains those
same frozen tables, native geometry, market, valuation and parameters. Defaults
are `Price,ParRate`, `AutoFast`, `None` derivatives and a `1e-6` FD step.

The default `/1` rule requires manual observations and no convention. Explicit
`ruleId_="dal.compounded-ois-cashflows/2"` requires a typed
`CompoundedOisObservationConvention_` and empty manual observations. None,
Lookback, ObservationShift and Lockout select one frozen mapping per contract;
the [mode contract](ccy-curves/compounded-ois.md#core-observation-schedule-preparation)
defines legal counts, business-day boundaries, weights and fixing policy.

The owning result retains measure units, native axes, source locations,
cashflows and observations. `CurveScriptEvaluationValue` rejects unrequested
measures; `CurveScriptEvaluationPartials` rejects absent partials.
`CurveScriptEvaluationTable` accepts `summary`, `measures`, `parameters`,
`cashflows`, `observations` and `observation_schedule`, preserving missing
amounts, discounts and rates as empty cells. The original `observations` table
retains its 15 columns. `CompoundedOisObservationScheduleTable(prepared)` returns
22 prepared columns; `observation_schedule` adds `source,rate,source_row,statement`
for 26 evaluated columns with the identical prefix. `row`, `coupon_row`,
`reused_from_row` and `statement` are zero-based; `source_row` is one-based.
See the [column contract](ccy-curves/compounded-ois.md#observation-conventions-and-audit-projections).

Partials are raw native derivatives. Verified `/1` and `/2` fixed contracts can
also use the separate [quote-risk snapshot](#same-source-script-curve-quote-risk)
after all fit and prospective PV tables are registered in `compoundedOis_`
before calibration. A new/rebound PV requires new evidenced preparation and
fit context. Price/raw/DV01 retain actual N and direction. Call
`ValueCompoundedOisParRateWithQuoteRisk(instrument, tables, snapshot, context, request)`
from `dal-public/src/scriptcurvequoterisk.hpp` for the decimal par rate and
signed bp/bp sensitivities. The optional request selects quote IDs in caller
order. Both operations require a fixed contract and a matching frozen context.
See the [registered Price and ParRate risk contract](ccy-curves/compounded-ois.md#registered-price-and-parrate-quote-risk).

Prepared tables and results own passive data; C++ references require their
owner to remain alive. Verified `/2` preparation archives do not persist fit
sessions or risk snapshots. Public headers expose core types: rebuild core,
facade and bindings together against matching versions/configurations rather
than mix old binaries with new layouts. See the
[table and route contract](methodology/script_calibration_contract.md#explicit-compounded-ois-table-preparation)
for explicit calendar, fixing, settlement and ON routing requirements.

### Same-source script curve quote risk

Include `<dal-public/src/calibrationinstrument.hpp>` for script contract/import
and fit builders, and `<dal-public/src/scriptcurvequoterisk.hpp>` for the owning
snapshot/result types and table projections. Link `DAL::public`.

From an existing `CalibrateCurveInstruments(spec)` result, call
`NewScriptCurveQuoteRiskSnapshot(fit, accuracy)` with explicit
`ScriptCurveQuoteRiskAccuracy_`. After `snapshot.RiskAvailable()`, call
`ValueCalibrationInstrumentWithQuoteRisk(instrument, snapshot, spec, request)`
on the same fixed bound contract. Check `result.Available()` before `PV()`,
`RawSensitivity()` or `DV01()`. The snapshot caches one checked factorization;
multiple deterministic PV calls reuse it without recalibration. Set
`accuracy.pvOnly_ = true` when only PV quote risk is needed: the snapshot skips
the full parameter-response matrix, `RiskAvailable()` remains the PV admission
check, and `ParameterQuoteMapping()` is unavailable.

The request defaults to all quotes and `Price`; `quoteIds_` selects exact,
case-sensitive IDs in output order while retaining original ordinals. Signed
raw values are price per decimal Rate/BasisSpread; `DV01=raw*1e-4` preserves
the contract's currency and notional. No coupon is rebound to the market quote.

`ScriptCurveQuoteRiskTable(value, table)` provides `Summary`, `QuoteAxis`,
`ObservationAxis`, `ParameterAxis`, `Diagnostics` and result-only `Sensitivity`.
Unavailable table metrics are empty; unavailable numeric getters throw.
Malformed required inputs throw owning `CalibrationError_`; valid requests
that fail identity, numerical or supported-scope admission return owning
unavailable results. Snapshot availability does not certify every PV.

See the [complete accuracy/ownership contract](methodology/script_calibration_contract.md#script-curve-quote-risk-snapshots)
and runnable [facade example](../dal-public/examples/script_curve_quote_risk/script_curve_quote_risk.cpp).
This entry admits only single-target, square full-rank EXACT deterministic
fits with fixed background curves. It leaves the old report, native provenance
and common `CalibrationPullback_` semantics intact.

### European PDE financial risk

`dal-public/src/europeanpderisk.hpp` exposes `EuropeanPdeRiskRequest_`,
`EuropeanPdeSettings_` and `EvaluateEuropeanPdeRisk`. One request owns the
rate/volatility/strike point and passive mesh/time/domain settings; one result
owns both option prices, their 2-by-3 Jacobian and actual solve diagnostics.
See [the complete financial program](methodology/aad/european-pde-risk.md#owning-financial-request)
for a minimal call, units, error policies and resource-budget scope.

### Bermudan and American PDE pricing

`<dal-public/src/earlyexercisepde.hpp>` re-exports the core request, settings,
market, carry and result types and `EvaluateEarlyExercisePde` in `Dal`.
Link `DAL::public` for this facade. Core-only callers use
`<dal/math/pde/earlyexercisepde.hpp>`, namespace `Dal::PDE` and `DAL::cpp`;
the [complete C++ example](methodology/pde/early-exercise.md#c-usage) keeps that
core dependency direction.

An `EarlyExercisePdeRequest_` copies its dated contract, constant-volatility BS
market, piecewise deterministic carry and settings into the owning result.
Inspect `IsSuccess()` before `Price()` or `Values()`: nonconverged rollback
retains diagnostics but makes both accessors throw. Invalid inputs and planned
budget rejection throw before a result is returned. Default `theta_=1` is
first order in time; explicit CN has separate monotonicity and resource limits.
`<dal-public/src/earlyexercisepderisk.hpp>` additionally re-exports
`EvaluateEarlyExercisePdeRisk` and its owning types into `Dal`, with fixed-plan
full-repricing Delta, finite-scale Gamma, Vega and native carry partials.
See the [core risk contract](methodology/pde/early-exercise.md#owning-core-risk-request)
for availability, units and cumulative budgets, and the
[public example](../dal-public/examples/early_exercise_pde_risk/early_exercise_pde_risk.cpp)
for full and PARTIAL results. Python and Excel project the same records.
Numerical qualification is limited to fixed
fixtures, bump scales and refinement levels.
For market local volatility, `<dal-public/src/marketivearlyexercisepde.hpp>`
exposes `MarketIvEarlyExercisePdeRequest_` and `EvaluateMarketIvEarlyExercisePde`.
Pass an existing certified Dupire result as the source of both volatility and
carry. The owning price result reports the original LCP residuals, exercise
regions, extrapolation and coefficient work. See the
[method and result contract](methodology/pde/early-exercise.md#market-local-volatility), and the
[Python](python/README.md#bermudan-and-american-pde-pricing) /
[Excel](excel/README.md#bermudan-and-american-pde-pricing) examples.
The same header exports `MarketIvEarlyExercisePdeQuoteRiskRequest_` and
`EvaluateMarketIvEarlyExercisePdeQuoteRisk` for two bump sizes per selected
quote. Supply the certified snapshot and Dupire grid request. See the
[quote-risk contract](methodology/pde/early-exercise.md#market-quote-risk)
for units, work budgets and side diagnostics.

`EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk` accepts a vector of
`MarketIvEarlyExercisePdeTrade_` records in place of the single contract.
It shares the refits and returns weighted quote risk alongside the
[per-trade results and timelines](methodology/pde/early-exercise.md#portfolio-market-quote-risk).

### Sobol normal-draw policy

Constructors and getters follow the shared [RNG input domains and exhaustion
contract](methodology/monte-carlo/sampling.md#rng-input-domains-and-exhaustion).

The public constructor is:

```cpp
Dal::NewSobolRSG(name, iPath, ndim = 1, precise = false, polish = false)
```

The two policy flags are independent and are forwarded unchanged. `polish`
controls whether the Acklam inverse-CDF result receives a Newton correction;
when polishing is enabled, `precise` selects the precise CDF instead of the fast
CDF for that correction. The default `false, false` path is Acklam-only, and the
precise-CDF correction requires `precise = true, polish = true`. Python
`dal.SobolRSG_New` and Excel `SOBOLRSG.NEW` use the same defaults and semantics.
See the [random methodology policy table](methodology/monte-carlo/sampling.md#normal-draw-inverse-cdf-modes)
for all four combinations.

### Scripted Monte Carlo

This minimal pattern is exercised by the public API tests:

```cpp
#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/value.hpp>

Dal::InitGlobalData();
Dal::SetEvaluationDate(Dal::Date_(2022, 9, 25));

const Dal::Vector_<Dal::Cell_> dates = {
    Dal::Cell_("STRIKE"),
    Dal::Cell_(Dal::Date_(2023, 9, 25)),
};
const Dal::Vector_<Dal::String_> events = {
    Dal::String_("100.0"),
    Dal::String_("call pays MAX(spot() - STRIKE, 0.0)"),
};

const auto product = Dal::NewScriptProduct(Dal::String_("call"), dates, events);
const auto model = Dal::NewBSModelData(Dal::String_("bs"), 100.0, 0.2, 0.05, 0.02);
const auto result = Dal::ValueByMonteCarlo(product, model, 1 << 16);
```

`ValueByMonteCarlo` requires non-null product/model handles, a supported model,
and a positive `int` path count. The original three-to-eight-argument
overload retains random-generator, Brownian-bridge, AAD, smoothing, and compiled
arguments and defaults. It forwards to the same preparation used by
`ValueByMonteCarlo(product, modelData, numPath, valuation, simulation)`.
The typed fourth argument is required; simulation settings are optional.
Write an explicit `ScriptValuationSettings_`, since a bare fourth-argument
`{}` is ambiguous. Results contain `PV` and, for AAD valuations, first derivatives
under `d_<name>`. Selecting `simulation.secondOrderInputs_` enables AAD and adds
one diagonal second derivative under `d2_<name>` per selected input.
Set `simulation.fullHessian_ = true` with a nonempty selection to include
both orders of each cross derivative, for example `d2[spot,vol]` and
`d2[vol,spot]`. See [selected Monte Carlo risk](methodology/aad/monte-carlo-second-order.md).

`NewScriptProduct(name, dates, events, contract)` accepts
`ScriptProductSettings_`; the three-argument form uses an empty default index.
`contract.defaultIndex_` gives legacy `SPOT()` an identity. The example above
uses `SPOT()`, the retained zero-argument compatibility form for model spot at
the event date; unbound future-only scripts need no change. The named form for
new scripts is unquoted `FIX(EQ[AAPL])` or `FIX(EQ[AAPL], 2026-09-11)`.
Historical EQ, FX, Libor and term-rate requests resolve at exact midnight, and a missing
required fixing is an error, never a model or placeholder fallback.
Model-sourced requests bind by index name: BS accepts one ordinary EQ,
correlated BS and hybrid models accept multiple configured equities, and GSR
rate components support compatible IR discount-factor, Libor, and swap indices.
A [Hybrid FX basket](models/hybrid-model.md#fx-and-foreign-equities) also
provides its configured FX pair in the specified direction.
A product default names legacy `SPOT()`; it does not supply model market data. The
per-form, per-date rules are in the
[SPOT/FIX boundary](methodology/script_engine.md#spot-compatibility-and-the-fix-boundary).

`valuation.evaluationDate_` is optional: when supplied it causes zero global
evaluation-date reads/writes; otherwise the entry captures the global date
once. `valuation.todayFixingPolicy_` defaults to
`TodayFixingPolicy_::Value_::MODEL`; `REQUIREHISTORICAL` requires today's
history instead. Earlier fixings always require history, later fixings use the
model, and a fixing after its event date fails. A null `valuation.fixings_`
captures required global history for this call. A non-null snapshot, including
an empty one, is authoritative and never falls back to global history.

`MonteCarloSettings_` defaults to Sobol, no bridge/AAD, `smooth_=0.01`, and
`compiled_=true`. Unset flags also select compiled evaluation; explicit `false`
selects tree-walk execution. Smoothing must be finite and strictly positive
in all modes. Tree/compiled selection preserves observation policies; AAD
rebuilds historical parameter state and uses fuzzy future comparisons. Full
field, validation, and numerical contracts are in
[public C++ settings](methodology/script_engine.md#public-c-settings).

Product construction copies the original table/settings without market access;
valuation copies settings and prepares afresh. Snapshot handles share immutable
data. Callers must prevent concurrent input mutation and fixing writes during
global capture, which is sequential rather than an atomic cross-series snapshot.
Native Value and Explain retain the valuation/mutation barrier, so public calls
serialize even with explicit dates. Global date setters wait for them; getters
remain available. The executable
[`dal-cpp/examples/products/script_settings/`](../dal-cpp/examples/products/script_settings/) checks historical
compiled-AAD `PV=160` and `d_SCALE=80` with an explicit date/snapshot and zero rates.

`DescribeScriptProduct(product)` returns `dal.script-amc-product/1` for physical
stream contracts, including candidate coupons and exercise dates.
For ordinary scripts, `dal.script-product/2` reports original and
canonical identities, all dated syntax, default/explicit fixing dates, and
source locations, with zero history, model, or global-date access. It has no
valuation-dependent phase and does not establish pricing readiness.
`ExplainScriptValuation(product, modelData, valuation=ScriptValuationSettings_())`
returns `dal.script-valuation/1` from default price preparation. It can read
history and initialize a model, but generates no paths and submits no workers.
It reports actual requests/uses, historical values, the model index, event-to-sample
and numeraire mappings. Every Explain and Value prepares independently; use
the same explicit date/snapshot to compare the same market.
`ExplainScriptSimulation(product, modelData, numPath, valuation=ScriptValuationSettings_(),
simulation=MonteCarloSettings_())` returns `dal.script-simulation/1`. It runs
double valuation for exercise products and rejects `simulation.enableAad_ = true`.
Plain products skip simulation and return an empty `exercise_events` array.
For scalar `EXERCISE`, the LSMC driver reports the fit for each exercise date.
Its `num_cond_true_paths` counts training paths that satisfy the exercise
condition and have positive exercise value. For physical `EXERCISE INTO`,
the cash-flow driver fits delivery value on every training path and reports that
full count. In both cases `exercise_rate` measures exercise on pricing paths.
See the [simulation diagnostic fields](methodology/script_engine.md#simulation-diagnostic-full-valuation-with-exercise-statistics).

Product archives write v3 with `default_index` and `regression_features`, and
retain the v1 and v2 readers. They preserve contract text/identity and exclude
runtime market data. There is no public v1 export or promise that old binaries
can read newer archives; build
consumers and bindings against matching headers/libraries.

The legacy text and width-aware tree dumps remain available.
`DebugScriptProductJson` retains `dal.script-product/1` and its date-based
phases, but rejects FIX or any nonempty default with `DebugSchemaUnsupported`
and a Describe /2 hint. See the
[archive and diagnostic contracts](methodology/script_engine.md#product-archive-and-diagnostics)
and [legacy dumps](methodology/script_engine.md#product-debug-outputs).

### Comparing frozen and retrained exercise risks

`AnalyzeExercisePolicy` in `<dal-public/src/exercisepolicyrisk.hpp>` runs
the same exercise script with hard pricing and both smooth AAD modes.
Provide an explicit evaluation date and any historical fixings. Omitted
fixings mean an empty history. The native
[retraining restrictions](methodology/aad/lsmc-policy-risk.md) apply,
including the one-factor GSR requirement for physical delivery.

```cpp
Dal::ExercisePolicyRequest_ analysis;
analysis.inputs_ = {bermudanPut, blackScholes};
analysis.paths_ = 8192;
analysis.valuation_.evaluationDate_ = today;
analysis.bumps_ = {{"model:0", 0.5}, {"model:1", 0.01}};
const auto report = Dal::AnalyzeExercisePolicy(analysis);
```

`hardPrice_` and `smoothPrice_` separate the effect of smoothing. Each
native input has a frozen partial derivative, an estimated change due
to retraining and their sum. The policy estimate uses
`lsmcPolicyBumpRelative_`. It can differ from the central difference
of the entire smoothed valuation, especially at changes in the selected
regression or exercise boundary.

Optional bumps specify absolute steps in native units. For the example,
the two axes are spot and volatility. Each shifted valuation trains a
fresh policy with the same path counts and seeds. The gradient and
symmetric Hessian follow bump order. This costs two extra valuations
per axis and four per distinct pair. Leave bumps empty for first-order
attribution alone. Both sides must be valid. For script constants or
other models supply `rebuild_`, a callback from the changed coordinate
IDs and their **absolute levels** to a product and model. It must preserve
the contract and all other inputs. The report checks the resulting
coordinate IDs, labels and values.

### Structured script risk

`ValueByMonteCarloWithRisk(product, modelData, paths, request = {}, valuation = {},
simulation = DefaultRiskMonteCarloSettings())` returns a passive structured result.
The default enables native AAD. Price-only execution requires
`enableAad_ = false` and empty `secondOrderInputs_`. It rejects a nonempty
first-order input selection.

```cpp
Dal::Script::RiskRequest_ request;
request.inputs_ = Dal::Vector_<Dal::String_>{"constant:0", "model:1"};
request.reportFactors_ = Dal::Vector_<>{0.5, 0.01};
const auto risk = Dal::ValueByMonteCarloWithRisk(product, model, 1 << 16, request);
const auto& raw = risk.Jacobian();       // one row, strike then volatility
const auto reported = risk.ReportedJacobian();
```

IDs select positions on the retained complete model/script axis; labels remain
display data. Omitted native inputs select all, explicit empty inputs preserve
a `(1, 0)` matrix and native smoothing, and unknown/repeated IDs fail before
preparation. The output ID is `payoff`. `LegacyValues()` returns `PV`, the
selected first derivatives and any independently selected second derivatives.
It uses the key formats of `ValueByMonteCarlo` and rejects display collisions.
Raw gradients are means and reporting factors apply only in the separate
reported getter. `Hessian()` is empty in diagonal mode. In full mode both axes
follow `SecondOrderNames()` independently of the first-order input selection.

`numericPayloadBudgetBytes_` bounds numeric values/raw-Jacobian storage;
metadata, worker/tape storage and getter copies are outside that budget.
Results retain actual execution/product/history snapshots and expose no tape
state. The [AAD methodology](methodology/aad/scalar-risk.md#structured-scalar-risk-results)
defines units, normalization and estimator provenance.

### Weighted script risk

`ValueByMonteCarloWithWeightedRisk` accepts the same product/model, valuation and
simulation settings as structured scalar risk, plus a `WeightedRiskRequest_`.
Native AAD is the default. Output IDs address indexed scalar slots: `payoff`
for the default receiver, `output:<ordinal>` for other slots. Query them with
`ScriptRiskOutputAxis` on an indexed product; labels are display data.

```cpp
Dal::Script::WeightedRiskRequest_ request;
request.selection_.outputs_ = Dal::Vector_<Dal::String_>{"output:0", "payoff"};
request.weights_ = Dal::Vector_<>{2.0, -1.0};
request.selection_.inputs_ = Dal::Vector_<Dal::String_>{"model:0"};
const auto risk = Dal::ValueByMonteCarloWithWeightedRisk(product, model, 1 << 16, request);
const double objectiveMean = risk.WeightedValue();
const auto& components = risk.ComponentMeans();
const auto& objectiveGradient = risk.Jacobian(); // one row, spot column
```

Weights are copied passive constants. Results own component means, ordered axes,
weights, the objective mean/gradient and actual execution provenance. Selecting
several outputs uses one forward evaluation and one suffix reverse per path.
The retained numeric payload is `sizeof(double) * (1 + inputs + 2 * outputs)`.
Vectors, exercise and fully expired products are not supported as weighted
outputs. See [weighted AAD methodology](methodology/aad/weighted-risk.md#weighted-script-risk-results)
for validation, normalization and the native-empty/price-only distinction.

### Budgeted script Jacobians

`ValueByMonteCarloWithJacobianRisk` accepts an owning ordered selection and
capacity limits. It returns selected scalar output means and the complete raw
Jacobian, preserving both axis orders:

```cpp
Dal::Script::JacobianRiskRequest_ request;
request.selection_.outputs_ = Dal::Vector_<Dal::String_>{"output:0", "payoff"};
request.selection_.inputs_ = Dal::Vector_<Dal::String_>{"model:0", "model:1"};
request.maxBlockWidth_ = 2;
request.scratchCapacityBudgetBytes_ = 8 * 1024 * 1024;
const auto risk = Dal::ValueByMonteCarloWithJacobianRisk(product, model, 1024, request);
const auto& means = risk.Values();
const auto& matrix = risk.Jacobian(); // two output rows, two input columns
const auto reported = risk.ReportedJacobian();
const auto& work = risk.Execution();
```

Width defaults to one and is bounded by the native channel limit. Each native
output block uses a fresh graph and replays all requested paths over the same
sealed preparation. The retained result budget is `sizeof(double) * m * (1 + n)`.
Recording/scratch limits account aggregate worker capacities separately and
preflight known model/path/evaluator storage before reading history. Execution
diagnostics disclose actual widths, replay attempts, executed paths and capacity
peaks. Native empty inputs retain fuzzy prices and `(m, 0)`; passive execution
selects no risk columns and performs one forward replay. Exercise and fully
expired products are unsupported. See the
[capacity and replay contract](methodology/aad/script-jacobians.md#budgeted-script-jacobians).

### C++ weighted script portfolios

Construct a `Script::ScriptPortfolioData_` from ordered trade IDs and product/model
handles, then call `ValuePortfolioByMonteCarloWithWeightedRisk` with a
`PortfolioWeightedRiskRequest_`. Repeating a model handle establishes a shared
owner; matching model values alone do not. Select global IDs such as
`trade:1:payoff`, `model:0:parameter:0` and `trade:0:constant:0`.

The owning result exposes `WeightedValue()`, `ComponentMeans()`, `Weights()`,
selected/complete axes, detached raw/report gradient matrices and trade/group
provenance. Its gradient has one row, including explicit zero-column execution.
Compatible trades share scenarios while retaining private evaluator/history state;
incompatible trades retain their original sampling plans. Whole-request numeric,
recording and scratch budgets admit known shapes before history and guard runtime
growth. See [portfolio construction](methodology/aad/portfolio-risk.md#sealed-script-portfolio-coordinates)
and [weighted execution](methodology/aad/portfolio-risk.md#weighted-script-portfolio-risk).

### C++ portfolio Jacobians

`ValuePortfolioByMonteCarloWithJacobianRisk` takes a sealed portfolio, positive
path count and `PortfolioJacobianRiskRequest_`. It owns ordered `Values()`, a
detached `(m, n)` `Jacobian()`, reported copies and the same trade/owner/global
axis metadata as the weighted entry. Native empty inputs retain `(m, 0)`.

The request adds `maxBlockWidth_`, default one, and whole-request numeric,
recording and scratch limits. Groups preserve original meshes and replay the
original path range per output block. Execution metadata records the requested
maximum, actual per-group widths and scenario/evaluator/reversal counts. Known
block capacities admit before history; capacity-only narrowing retains the same
estimator. Passive execution retains sharp pricing and `(m, 0)`, evaluates each
selected group once without native widths/reversals, and ignores recording limits.
See [portfolio Jacobians](methodology/aad/portfolio-risk.md#script-portfolio-jacobians).

For language projections, use the [Python portfolio guide](python/README.md#compatible-script-portfolios)
and [Excel portfolio guide](excel/README.md#compatible-script-portfolios).

### C++ curve calibration

The public zero-rate factory is:

```cpp
Dal::Handle_<Dal::DiscountCurve_> Dal::DiscountZeroRateNew(
    const Dal::String_& name,
    const Dal::String_& ccy,
    const Dal::Date_& anchorDate,
    const Dal::Vector_<Dal::Date_>& nodeDates,
    const Dal::Vector_<>& zeroRates,
    const Dal::DayBasis_& dayCount = Dal::DayBasis_("ACT_365F"),
    Dal::LogDfScheme_ scheme = Dal::LogDfScheme_::Value_::LOG_LINEAR,
    const Dal::Handle_<Dal::DiscountCurve_>& base = {});
```

`nodeDates` are strictly future dates and `zeroRates` are continuously compounded
decimal rates in matching order. The factory maps each node to
`logDF = -zeroRate * YearFrac(anchorDate,nodeDate)`, then applies the selected shared
log-DF interpolation and extrapolation scheme. The optional base is multiplied into the
curve, so the supplied rates describe a spread component. The result retains its
`DiscountZeroRate_` type and zero-rate bump coordinates when archived and restored.

The facade separates construction from solving:

1. Build conventions with `PeriodLength_New`, `DayBasis_New`,
   `RateLegConvention_New`, and `RateIndexConvention_New`.
2. Build quoted instruments with `DepositNew`, `FRANew`, `FutureNew`, `SwapNew`,
   `OISSwapNew`, or `BasisSwapNew`.
3. Fill `CurveCalibrationSpecBuilder_` and call `Build()`.
4. Call `CalibrateSingleCurve`, optionally selecting `CurveJacobianMode_`.
5. Read `CalibrationResult_::curve_` and its diagnostics.

For staged calibration, assemble `MultiCurveCalibrationSpec_` and call
`CalibrateMultiCurveBundle`. Cross-currency calibration has two paths:

- `CrossCurrencyCalibrationSpecBuilder_` / the one-argument public convenience
  facade `CalibrateXccyMarket(spec)` calibrates a basis curve over supplied
  domestic and foreign blocks.
- `JointXccyCalibrationSpecBuilder_` / `CalibrateJointXccyMarket` solves the
  domestic declarations, foreign declarations, and basis declaration together.

`CrossCurrencySwapConfigBuilder_` selects
`XccyNotionalMode_::Value_::FIXED`,
`XccyNotionalMode_::Value_::RESETTABLE`, or
`XccyNotionalMode_::Value_::MARK_TO_MARKET`, explicit domestic/foreign
`FixingIdentity_` values, and an `FxResetConvention_`.
`MarketFixingSnapshotNew` creates an immutable rate-and-FX observation set for
in-progress swaps.

The public XCCY header includes the core staged and joint result types. Staged
C++ callers can use either the backward-compatible
`CalibrateXccyMarket(spec)` entry point or
`CalibrateXccyMarket(spec, options)`. A default
`CrossCurrencyCalibrationOptions_` selects `ANALYTIC` and requests both the
forward Jacobian and effective inverse. Both matrices remain owned by
`CrossCurrencyCalibrationResult_::diagnostics_`;
`XccyResultDiagnostics`, `XccyResultJacobian`, and
`XccyResultEffJacobianInverse` are read-only facade accessors.

Joint results own their two matrices at the top level. The `JointXccyResult*`
facade helpers expose the three solved curve handles, FX forwards,
market/model/residual vectors, both the forward Jacobian and effective inverse,
and named parameter/residual ranges.

For staged XCCY, the forward/inverse shapes are
`nInstruments x nBasisParameters` and
`nBasisParameters x nInstruments`. For joint XCCY they are
`totalResiduals x totalParameters` and
`totalParameters x totalResiduals`. Staged rows follow instrument input order;
`instrumentNames_` contains row labels that may repeat. Staged columns follow
`parameterKnotDates_` in `spec.knotDates_` order, which is the
piecewise-constant basis curve's right-forward parameter order.

Staged diagnostics publish `jacobianScaling_ = "unscaled"`,
`effJacobianInverseScaling_ = "solver_scaled"`, and
`residualTolerance_ = spec.tolerance_`. The availability fields distinguish
`available`, `not_requested`, and `not_available_for_mode`; an unavailable
matrix is empty, so callers should inspect the availability field rather than
infer the reason from its numeric carrier. For the solver-scaled effective
inverse $E$, a raw decimal quote bump maps as
$\Delta x = E\,\Delta q/\mathrm{residualTolerance}$. See
[cross-currency pricing and calibration](ccy-curves/pricing-calibration.md) and
the [Jacobian methodology](yield-curves/jacobian-risk.md#staged-xccy-jacobian-layout).

Set `parameterization_ = CurveParameterization_::Value_::ZERO_RATE` to calibrate future
zero-rate nodes. `initialGuess_` and `initialGuessPerNode_` are decimal continuously
compounded rates for this representation. Single, staged, generic joint, and
joint XCCY calibration support ZERO_RATE.

### C++ rate cashflow pricing

Include `<dal-public/src/curvepricing.hpp>` for the typed pricing surface. It
exposes the core `RateTradeDefinition_`, family-specific terms,
`RatePricingMarket_`, pricing result, and node-sensitivity types together with:

```cpp
Dal::BuildRateCashflowPlan(trade, market.valuationTime_);
Dal::BuildRateCashflowPlan(trade, market);
Dal::PriceRateTrade(trade, market);
Dal::PriceRateTrades(trades, market);
Dal::ExplainIrsCashflows(irsTrade, market);
Dal::RateTradeNodeSensitivities(trade, market, componentKey);
Dal::RateTradeNodeSensitivitiesBatch(trades, market, componentKeys);
Dal::AggregateRatePortfolioNodeRisk(trades, market, componentKeys);
Dal::RateNodeSensitivityAxisLabels(market, componentKey);
Dal::CurvePricingFamilyRegistry();
```

The supported family enum is closed to `DEPOSIT`, `FRA`, `FUTURE`, `OIS`,
`IRS`, `BASIS_SWAP`, and `XCCY`. Planning determines curve dependencies and
required historical rate/FX fixing keys before valuation. Batch pricing retains
a success/failure result per trade. Both plan overloads agree for the
single-currency families; the market-aware form additionally emits the XCCY
dependency keys of the curves the trade actually consumes (the
collateral/tenor-selected domestic and foreign discount and forecast curves
plus the basis curve), each addressed by pointer identity against
`RatePricingMarket_::curveComponents_`.

Native node AAD currently admits deposit, FRA, futures, OIS, IRS, basis swap,
and XCCY trades; for FRA, OIS, and IRS the requested component may be either
dependency (forecast or discount), for futures the forecast dependency, for
deposits the discount dependency, for basis swaps any of the three
dependencies (spread forecast, reference forecast, or discount), and for XCCY
any consumed curve registered under a component key. XCCY node risk holds
FX spot fixed. Use `XccyFxSpotDelta` or `XccyFxSpotDeltaBatch` to differentiate
spot with the curves fixed. [Fixed-curve FX spot Delta](ccy-curves/pricing-calibration.md#fixed-curve-fx-spot-delta)

For fixed basis quotes, `XccyFxSpotRefitDeltaBatch(trades, base, step)`
accepts a staged `EXACT` XCCY calibration result and an absolute spot
step. It returns the fixed Delta, the central difference after refitting,
and refitted minus fixed Delta with both side diagnostics. See
[FX spot Delta with basis recalibration](ccy-curves/pricing-calibration.md#fx-spot-delta-with-basis-recalibration).

The first failing gate selects the reason in this order: family (`TRADE_FAMILY_NOT_AAD_ENABLED`),
requested dependency (`TRADE_DOES_NOT_DEPEND_ON_COMPONENT`), component
availability (`CURVE_COMPONENT_UNAVAILABLE`), curve representation
(`CURVE_REPRESENTATION_NOT_AAD_ENABLED`), passive trade validation
(`TRADE_VALIDATION_FAILED`), then AAD evaluation (`AAD_EVALUATION_FAILED`).
`TRADE_VALIDATION_FAILED` is the stable token for a supported trade that
fails passive pricing validation; field-level detail remains available through
`PriceRateTrade.error_`. For the single-currency families the availability and
representation gates walk every component the trade depends on, in dependency
order, and the first failing key decides the token — a passive (non-target)
dependency that is unavailable or not AAD-representable fails the cell even
when the addressed component itself is healthy.

Every node-sensitivity failure uses the canonical four-field result:
`eligible_ == false`, `pv_ == 0.0`, an empty `gradient_`, and a non-empty stable
`reason_`. Python projects the equivalent `eligible == False`, `pv == 0.0`,
`gradient == []`, and `reason` token. Consumers that apply a central-parameter
fallback must label it separately.

For XCCY the classification gate walks the consumed curves in a fixed order —
domestic discount, domestic forecast, foreign discount, foreign forecast, then the
basis curve — and the first curve in that order that cannot be classified decides
the token: `CURVE_REPRESENTATION_NOT_AAD_ENABLED` when it is the addressed
component, `AAD_EVALUATION_FAILED` for any other consumed curve (that token stays
a failure of the addressed representation). This walk runs before passive trade
validation, so a consumed non-target curve that cannot be classified reports
`AAD_EVALUATION_FAILED` even when passive pricing would also fail. When the XCCY
market itself cannot be resolved — no `xccyMarket_`, or a block the config cannot
route — no component key is addressable and the request reports the passive
pricing failure as `TRADE_VALIDATION_FAILED` instead of
`TRADE_DOES_NOT_DEPEND_ON_COMPONENT` (an expired trade prices to zero without
touching the XCCY market and keeps the dependency token).

`RateTradeNodeSensitivitiesBatch(trades, market, componentKeys)` applies one
shared component key list to every trade (Cartesian product), serially and in a
deterministic trade-major then key order; each (trade, component) entry carries
exactly the single-trade `RateTradeNodeSensitivityResult_` shape plus its
addressing fields, failures are isolated per entry and nothing is thrown.
Successful entries are numerically identical to the corresponding single-trade
calls. The batch hoists each trade's passive pricing (the
`TRADE_VALIDATION_FAILED` gate) to one passive PV per trade and each component's
classification and preparation to one preparation per curve, never per (trade,
component) pair.

`PreparedRateTrades_(trades)` owns an immutable portfolio snapshot and prepares
IRS/OIS/basis coupon geometry once. Its const `Price(market)` and
`NodeSensitivities(market, componentKeys)` methods preserve the ordinary batch
result shapes and failure rules. Every call evaluates current curves, valuation
time and fixing snapshots; trade changes require a new prepared object. Copies
share immutable geometry and support concurrent const calls. See
[prepared pricing](yield-curves/node-risk.md#repeated-pricing-with-prepared-trades)
for ownership, supported families and lifetime details.

`AggregateRatePortfolioNodeRisk(trades, market, componentKeys)` runs the same
sweep and returns the portfolio aggregate: one dense `Report_` per component over
its node axis (the parameter count and order take
`BuildCurveParameterLayout().parameterCount_` as the single source of truth; the
per-node header rows pair each parameter's date with its
`DescribeCurveFreeParameters` component; components with no eligible contribution
keep their dense zero tensor), PV totals grouped by each trade's actual PV
currency — the trade currency, or the domestic currency a XCCY swap's PV takes
from covered-interest parity; `RatePricingTradeResult_.currency_` is never the
grouping key — under the explicit `UnconvertedByActualPvCcy` policy (no FX
conversion; each trade's PV counts once, not once per component), and a parallel
meta table carrying one row per (trade, component) entry with its failure token,
actual PV currency, and PV. A component whose classification or preparation
fails carries no tensor; its failures live only in the meta table, and no padding
convention is introduced. `RateNodeSensitivityAxisLabels(market, componentKey)`
exposes the same `<date>:<component>` node labels standalone.

The component tensor sums gradients by component key and has no currency axis;
the currency grouping applies to PV totals and the parallel metadata. For node
gradients separated by PV currency, group eligible batch cells by
`(componentKey, actualPvCcy)` before summing. Duplicate requested keys retain
their metadata cells but contribute once per trade and component. See the
[node-risk methodology](yield-curves/node-risk.md).

The wiring is name-based: terms address curves through their `*ComponentKey_`
fields, those keys must resolve in `RatePricingMarket_::curveComponents_`, and
the requested `componentKey` selects which curve's parameters are registered as
AAD inputs. This deposit example is illustrative — it mirrors the fixtures in
`dal-cpp/tests/curve/test_ratecashflowpricing.cpp`:

```cpp
#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/curvepricing.hpp>
#include <iostream>

namespace {
    Dal::RateIndexConvention_ QuarterlyIndex() {
        Dal::RateIndexConvention_ result;
        result.forecastTenor_ = Dal::PeriodLength_("3M");
        result.dayBasis_ = Dal::DayBasis_("ACT_365F");
        result.collateral_ = Dal::CollateralType_("OIS");
        return result;
    }
}

int main() {
    const Dal::Date_ today(2026, 1, 15), maturity(2027, 1, 15);

    // Curve components are registered by name in the market.
    Dal::RatePricingMarket_ market;
    market.valuationTime_ = Dal::DateTime_(today, 10, 30);
    market.resultCurrency_ = Dal::Ccy_("USD");
    market.curveComponents_["discount"] = Dal::DiscountPWCNew("flat", "USD", {maturity}, {0.04});
    market.curveComponents_["forecast"] = Dal::DiscountPWCNew("flat", "USD", {maturity}, {0.04});
    market.fixings_ = Dal::Handle_<Dal::MarketFixingSnapshot_>(new Dal::MarketFixingSnapshot_());

    Dal::DepositTradeTerms_ terms;
    terms.notional_ = 100.0;
    terms.contractRate_ = 0.05;
    terms.lend_ = true;
    terms.index_ = QuarterlyIndex();
    terms.discountComponentKey_ = "discount";
    const Dal::RateTradeDefinition_ trade{"deposit-1", Dal::RateInstrumentType_("DEPOSIT"),
                                          today, today, maturity, Dal::Ccy_("USD"), terms};
    const Dal::Vector_<Dal::RateTradeDefinition_> trades{trade};
    const Dal::Vector_<Dal::String_> keys{"discount", "forecast"};

    // Single trade: a deposit only depends on the discount component, so a
    // "forecast" request returns TRADE_DOES_NOT_DEPEND_ON_COMPONENT.
    const auto single = Dal::RateTradeNodeSensitivities(trade, market, "discount");
    std::cout << "eligible=" << single.eligible_ << " pv=" << single.pv_
              << " |grad|=" << single.gradient_.size() << " reason='" << single.reason_ << "'\n";

    // Batch: shared key list, Cartesian product, trade-major then key order.
    const auto cells = Dal::RateTradeNodeSensitivitiesBatch(trades, market, keys);
    for (const auto& c : cells)
        std::cout << c.instrumentId_ << " x " << c.componentKey_
                  << " -> eligible=" << c.result_.eligible_
                  << " reason='" << c.result_.reason_ << "'\n";

    // Portfolio aggregation: dense tensor per component, PV by actual PV currency, meta table.
    const auto agg = Dal::AggregateRatePortfolioNodeRisk(trades, market, keys);
    std::cout << "policy=" << agg.policy_ << "\n";
    for (const auto& comp : agg.components_)
        std::cout << "component " << comp.componentKey_
                  << " nodes=" << comp.values_->Size("node") << "\n";
    for (const auto& [ccy, pv] : agg.pvByActualPvCcy_)
        std::cout << "PV[" << ccy << "] = " << pv << "\n";

    // Node labels, one per tensor row, "<date>:<component>".
    const auto labels = Dal::RateNodeSensitivityAxisLabels(market, "discount");
    return 0;
}
```

`RateTradeNodeSensitivityResult_` is `{ eligible_, pv_, gradient_, reason_ }`;
`RateTradeNodeSensitivityCell_` adds the `instrumentId_` / `componentKey_`
addressing fields; `RatePortfolioNodeRiskMetaEntry_` rows carry
`{ instrumentId_, componentKey_, eligible_, reason_, actualPvCcy_, pv_ }`.
The other families differ only in their terms struct — Python names the same
fields in snake_case:

| Family  | Terms type                                                        | Fields beyond notional and the index convention                                                                            | Addressable components                              |
|---------|-------------------------------------------------------------------|----------------------------------------------------------------------------------------------------------------------------|-----------------------------------------------------|
| FRA     | `FraTradeTerms_`                                                  | `contractRate_`, `receiveFloating_`, `settleAtStart_`, `fixingIdentity_`                                                   | forecast or discount                                |
| Future  | `FutureTradeTerms_`                                               | `contractCount_`, `long_`, `referencePrice_`, `contractValuePerPricePoint_`, `convexityAdjustment_`, `fixingIdentity_`     | forecast                                            |
| OIS/IRS | `FixedFloatTradeTerms_` (via `OisTradeTerms_` / `IrsTradeTerms_`) | `contractRate_`, `payFixed_`, `fixedLeg_`, `floatLeg_`, `fixingIdentity_`                                                  | forecast or discount                                |
| Basis   | `BasisTradeTerms_`                                                | `contractSpread_`, `receiveReferencePaySpread_`, `spreadFixingIdentity_`, `referenceFixingIdentity_`, both leg conventions | spread forecast, reference forecast, or discount    |
| XCCY    | `XccyTradeTerms_`                                                 | `positionCount_`, `contractSpread_`, `spreadOnForeignLeg_`, `receiveNonSpreadPaySpread_`, `config_`                        | any consumed curve registered under a component key |

Fixing treatment is common to all families: future fixings project (nonzero
gradient), past fixings must be supplied in the snapshot (that period's gradient
is structurally zero), and a past-but-missing fixing fails passive validation —
`PriceRateTrades(...)[i].missingHistoricalFixings_` names the gap while the
sensitivity returns the `TRADE_VALIDATION_FAILED` token.

### Reconciling IRS coupons

Include `<dal-public/src/curvepricing.hpp>` and call
`Dal::ExplainIrsCashflows(trade, market)` with the same fixed-for-floating
IRS and market used for pricing. The result is a `Vector_<IrsCashflow_>`.
Other families, mismatched terms and invalid pricing inputs raise an exception.
Ordinary and prepared pricing do not allocate explanation rows.

The fixed leg comes first, followed by the floating leg. Each leg retains
its original one-based period numbers. Payments on the valuation date are
included. Earlier payments are omitted, so a settled trade returns no rows.
Each row carries the unadjusted boundaries, adjusted accrual dates, stub
flag, payment date, leg accrual factor and payment discount factor.
`IrsTradeTerms_::generation_` defaults to `DateGeneration_("Forward")`.
Use `DateGeneration_("Backward")` to anchor both legs at maturity for a
front stub. Each leg keeps its own [roll and payment conventions](methodology/dates.md#schedules-and-day-counts).

`rateSource_` identifies how the decimal coupon rate was obtained.

- `CONTRACT` uses the fixed rate and has no fixing time.
- `PROJECTED` uses the forecast curve and index day count for a future
  observation or an absent observation exactly at valuation.
- `FIXING` uses a supplied observation at or before valuation, including zero
  or a negative rate.
- `MISSING_HISTORICAL_FIXING` identifies the affected floating period by
  `indexName_` and `fixingTime_`. Its `rate_`, `amount_` and `pv_` are
  `std::nullopt`. Other coupons remain visible. Supply the missing observations
  before summing PV.

The signed amount is notional times coupon rate times the leg accrual
factor, with a minus sign on the payer leg. Multiplying by the discount
factor gives the row PV in the trade currency, without FX conversion.
For complete rows the sum agrees with `PriceRateTrade` and
`PreparedRateTrades_::Price` up to floating-point rounding.

For example, take a USD 100 million swap paying 5% fixed from 2025-01-30
to 2025-04-30 with monthly unadjusted ACT/365F coupons, no payment lag
and no month-end preservation. At 2025-01-15, a flat 2.05% continuously
compounded curve for both projection and discount gives three payments
per leg on February 28, March 30 and April 30. The fixed leg contributes
USD −1,227,694.79 and the floating leg USD 503,779.46, for USD −723,915.33.

### Reconciling physical exercise with swap payments

Two C++ calls return the same [cashflow report](../dal-cpp/dal/protocol/cashflowexplanation.hpp).

| Call | Cashflows | Discount source |
| --- | --- | --- |
| `Dal::ExplainCashflows(trade, market)` | Outstanding IRS coupons in leg and period order | Discount component key |
| `Dal::Script::ExplainCashflows(product, model, paths, valuation, simulation)` | All contractual coupons in an `EXERCISE INTO` script | GSR model name |

Include `<dal/protocol/cashflowexplanation.hpp>` for the IRS overload and
`<dal/script/amc.hpp>` for the script overload. Both retain payments due
today. `paymentState_` distinguishes `PAST`, `DUE_TODAY` and `FUTURE`.
The IRS overload reuses the [coupon rules](#reconciling-irs-coupons) above.
A missing historical rate leaves the affected coupon and aggregate PV
unset. Other coupons remain visible.

The script overload runs a separate hard-exercise valuation with the same
one- or two-factor GSR training and pricing settings as the pricer.
It accepts passive simulation only. Record past decisions through valuation
day in `amcExerciseHistoryThrough_`. Set `amcExercisedStream_` for a
completed election. Missing required decisions or active historical
observations raise the same errors as pricing.

- `pendingExercises_` gives the unconditional probability of first
  exercising on each remaining date. A stream may have several dates.
- `deliveryProbability_` aggregates those probabilities for the stream.
  `expectedAmount_` and `pv_` include zero on paths that skip delivery.
  For example, a signed payment of −20 on 25% of paths contributes −5
  before discounting. The PV uses the payment-date numeraire on each path.
  Sum the populated row PVs once to reconcile the report.
- `entitlement_` distinguishes a pending election (`CONDITIONAL`), a
  delivered stream (`HELD`), expired rights (`LAPSED`) and alternatives
  closed by another election (`CANCELLED`). Past or inactive rows keep
  their dates and one-based source row. Their amounts and PVs are absent,
  and their observations are marked `UNUSED`.

The [Bermudan tests](../dal-cpp/tests/script/test_amc.cpp) reconcile both
evaluators, repeated elections, historical fixings and same-day payments.

### C++ quote-space DV01

A `RateQuoteRiskProvenance_` binds the calibration's axes and quote mapping
to the fitted market components. Pass one or more such sources to
`AggregateRatePortfolioQuoteRisk`.

```cpp
const auto provenance = Dal::BuildSingleCurveQuoteRiskProvenance(
    spec, calibration, options, market,
    Dal::RateQuoteRiskProvenanceConfig_{
        "usd-ois", {{spec.curveName_, "discount"}}});
const auto quoteRisk = Dal::AggregateRatePortfolioQuoteRisk(
    trades, market, {provenance});
```

| Calibration | Public provenance factory | Portfolio quote mapping |
| --- | --- | --- |
| Exact single curve | `BuildSingleCurveQuoteRiskProvenance` | Dense effective inverse |
| Simultaneous domestic, foreign and basis XCCY | `BuildJointXccyQuoteRiskProvenance` | Dense effective inverse |
| Staged XCCY basis | `BuildStagedXccyBasisQuoteRiskProvenance` | Dense effective inverse |
| Generic joint curves | `BuildJointMultiCurveQuoteRiskProvenance` | Dense effective inverse |
| Sequential same-currency discount and forward curves | `BuildStagedMultiCurveQuoteRiskProvenance` | Block transpose solve |

For a discount and forecast pair, request capture with `CalibrateMultiCurveBundle(spec, true)`.
For distinct forecast tenors sharing one OIS discount curve, use
`CalibrateMultiCurveBundle(spec, StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT)`.
Both modes require square, full-rank EXACT stages. Put the fitted curves in the market,
bind `stage:0` to the discount component and each subsequent `stage:s` to its forecast
component, then call `BuildStagedMultiCurveQuoteRiskProvenance(bundle, market, config)`.
Aggregation solves each transposed forecast block and carries its discount
dependence into one transposed discount solve. The buckets follow each stage's
input quote order. [Sequential calibration and mapping](yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting)

`NewCalibrationPullback` and `BuildGSRCurveQuoteRisk` require a dense
effective inverse. Passing an available block mapping to either reports
`QUOTE_RISK_DENSE_MAPPING_REQUIRED`. For generic joint calibration,
`CalibrateJointMultiCurveBundle(spec, options)` defaults the inverse request
to false. Unavailable dense sources report reasons such as
`QUOTE_RISK_INVERSE_NOT_REQUESTED`, `QUOTE_RISK_NOT_AVAILABLE_FOR_SOLVE_MODE`
or `QUOTE_RISK_EFFECTIVE_INVERSE_UNAVAILABLE`. [Generic joint mapping and solution selection](yield-curves/joint-quote-risk.md)

`RateQuoteRiskAxis_` publishes named parameter/residual ranges and ordered
coordinates. Its scheme remains `dal.quote-risk-axis/1+jcs+sha256` for
`SINGLE_CURVE`, `JOINT_XCCY` and `STAGED_XCCY_BASIS`, and
`dal.quote-risk-axis/2+jcs+sha256` for `JOINT_MULTI_CURVE` and `STAGED_MULTI_CURVE`.
New factories use `dal.quote-risk-state/3+jcs+sha256` for the first three kinds
and `dal.quote-risk-state/4+jcs+sha256` for generic joint and same-currency staged
provenance. `/4` retains the routing and base-chain binding. Read the actual scheme from
`provenance.State().scheme_`: the historical no-argument
`RateQuoteRiskStateFingerprintScheme()` still returns `/1`. Fingerprints begin
with `sha256:`.

### Exact quote-risk state and historical migration

Live state records encode times as `{"date":"YYYY-MM-DD","fraction":0.5}`,
where `fraction` is the exact binary64 day fraction formatted by JCS; both signs
of zero canonicalize to `0`. This applies to valuation and every fixing,
including unused history, at the top level and inside XCCY market/spec/result
records. There is no whole-second rounding or Excel serial conversion.
Spec/result and bound-market pairing use the same exact fixing comparison;
their existing mismatch errors remain unchanged.

All new state hashes change, including whole-second inputs and provenance
without a retained record. Historical `/1` and `/2` canonical bytes, hashes and
goldens remain valid for metadata inspection and verification, but cannot be
used for live aggregation, matching or pullback, even through the same handle.
Unknown schemes and a scheme paired with the wrong kind also fail. Kind/scheme
admission compares exact bytes. No provenance archive reader or pickle support
is added. To migrate, rebuild provenance with the complete original precise
inputs and their paired calibration result. If those inputs were lost, reacquire
them and recalibrate; a lossy historical record cannot reconstruct subsecond
identity. Do not relabel or compare hashes across state versions.

Aggregation rejects an unsupported source with
`QUOTE_RISK_STATE_SCHEME_NOT_SUPPORTED`, an empty component key, the held full
fingerprint as expected, and `UNSUPPORTED_SCHEME:<scheme>` as actual. That source
produces no buckets, eligible trades or structural zeros; independent valid
sources continue. Changed supported state retains
`QUOTE_RISK_CALIBRATION_STATE_MISMATCH` and component expected/actual diagnostics.
Malformed structural metadata retains its call-level exceptions.

The public pullback constructor, seed constructors, request planning and execution
check the target, parameter source and optional direct source before shortcuts
or inverse work. Unsupported state throws `QUOTE_RISK_STATE_SCHEME_NOT_SUPPORTED`
with field/expected/actual details; `Matches` returns false. Supported but changed
state throws `CalibrationSnapshotMismatch` with the source field and short
fingerprints. A failed call leaves caller state intact and permits a correct
retry. Core aggregation accepts supported provenance without a retained record;
public pullback still requires one and reports
`QUOTE_RISK_CALIBRATION_RECORD_NOT_RETAINED` when absent. Axis bytes and market-IV
request `/2` identity are unchanged by this migration.

Each `RateQuoteRiskBucket_` is addressed by calibration ID, axis fingerprint,
residual block, quote ordinal/key/name, and actual PV currency.
`dPvDDecimalQuote_` has units of price per `+1.0` decimal quote move and
`dv01_ = dPvDDecimalQuote_ * 1e-4` is price per `+1 bp`. Portfolio PV and quote
risk are grouped under `UnconvertedByActualPvCcy`; DAL performs no FX
conversion. Eligible trades, structural zeros, failures, and provenance-state
failures remain explicit in the parallel metadata. Provenance construction is
the only calibration-time step: `AggregateRatePortfolioQuoteRisk` neither bumps
quotes nor recalibrates curves.

See the runnable [C++ quote-risk example](../dal-cpp/examples/curves/quote_risk) and
the [Jacobian methodology](yield-curves/jacobian-risk.md#production-quote-space-dv01).

## Python

See the dedicated [Python interface chapter](python/README.md) for binding names,
valuation settings, curve calibration, and examples.

## Excel

See the dedicated [Excel interface chapter](excel/README.md) for worksheet
functions, handles, settings, and examples. The [FIX settings guide](excel/script-settings.md)
covers the exact input matrices and diagnostics.

## Error and State Conventions

- C++ failures use `Dal::Exception_` through `REQUIRE`/`THROW` paths.
- Python maps native exceptions to Python exceptions; invalid binding shapes and
  indices use `ValueError`/`IndexError` where appropriate.
- Excel returns worksheet error text annotated with the failing argument.
- Evaluation date and the legacy fixing store are process-wide state. Evaluation-date mutation
  is serialized with native valuation; evaluation-date reads use the store lock
  and remain available during valuation. Reset-aware XCCY APIs consume an
  immutable `MarketFixingSnapshot_`; an omitted snapshot is copied once from the
  global store before calibration starts. Callers must still externally
  serialize direct mutation of the legacy fixing store.
- AAD tapes are thread-local and must not be shared across recording frames.

For ownership details, see [architecture](architecture.md).
