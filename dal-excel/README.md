# DAL Excel Add-in

`dal-excel` is the Windows Microsoft Excel XLL for DAL. It builds the
`DAL::excel` target on top of `DAL::public` and exposes worksheet functions for
products, models, Monte Carlo valuation, random generation, calendars,
interpolation, curve calibration, and repository management.

The [valuation workbook](examples/015.valuation_lab.xlsx) includes five
live XLL sheets and two formula-based checks. The
[walkthrough (中文)](../docs/valuation-examples.zh-CN.md) connects each sheet
to its C++ and Python examples.

## Build

Run the Windows preset from an x64 Visual Studio 2022 or 2026 developer shell with Ninja available.

```powershell
cmake --preset Release-windows
cmake --build build/Release-windows --parallel
cmake --install build/Release-windows
```

The Windows preset enables `DAL_BUILD_EXCEL`. See the canonical
[installation guide](../docs/installation.md#windows-c-and-excel) for prerequisites
and test commands.

On non-Windows hosts, the default core workspace can build
`dal_excel_portable_tests` from the binding sources and tests. It requires
`DAL_BUILD_EXCEL_PORTABLE_TESTS=ON`, `DAL_EXCEL_BUILD_TESTS=ON`, Google Test,
and the public facade. See [optional Excel targets](../docs/installation.md#optional-excel-targets)
for the skip and dependency rules.
These tests cover handles and worksheet spill contracts; the XLL itself remains
Windows-only. For a configured core build:

```bash
cmake --build build/core-dev --target dal_excel_portable_tests --parallel
./build/core-dev/dal-excel/dal_excel_portable_tests
```

## Worksheet Model

The [owning early-exercise PDE risk worksheet](examples/012.early_exercise_pde_risk.md)
shows input/bump tables, handle dependencies, COMPLETE/PARTIAL results and
per-row unavailable values.

Object constructors return repository handles. Pass those handles to later
worksheet calls:

```text
=PRODUCT.NEW("call", dates, events)
=BSMODELDATA.NEW("bs", 100, 0.20, 0.05, 0.02)
=MONTECARLO.VALUE(product_handle, model_handle, 65536, "sobol", FALSE, TRUE, 0.01)
```

Curve workflows use convention/instrument constructors followed by
`CALIBRATE.SINGLECURVE`, `CALIBRATE.XCCYMARKET`, or
`CALIBRATE.JOINTXCCY`; result accessors return diagnostics, supported matrix or
range views, and curve handles. Matrix visibility differs between staged and
joint XCCY as described below. The
[Excel interface chapter](../docs/excel/README.md) lists the primary worksheet
families.

## Local volatility barrier example

[Up-and-out call](examples/004.up%20and%20out%20call.xlsx) prices the same
monthly barrier script with Black-Scholes and a local volatility model.
The second sheet passes spot rows and time columns to `LOCALVOLSURFACEDATA.NEW`.
`BSLOCALVOLMODELDATA.NEW` combines the surface with spot, rate and dividend
yield from a Black-Scholes handle. It accepts an optional maximum time step
in years, which defaults to one month.

Load the XLL and press Ctrl+Alt+F9 to recalculate the workbook in manual
calculation mode. The second sheet reports PV, five model and contract
sensitivities, and one sensitivity per grid point in `A63:B3179`. Both
worksheets request AAD and use JIT on AVX2-capable x64 hosts with AADET
fallback otherwise.

## Compounded OIS observations and quote risk

`COMPOUNDEDOISOBSERVATIONCONVENTION.NEW` creates one typed None, Lookback,
ObservationShift or Lockout convention for explicit `/2` specs; `/1` retains
manual observations and its defaults. Exact field/value keys and integral
numeric counts are validated across the whole selected range, including
unknown/duplicate keys after blanks. Boolean/fractional counts are rejected.

`COMPOUNDEDOIS.GET.OBSERVATIONSCHEDULE` returns the owning 22-column prepared
audit. `CURVESCRIPTEVALUATION.GET.TABLE(outcome,"observation_schedule")`
returns 26 columns with the same prefix; the old `observations` table retains
15 columns. `source_row` is one-based, while
`row,coupon_row,reused_from_row,statement` are zero-based. Missing cells remain
blank, and table getters perform no valuation.

Register all fit/PV preparations before calibration, then check snapshot and
per-PV status in the [same-source quote-risk workflow](../docs/excel/README.md#same-source-script-curve-quote-risk).
Square full-rank EXACT native fits retain fixed K/N, raw currency per decimal
quote rate and signed `DV01=raw*1e-4`. The Price entry returns owning diagnostics
for stale contexts, unregistered PVs, live-quote payoffs and non-Price measures.
`COMPOUNDEDOISPARRATE.VALUEWITHQUOTERISK` returns an owning handle for the
decimal par rate and signed bp/bp sensitivities. See the
[registered risk contract](../docs/ccy-curves/compounded-ois.md#registered-price-and-parrate-quote-risk).
Session handles do not archive fit/snapshot state. Build the XLL against the
same core/public version and configuration after shared layouts change.

The [worksheet contract](../docs/excel/README.md#explicit-compounded-ois) and
[calling recipe](../docs/ccy-curves/compounded-ois.md#excel-calling-recipe)
define input tables and output columns. Portable tests exercise adapters only.
Native XLL/OPER registration and Office COM/spill need separate execution
evidence; a successful Windows build/gate does not establish Office execution.

## Autocallable Examples

Ten [autocallable workbooks](examples/autocallables/README.md) provide matching
snowball, Phoenix, memory-coupon, airbag, principal-protected, participation and
two-asset worst-of examples. Each has editable payoff scripts and model inputs,
plus worksheet formulas for double and smoothed AAD valuation.

## EUR Multi-Curve Calibration Example

[014.nanoql_multi_curve.xlsx](examples/014.nanoql_multi_curve.xlsx) calibrates
€STR discount and Euribor 6M projection curves with the DAL Excel add-in.
Load the add-in and recalculate the workbook. Edit either five-year quote on
the Results sheet to reprice the spot and forward swaps with the same discount
curve. The Cashflows sheet shows the discount factors and leg values used to
compute NPVs, fair spreads, and fair fixed rates.

`RATELEGCONVENTION.NEW` accepts an optional calendar, accrual convention, and
payment convention. `DISCOUNTCURVE.GET.FACTOR` evaluates a discount factor
between two dates. Regenerate the workbook with
`python scripts/gen_nanoql_multi_curve_example.py` using DAL Python and openpyxl.

## Direct-Script Curve Calibration Examples

[012.interpolate_curve_script.xlsx](examples/012.interpolate_curve_script.xlsx)
constructs 13 swap/FRA definitions from visible source tables and shares them
across log-linear, log-cubic-natural and mixed calibration sheets.
[013.xccy_script_calibration.xlsx](examples/013.xccy_script_calibration.xlsx)
constructs a fixed-notional USD/EUR swap, including principal exchanges and the
foreign spread, directly from script cashflows. Neither workbook creates or
imports a native swap. Quotes, knots, solver controls and typed report outputs
remain visible in the worksheets.

Settings ranges contain data rows only; typed row tables retain their named
headers. Handle-valued cells contain reference formulas. The fixed-size report
arrays are reserved below the input tables and recalculate with the calibration.

`DISCOUNTPWC.NEW` constructs piecewise-constant right-forward curves.
`CURVEBLOCK.NEW` combines typed collateral-discount and tenor-projection maps
from `CALIBRATIONDISCOUNTCURVES.NEW` and
`CALIBRATIONFORWARDCURVES.NEW`. Use canonical period tokens such as
`QUARTERLY` and `SEMIANNUAL` in these typed tables. The existing
`CURVEBLOCK.NEW.SIMPLE` function is unchanged.

Regenerate both workbooks with `python3 scripts/gen_script_calibration_examples.py`.
Its optional `--validate` flag also executes the fixtures through a built DAL
Python module. Generation and portable binding tests do not evaluate formulas
in Microsoft Excel; native workbook verification requires the Windows XLL.

The generator requires openpyxl 3.1 or later. Portable workbook checks also
require defusedxml for safe XML parsing. Run them
with `python -m unittest discover -s scripts/tests -p test_script_calibration_workbooks.py -v`.
On Windows with Excel and pywin32 installed, verify the committed workbooks:

```powershell
python dal-excel/tests/windows/run-script-calibration-examples.py --xll build/Release-windows/dal-excel/dal_excel.xll --output build/script-calibration-examples.json
```

The runner opens both files read-only, checks every observation and fitted
parameter, tests a 1 bp quote change, restores the input, and closes its own
Excel process without saving either source workbook.

## Script FIX Settings and Diagnostics

`SCRIPTPRODUCTSETTINGS.NEW`, `SCRIPTVALUATIONSETTINGS.NEW`, and
`MONTECARLOSETTINGS.NEW` create immutable settings handles from two-column
ranges. `PRODUCT.NEWWITHSETTINGS` accepts a product settings handle;
`MONTECARLO.VALUEWITHSETTINGS` accepts optional valuation and simulation handles
after product, model, and path count. The original `PRODUCT.NEW` and seven-input
`MONTECARLO.VALUE` remain available with the same two-column PV/risk result.

Use unquoted `FIX(EQ[AAPL])` in script text. Valuation settings provide an
explicit date, today policy, and snapshot; the engine binds the model's spot
output to the script's future FIX index by name, so no binding range is
passed. Simulation settings select compiled execution and AAD.
`PRODUCT.DESCRIBE` and `SCRIPTVALUATION.EXPLAIN` return complete native JSON
in one column of text chunks; `SCRIPTSIMULATION.EXPLAIN` returns the
`dal.script-simulation/1` exercise diagnostics from a full double valuation
in the same chunk form. Concatenate all rows without separators before
parsing. These functions are nonvolatile; each actual Value/Explain call
prepares independently, so explicitly recalculate after global-state changes.

The [Excel FIX guide](../docs/excel/script-settings.md) covers exact signatures,
defaults, physical row/column errors, immutable ownership, date/time boundaries,
and the [workbook manifest](examples/010.script_fix_settings.json).
Its [Windows runner](tests/windows/run-script-fix-settings.ps1) creates,
executes, checks, and saves the workbook with independent PV/AAD expectations.

## Resettable and Joint XCCY Functions

`XCCYRESETCONVENTION.NEW` creates the business-day and timestamp convention for
FX resets. `CROSSCURRENCYSWAPCONFIG.NEW` combines it with the currency pair, leg
and index conventions, `FIXED` / `RESETTABLE` / `MARK_TO_MARKET`, and explicit
domestic and foreign rate-fixing identities. Pass that handle to
`CROSSCURRENCYSWAP.CONFIG.NEW` to create the quoted instrument.

`MARKETFIXINGSNAPSHOT.NEW` takes parallel index-name, fixing-time, and value
ranges and returns one immutable snapshot handle. The arrays must have equal
length, timestamps must be valid, and observations must be finite. Canonical FX
observations must also be positive; rate and ordinary equity fixings may be zero
or negative. The snapshot and XCCY calibration functions recover the exact
contract minute when its Excel serial matches the input. Adjacent serials
remain distinct, preserving the time order around a fixing.
Omitting all three arrays with `MARKETFIXINGSNAPSHOT.NEW(,,)` constructs a
non-null empty snapshot; script valuation treats it as authoritative, with no
global-history fallback. The parallel arrays stop at their first blank cell.
Repeated `(index name, timestamp)` rows are rejected. The canonical name for a
domestic/foreign pair is `FX[foreign/domestic]`, for example `FX[EUR/USD]` for
USD/EUR. Lookup uses the requested direction when present and otherwise uses
the reciprocal of the reverse canonical observation. If both directions are
present at one timestamp, their product must differ from one by no more than
`1e-10`.

Staged `CALIBRATE.XCCYMARKET` returns a basis-curve handle plus fit diagnostics.
Its optional settings range accepts `jacobianMode` (`ANALYTIC` or `BUMPED`),
`computeForwardJacobian`, and `computeEffJacobianInverse`. Omitting these keys
selects `ANALYTIC`, `TRUE`, and `TRUE`.

After `settings`, optional `valuationTime` and `fixings` arguments set the
timestamp on `today` and a `MARKETFIXINGSNAPSHOT.NEW` handle. The defaults
are midnight and automatic capture of required historical calibration
fixings. Include all trade fixings when supplying a snapshot.

`XCCYFXSPOTREFITDELTABATCH.SPILL(trades,base,step)` accepts a row or column
of rate trade handles, a staged `EXACT` result from `CALIBRATE.XCCYMARKET`,
and an absolute domestic-per-foreign spot step. The spill gives the pair,
base PV, spot and Delta units, `FixedDelta`, `RefitDelta`, `Difference`
(refitted minus fixed), and statuses. Each side includes PV, maximum
absolute residual and error. If either side fails, `RefitDelta` and
`Difference` are blank. See the
[calculation and status definitions](../docs/ccy-curves/pricing-calibration.md#fx-spot-delta-with-basis-recalibration).

`XCCYCALIBRATIONRESULT.GET` exposes `marketRates`, `modelRates`, `residuals`,
`maxAbsResidual`, `rmsResidual`, `instrumentNames`, `parameterKnotDates`,
`jacobian`, `effJacobianInverse`, `residualTolerance`, `jacobianScaling`,
`effJacobianInverseScaling`, `jacobianAvailability`, and
`effJacobianInverseAvailability`. The Jacobian rows follow instrument input
order; names are labels and may repeat. Its columns follow the basis-knot
right-forward parameter order. The effective inverse has the reversed axes.

The forward scaling label is `unscaled`; the effective-inverse scaling label is
`solver_scaled`. A raw decimal quote-bump vector therefore maps as
`dx = E * dq / residualTolerance`, where `E` is the retrieved effective
inverse. Availability is `available`, `not_requested`, or
`not_available_for_mode`; an unavailable matrix is returned empty.

`CALIBRATE.JOINTXCCY` performs one domestic/foreign/basis solve. Its result
supports dedicated handle getters:

- `JOINTXCCYCALIBRATIONRESULT.GET.DOMESTICBLOCK`
- `JOINTXCCYCALIBRATIONRESULT.GET.FOREIGNBLOCK`
- `JOINTXCCYCALIBRATIONRESULT.GET.BASISCURVE`

Joint settings can request both forward-Jacobian and effective-inverse
computation. `JOINTXCCYCALIBRATIONRESULT.GET` returns views selected by
`fxForwards`, `marketRates`, `modelRates`, `residuals`, `jacobian`,
`effJacobianInverse`, `parameterRanges`, or `residualRanges`; the range
selectors publish the matrices' named layout. The generated HTML under `auto/`
is the exact argument and settings-key reference.

## Quote-Space DV01

Create a provenance handle from an exact calibration result, then aggregate the
portfolio against that frozen axis and bound market state:

```text
=SINGLECURVEQUOTERISKPROVENANCE.NEW(result, "usd-ois", parameterBlockKeys, componentKeys, market)
=RATEPORTFOLIOQUOTERISK.SPILL(trades, market, provenance)
```

`JOINTXCCYQUOTERISKPROVENANCE.NEW` and
`STAGEDXCCYBASISQUOTERISKPROVENANCE.NEW` cover simultaneous XCCY and staged
XCCY basis results. `JOINTMULTICURVEQUOTERISKPROVENANCE.NEW` supports generic
joint results produced by the [joint construction recipe](examples/009.generic_joint_quote_risk.md).
`STAGEDMULTICURVEQUOTERISKPROVENANCE.NEW` supports sequential same-currency
discount and forward fits recorded with `CALIBRATE.MULTICURVE(stages, TRUE)`.
For several forecast tenors sharing the OIS discount stage, use
`CALIBRATE.MULTICURVEWITHSHAREDDISCOUNTRISK(stages)` and bind every stage in order.
See the [staged worksheet setup](../docs/excel/README.md#rate-risk).
`RATEQUOTERISKPROVENANCE.NEW` retains its v1 dispatcher contract. Ordinary
staged multi-curve chains and generic joint multi-curve results sent to that dispatcher
emit explicit unavailable rows with
`QUOTE_RISK_NOT_AVAILABLE_FOR_STAGED_CHAIN_RULE` and
`QUOTE_RISK_EFFECTIVE_INVERSE_UNAVAILABLE`.

The spill has ten columns: `calibration`, `axis_fingerprint`, `quote_key`,
`quote_name`, `block`, `currency`, `quote_sensitivity`, `dv01`,
`availability`, and `reason`. Quote sensitivity is price per decimal quote;
DV01 is price per `+1 bp`. Rows remain separated by actual PV currency under
`UnconvertedByActualPvCcy`; no FX conversion is applied. Single-curve and XCCY
provenance fingerprints use `dal.quote-risk-axis/1+jcs+sha256` and
`dal.quote-risk-state/3+jcs+sha256`. Generic joint and sequential same-currency
multi-curve provenance use axis `/2` and state `/4`. All use `sha256:` values.
Historical state `/1` and `/2` is metadata only. See the
[migration contract](../docs/public-api.md#exact-quote-risk-state-and-historical-migration).
See the
[paste-ready worksheet recipe](examples/008.quote_risk.md).

## Layout and Generated Registration

| Path        | Contents                                                                      |
|-------------|-------------------------------------------------------------------------------|
| `src/`      | Handwritten Excel conversion, repository, and public-function implementations |
| `auto/`     | Machinist-generated registration wrappers and HTML function help              |
| `examples/` | Example workbooks                                                             |
| `tests/`    | Excel-side Google Test coverage                                               |

Machinist generates both core storables and Excel wrappers from the shared
configuration. After markup changes, regenerate both trees:

```bash
cmake --build build/core-dev --target dal_generate
cmake --build build/core-dev --target dal_check_generated
```

Do not hand-edit `auto/*.inc` or `auto/*.htm`.

## Runtime State

Excel keeps storable objects in a host repository and passes them between cells
as handles. The evaluation date and legacy fixing store are process-wide DAL
state; `MARKETFIXINGSNAPSHOT.NEW` instead creates an immutable repository-held
snapshot. Worksheet failures are returned as error text annotated with the failing
argument.

DAL is distributed under the repository [MIT license](../LICENSE).
