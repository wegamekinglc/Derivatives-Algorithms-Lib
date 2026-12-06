# Local Volatility in Hybrid Models

`LocalVolSurfaceData_` stores a reusable local volatility grid independently of
spot, dividends, and rates. A `HybridLocalVolEquityData_` attaches it to an
`EQ[...]` asset. The existing `HybridModelData_` combines that asset with one
domestic rate component and a named factor correlation matrix. Use a
deterministic rate for BS-style dynamics, `HybridGSRRateData_` for Gaussian
rates, or `HybridGSRSLVRateData_` for stochastic local volatility in rates.
There is one domestic numeraire for all components.

## Surface data

The surface takes positive, strictly increasing spot nodes; nonnegative,
strictly increasing ACT/365 time nodes; and a `[spot, time]` matrix of finite,
nonnegative instantaneous volatilities. It interpolates linearly in time and
log spot and extrapolates flat beyond either axis. A one-by-one grid defines a
constant local volatility. `NewLocalVolSurfaceData` constructs it directly;
`NewLocalVolSurfaceDataFromIVS` applies the existing `DupireCalib` inversion to
an `AAD::IVS_` and stores the calibrated grid. See [Dupire](dupire.md) for the
inversion's finite-difference and tail conventions.

The [market-IV surface](market-iv-surface.md#analytic-derivatives-and-dupire)
can instead export an exact requested analytic Dupire grid. Archive v1 retains
only that grid, not its quotes, carry or continuous certificate. Flat-rate
convenience model construction does not automatically represent nonflat F/D;
drift/rates must match the calibration market, with grid and simulation
convergence checked separately.

The surface and its enclosing hybrid model use DAL's storable archive format.
In Python, `dal._dal._StorableToJson(surface)` and
`dal._dal._StorableFromJson(payload)` provide a JSON round trip. The archive
contains the numeric grid; it does not retain a live link to the input IVS.

## Dynamics and composition

For an asset with dividend yield $q$ and domestic numeraire $N$, each internal
step uses the log-Euler update

$$
\Delta\log S = \Delta\log N - q\Delta t
  - \tfrac12\sigma_{\mathrm{loc}}(t,S)^2\Delta t
  + \sigma_{\mathrm{loc}}(t,S)\sqrt{\Delta t}\,Z_S.
$$

With a deterministic rate component, $\Delta\log N$ is the integrated curve
carry. With GSR, it is that path's realized change in log numeraire; the same
Hybrid path supplies GSR's rate observations and correlated asset and rate
factors. Correlation is supplied by the existing named-factor provider. This
update makes the zero-dividend discounted asset a martingale at each step.
For nonzero local volatility, Monte Carlo prices depend on the time-step size.
The existing Dupire inversion assumes deterministic rates. A surface
calibrated from an IVS under that assumption may need joint recalibration to
match the same option smile after adding stochastic GSR rates and correlation.

The local-vol component's `maxStep` defaults to `1/12` year. `Allocate` inserts
internal steps between product dates, then maps requested observations back to
their original event dates. GSR compositions use whole ACT/365 calendar days
for inserted dates. A requested GSR product date must itself be on that daily
axis, and `maxStep` must be at least one day for these compositions. A smaller
supported `maxStep` generally reduces discretization error at greater
simulation cost. `SimDim()` includes the internal steps times the number of
Brownian factors.

Initialization prepares a time-interpolated volatility column for each internal
step, together with the initial log spot and square roots of step lengths.
Path evolution interpolates these columns directly in log spot. AAD records the
columns on the initialization prefix, so sensitivities still reach every surface
parameter. Reinitialize after changing parameters or starting a new recording;
prepared columns are immutable while paths are generated and can be shared by
double-precision workers.

## Construction

```cpp
auto surface = Dal::NewLocalVolSurfaceData(
    "equity_vol", {80.0, 100.0, 120.0}, {0.0, 1.0},
    Dal::Matrix_<>(3, 2, 0.20));
auto equity = Dal::NewHybridLocalVolEquityData(
    "equity", "EQ[A]", "USD", "W_EQ", 100.0, 0.01, surface);
auto rate = Dal::NewHybridGSRRateData("rate", "W_RATE", curve, gsrVol);
Dal::HybridSettings_ settings;
settings.domesticCurrency_ = "USD";
settings.components_ = {equity, rate};
Dal::Matrix_<> rho(2, 2, 0.0);
rho(0, 0) = rho(1, 1) = 1.0;
rho(0, 1) = rho(1, 0) = 0.30;
settings.correlation_ = Dal::Handle_<Dal::HybridCorrelationData_>(
    new Dal::HybridConstantCorrelationData_("rho", {"W_EQ", "W_RATE"}, rho));
auto modelData = Dal::NewHybridModelData("gsr_local_vol", settings);
```

`curve` and `gsrVol` above are `Handle_<GSRCurveData_>` and
`Handle_<GSRVolData_>`; see [GSR](gaussian-short-rate.md). For a deterministic
BS-style model, `NewBSLocalVolModelData` accepts an existing `BSModelData_`
and replaces its scalar volatility with the local-vol surface while retaining
spot, dividend yield, and flat rate. The Python equivalents are
`LocalVolSurfaceData_New`, `HybridLocalVolEquityData_New`,
`HybridGSRRateData_New`, and `BSLocalVolModelData_New`. See the
[Python example](../../dal-python/examples/015.local_vol_hybrid.py).

The AAD parameter list includes asset spot and dividend yield, every local
volatility grid value (`lvol:EQ[A]:spot_row:time_column`), and the selected
rate component's parameters. Correlation entries and grid axes are fixed
inputs. The implementation supports one domestic currency with one- or
multi-factor GSR rates, including a GSR SLV rate component; foreign rates,
FX quanto adjustments, and stochastic dividend yields
are outside this model.

## Internal market-grid preparation

`dal/model/marketivlocalvolinternal.hpp` prepares an immutable source from a
successful `MarketIvDupireResult_`. It checks the requested axes and every
authoritative node, shares the immutable fit snapshot, and copies the surface,
grid request and nodes. Detached configuration, carry and warning records remain
valid after the caller destroys its inputs. Numeric capacity plans precede the
copies and retain the existing fit/grid envelopes; these ledgers exclude dynamic
strings and are not process-memory limits.

The source records JCS/SHA-256 identities for the full market/fit/grid content
and resolved model settings. Source admission requires matching request/surface
axes, successful spot-major nodes and identical node/surface volatilities,
with a certified successful snapshot. `SUCCESS_WITH_WARNINGS` retains its fit
warnings. A standalone grid archive does not supply this provenance.

The `dal.market-iv-local-vol-source/1` identity covers the full ordered quotes,
market/date/F/D, fit settings and selected fitted state/certificate, grid request,
volatilities and interpolation policy. The `dal.market-iv-local-vol-model/1`
identity adds normalized model settings, budgets, time/step/carry/timeline
policies and capabilities. Display names, addresses, allocator capacities and
execution timings are excluded. Equal complete content has equal identity;
refits or changed carry, grid or settings require new preparation. Canonical
objects use sorted JCS keys, arrays retain order, signed zero is zero and
missing optionals are null. Count/budget fields use decimal strings internally
to preserve integers beyond binary64's exact range. Public getters retain
their integer types. Stored data remains authoritative; hashes do not validate
untrusted input.

Carry uses endpoint differences of
`L=log(F/S0)` and `H=log(D)`: `R=H(a)-H(b)` and
`Q=R-(L(b)-L(a))`. Knot derivatives use the right segment; the tail keeps the
last log slope. An internal passive equity component prepares `R-Q` and reuses
the existing local-vol evolution with zero scalar dividend. Its timeline knots
include both carry terms and surface times. Domestic discounting uses the same
`H` with `HybridLogDfRateData_` and `LOG_LINEAR`.

For an interval `[a,b]`, the log-spot drift is
`L(b)-L(a)-.5*sigma(a,S_a)^2*(b-a)`, with diffusion
`sigma(a,S_a)*sqrt(b-a)*Z`. Thus `E[S_b|S_a]=S_a*F(b)/F(a)`, `N(t)=1/D(t)`
and `DF(t,u)=D(u)/D(t)`. The normalized asset `S_t/F(t)` has unit mean;
with nonzero dividend carry, `D(t)*S_t` itself is not a martingale. Negative
rates/yields, D>1 and nonmonotone positive F/D are allowed when representable.
`FLAT_CARRY` remains an explicit market mode rather than an inferred special case.

## Owning market model in core C++

`BuildMarketIvLocalVolModelData(name, grid, settings)` in
`dal/model/marketivlocalvol.hpp` returns a dedicated owning `ModelData_` from
one successful market Dupire result. `MarketIvLocalVolModelSettings_` requires
`index_`, `currency_`, `factor_` and a finite positive `horizon_` in years.
These declare one plain `EQ[...]` asset, its domestic currency and one named
Brownian factor; the snapshot supplies spot and carry, but does not identify
the asset or currency. `maxStep_` defaults to 1/52 year and supports subday
steps on the ACT/365 axis without dated-GSR whole-day restrictions. Convert
the derived handle explicitly to `Handle_<ModelData_>` when calling the
existing core `Script::MCSimulation<double>` entry. Pass a valuation date
matching the snapshot, including for prepared requests; an omitted date follows
the existing date resolution and must still match. This core entry supports
passive compiled or tree valuation, domestic DF observations and delayed
payments, with the existing RNG and Brownian-bridge choices.

The wrapper keeps sample definitions alive, shares immutable source data and
prepares private delegate state when cloned. It merges carry, surface, product
and discount-maturity anchors and simulates only to the request's required
time. All requested event, observation, payment and DF maturity times must fit
within `horizon_`, and DF maturities must not precede their sample times.
Anchors are sorted and deduplicated by exact numeric value; each interval is
subdivided using `ceil(interval_length/maxStep_)` with the original endpoints
retained and representability checked. No tolerance merges nearby knots.
The actual step count and `SimDim()` include these unions and subdivisions.
An all-today request without future maturities may have zero steps.
The ordinary script model supports passive pricing. Requests for AAD, weighted
or Jacobian replay, curvature, segmented risk, or EXERCISE fail before sampling.
For sensitivity to the original IV quotes, rebuild the model and pair passive
valuations on common paths. See [script quote refits](market-iv-surface.md#script-pv-quote-risk-in-the-sdk-python-and-excel)
and [portfolio quote refits](market-iv-surface.md#portfolio-pv-quote-risk).
A separate PDE request prices American and Bermudan vanillas directly from
the certified grid. See [market local volatility in the PDE](../methodology/pde/early-exercise.md#market-local-volatility).
Model archives are unsupported.

Direct `AAD::MarketIvLocalVolModel_` callers must pass `Init` the complete values
frozen by the most recent successful `Allocate`: timeline, numeraire flags,
ordered index names, discount maturities, Libor definitions and nested forward
maturities. Independent copies are accepted. Order, duplicates and empty rows
matter; numbers compare exactly with signed zeros equivalent, and strings use
DAL's existing case-insensitive value comparison. A changed request requires
another `Allocate`. A mismatch raises `InvalidMarketIvLocalVolRequest` at
`Prepare`, identifying the first differing field. Failed `Init` preserves the
entering state: an initialized model retains its original paths and execution
report; a model that was only allocated still requires a successful `Init`.
Retrying with the original values is supported.

Calling `Init` before `Allocate` raises the same code/stage at
`/product/definitions`, with `expected=successful Allocate before Init` and
`actual=unallocated`. Length mismatches name the collection; content mismatches
name the first leaf, such as `/product/definitions/0/discount_maturities/0`.
Expected/actual values are short field values or lengths. The current model
accepts no Libor or forward requests at Allocate, so Init cannot add them,
including an empty nested forward row. Successful Init publishes initialization
only after all comparisons; it does not repeat planning or delegate preparation.

`Configuration()`, `Summary()`, `CarryTerms()`, `Warnings()` and
`ConstructionExecution()` return detached records. Warnings retain fit
underidentification and near ties, mark the first local-vol column's extension
to zero, and flag horizons beyond the last grid time or market carry term.
Local-vol tails remain flat; market carry retains the last log slope. These
warnings do not certify extrapolated prices. `MarketIvLocalVolError_` carries
`code_`, `stage_`, `field_`, `expected_` and `actual_`; for example,
`InvalidModelEvaluationDate`, `MarketIvLocalVolHorizonExceeded`,
`MarketIvLocalVolBudgetExceeded` and `DerivativeUnavailable` identify the
rejected request and field.

`Script::InspectMarketIvLocalVolExecution` in `dal/script/marketivlocalvol.hpp`
runs the same preparation without RNG or paths and returns a separate owning
report. Workspace admission uses checked conservative capacity envelopes, then
tracks retained and peak preparation allocations and worker normal/path buffers.
`maxInternalSteps_` and `maxSimulationDimension_` each default to 100000;
the selected RNG's smaller limits still apply. `numericPayloadBudgetBytes_`
defaults to 64 MiB and `workspaceBudgetBytes_` to 256 MiB. Zero limits deny
allocation or work. Horizon, step, dimension and workspace admission precede
large preparation allocations and sampling.
The workspace ledger includes vector metadata, mappings, prepared columns,
carry, numeraires and discounts; strings, payoff evaluators and RNG internals
are excluded. It is not an RSS limit. Preparation query counts describe the
fixed curve evaluations; path generation makes no market-curve queries.
The report separates shared preparation from worker-private normal/path storage,
planned admission from retained capacity, and preparation peaks from steady
storage. Prepared volatility columns have one column per internal left endpoint.
Counts, capacities, clones and simultaneous old/new preparation use checked
arithmetic and are admitted before allocation; zero is a limit, never infinity.

The public facade in `dal-public/src/marketivlocalvol.hpp` exposes
`NewMarketIvLocalVolModelData` and `Dal::InspectMarketIvLocalVolExecution`
with the same settings and records. Convert the factory result explicitly to
`Handle_<ModelData_>` for `ValueByMonteCarlo`. The model owns its source;
passing a standalone surface or a second market is not supported.

### Model pairs for script quote refits

Pass a frozen `Script::PlanMarketIvScriptRefit` result and a zero-based index
into its `rows_` to `Script::BuildMarketIvScriptRefitPair`. Consume one pair
at a time to stay within the plan's workspace reservation. Both directions
start from the original market, shift the selected mid and any bid/ask in
quote units, and export their certified fits on the frozen grid axes.

Each side records its fit status, selected start and change from the base
regime signature. A successful model exposes its source and model identities,
quote snapshot and local-vol grid. A failed side records its stage
(`BUMP`, `FIT`, `GRID` or `MODEL`) and reason. `Status()` returns
`SIDE_FAILED` when either model is missing. For two successful models it
returns `REGIME_CHANGED` if either signature differs from the base, and
`SUCCESS` otherwise. Both successful models are available for paired pricing
in either case. The central slope is empty at model construction.

### Request identity and execution reports

The execution report uses `dal.market-iv-local-vol-execution/1` with 23 fields.
Their fixed order is `schema`, `source_identity`, `model_identity`,
`request_identity`, `evaluation_date`, `requested_max_step`, `resolved_max_step`,
`required_time`, `carry_knots`, `grid_time_knots`, `anchor_count`,
`internal_steps`, `simulation_dimension`, `workers`, `shared_numeric_bytes`,
`per_worker_numeric_bytes`, `planned_numeric_payload_bytes`,
`numeric_payload_bytes`, `planned_workspace_bytes`, `peak_workspace_bytes`,
`prepared_columns`, `prepared_market_queries`, `per_path_market_queries`.
`resolved_max_step` is the largest actual step, zero when there are no steps;
knot counts cover distinct times in `(0,required_time]`. Inspection prepares a
fresh request and includes its hashing cost; it does not read a last-valuation
cache. Existing script diagnostic schemas remain separate.

Its `request_identity` is a `sha256:<64 lower hex>` fingerprint in the
`dal.market-iv-local-vol-request/2` domain, including requests without fixings.
It includes the complete supplied fixing snapshot, even unused history. Each
record is encoded as `[name, ISO date, binary64 day fraction, value]` in snapshot
name/time order. Fractions use the existing JCS shortest round-trip number
encoding, with signed zeros equivalent. This distinguishes subsecond and
adjacent representable timestamps. Product/preparation, model identity,
resolved simulation settings and worker count also enter the request identity.

Source and model identities retain their own version domains. Compare request
fingerprints only within the same schema and with identical native inputs.
Source identities include fitted values and local-volatility grid nodes; native
values that differ across numerical-library or compiler builds can therefore
produce different model and request fingerprints.
C++, Python and Excel expose the same core identity. Python's DateTime
constructor accepts whole seconds; Excel serial conversion can round a day
fraction before it reaches core. Exactly representable times such as noon allow
direct cross-interface comparison. The report remains detached from the model.
Older `/1` request hashes and numerical manifests retain their original
producers. A domain change changes every request hash, including empty fixing
snapshots; it does not itself establish a price or path change, or a new numerical
execution. No cross-version fingerprint, binary ABI or pickle compatibility is
promised; C++ consumers and bindings require matching rebuilds.

[Python](../python/README.md#market-grid-local-volatility-monte-carlo) and
[Excel](../excel/README.md#market-grid-local-volatility-monte-carlo) expose
the same factories, passive valuation and detached diagnostics. Copying these
handles preserves identity; model and typed settings pickle/archive are
unsupported. The independent Black/smile/grid/MC qualification applies to its
frozen fixtures and sampling configurations; the
[qualification method](../methodology/monte-carlo/market-iv-local-vol-validation.md)
defines the separate gates and evidence reuse. Fast interface checks do not
extend that numerical scope. The [core example](../../dal-cpp/examples/models/market_iv_local_vol/)
and [public example](../../dal-public/examples/market_iv_local_vol/) print fit
residuals, identities and explicit smoke tolerances. The
[focused benchmark](../../dal-cpp/benchmarks/script_mc_perf/README.md#market-grid-local-volatility)
separates construction, preparation, whole valuation and comparable flat paths.

## Design references

The standalone surface and flat boundary behavior follow the same broad
separation used by QuantLib's
[fixed local-vol surface](https://github.com/lballabio/QuantLib/blob/master/ql/termstructures/volatility/equityfx/fixedlocalvolsurface.hpp).
The composition remains in DAL's existing Hybrid framework, in the spirit of
DiffFusion's
[composite model](https://github.com/frame-consulting/DiffFusion.jl/blob/main/src/models/hybrid/CompositeModel.jl).
