# DAL Python interface benchmarks

This suite runs 118 workloads through `import dal`, with a coverage entry for every
target in [the C++ benchmark inventory](../../dal-cpp/benchmarks/CMakeLists.txt).
Use a current DAL Python build on a [supported CPython version](../../docs/installation.md)
(3.9–3.14). The third-party comparison lock targets Python 3.13. A package
wheel alone does not establish comparison-backend compatibility. The runner uses the
standard library and NumPy for the independent option integration and tree oracles;
pytest is needed only for its correctness tests.

## Running

With a current wheel or editable installation, run from `dal-python/`:

```bash
python benchmarks/run_benchmarks.py --coverage
python benchmarks/run_benchmarks.py --list
python benchmarks/run_benchmarks.py --smoke --output-dir ../benchmark-results/python-smoke
python benchmarks/run_benchmarks.py --samples 10 --warmups 2 --output-dir ../benchmark-results/python
python benchmarks/run_benchmarks.py --group script_mc_perf --group curve_calibration_perf
python benchmarks/run_benchmarks.py --group rate_risk_perf --filter generic
python benchmarks/run_benchmarks.py --group xva_perf
python benchmarks/run_benchmarks.py --group curve_calibration_perf --filter calibration.generic.
```

`--coverage` does not import DAL. `--list` lists selected case names and exact
workloads using the active DAL environment. Unknown groups, empty selections and
invalid sample counts fail. A group with only indirect/unavailable coverage cannot
be selected for timing.

For a Linux workspace build, configure from the repository root using the same
Python interpreter for CMake and execution:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux \
  -DDAL_BUILD_PYTHON=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build/Release-linux --target _dal --parallel 4
cd dal-python
DAL_NUM_THREADS=4 PYTHONPATH=../build/Release-linux/dal-python \
  python3 -m pytest tests -q
DAL_NUM_THREADS=4 PYTHONPATH=../build/Release-linux/dal-python \
  python3 benchmarks/run_benchmarks.py --output-dir ../benchmark-results/python
```

In PowerShell, select the corresponding build-tree package before running:

```powershell
cd dal-python
$env:PYTHONPATH = (Resolve-Path ../build/Release-windows/dal-python).Path
$env:DAL_NUM_THREADS = "4"
python benchmarks/run_benchmarks.py --smoke
```

Run pytest from `dal-python/` to avoid an old installed `dal/` directory at the
repository root shadowing the selected build. Verify `environment.native_module`
in the JSON report. Build-tree benchmarks can also run with
`-DDAL_PYTHON_BUILD_TESTS=OFF`. An older published wheel may lack required APIs.
The runner reports missing APIs as errors.

## Workload alignment

| Native target            | Python cases | Full workload and timing boundary                                                                                                                          |
|--------------------------|--------------|------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `rng_perf`               | 4            | 100,000 paths × 10 dimensions; Sobol normal fast, normal precise with polish, uniform, and MRG32 normal; fresh generator and output matrix each invocation |
| `script_perf`            | 1            | Same three-year weekly barrier event table; `Product_New` + `Product_DebugJson`, including frontend construction, indexing and JSON serialization          |
| `script_mc_perf`         | 36           | Twelve native-aligned double/AAD cases, sixteen MC comparisons, six market-grid cases and two Frozen LSMC second-order cases                               |
| `curve_calibration_perf` | 33           | 21 native-aligned representation/Jacobian/diagnostic cases, existing multi-curve comparisons/audits, plus actual generic joint calibration at N5/N16       |
| `xccy_perf`              | 12           | Eight native-aligned joint/staged/Jacobian/diagnostic cases plus staged and joint XCCY comparisons at 5/15 quotes per block                                |
| `rate_risk_perf`         | 21           | 120-IRS batch and 240 single-component calls; five-year OIS; 24-XCCY batch; nine quote portfolios; six generic-joint portfolios; 32/256-IRS AAD node DV01  |
| `quote_risk_perf`        | 9            | Single, joint XCCY and staged provenance at N=8/16; additional generic joint provenance at total N=5/10/16                                                 |
| `xva_perf`               | 2            | GSR portfolio xVA with None or FullTradeCube retention, 1,024 paths, four observations and two trades in one netting set                                   |

All these target mappings are marked `partial`: the timed boundary is the Python
interface, and some native-only subcases remain inaccessible. This is not a claim
of full native case parity.

Python simulation and calibration exercise the native AAD engine indirectly.
Set `DAL_AAD_ENGINE=JIT` or `DAL_AAD_ENGINE=AADET` before launching the runner.
Use [jit_perf](../../dal-cpp/benchmarks/jit_perf/README.md) to check kernel
selection and compare compilation time, generated code size and worker memory.

## Second-order Greeks

Run the compiled Frozen LSMC Bermudan put and one-factor GSR swaption through
the Python runner:

```bash
DAL_NUM_THREADS=4 python benchmarks/run_benchmarks.py \
  --filter mc.frozen_lsmc.second_order. --samples 20 --warmups 2 \
  --output-dir ../benchmark-results/frozen-lsmc
```

Both cases use 4,096 training and 4,096 pricing paths in either profile to
preserve the replay references. The runner checks PV, the complete gradient,
the selected second derivatives and their axis order. Each timed public call
prepares the script, trains the policy, replays the common Sobol paths with
that policy frozen, and constructs the structured result. Product, model and
settings construction precede the timer. The harness excludes validation and
result destruction. These cases time DAL only.

The [native paired comparison](../../dal-cpp/benchmarks/tape_perf/README.md)
uses Black–Scholes and a fixed conditional basket with DAL and optional XAD.

`calibration.generic.n5` and `calibration.generic.n16` reuse the existing
three-curve layered generic fixture (2/2/1 and 6/5/5 quotes). Typed spec/options
are built before timing. Every timed call performs
`CalibrateJointMultiCurveBundle`, including the binding's GIL-held input
snapshots and Python/native conversion. Validation checks convergence, residual,
block count and a finite available solver-scaled inverse after the timer;
returned-result destruction is also outside timing under the existing harness.
Provenance and portfolio construction are excluded. Existing `provenance.generic.*`
and `quotes.generic.*` retain their previous timing boundaries.

The native [active interpolation profiles](../../dal-cpp/benchmarks/interp_perf/README.md)
and [Fixings JSON target](../../dal-cpp/benchmarks/json_perf/README.md) provide
separate informational coverage; their kernels are not exposed as supported
Python benchmark calls. They do not expand the nine-target native gate.

The additional six `market_iv_local_vol.*` cases measure complete execution
inspection with 0/1/365 unused noon fixings, conversion of 365 fixing inputs, and
owning carry output with 3/258 rows. They use the fixed 2026-11-16 unit-payment
fixture, MRG32 and the native default settings; setup is outside timing. Carry
output includes the source getter's owning copy and Python list/dict conversion.
Four `compounded_ois.audit.*` cases project prepared 22-column and evaluated
26-column schedules for None-D30 and Lockout-D1825. They share the public audit
driver's calendar, ACT360/ACT365F contract and log-discount curve; preparation and
evaluation occur before timing. Each preflight checks shape, common prefixes,
coordinate bases and detached ownership.

```bash
DAL_NUM_THREADS=1 python benchmarks/run_benchmarks.py --group script_mc_perf --filter market_iv_local_vol. --samples 10 --warmups 2 --output-dir ../benchmark-results/market-grid
DAL_NUM_THREADS=1 python benchmarks/run_benchmarks.py --group curve_calibration_perf --filter compounded_ois.audit. --samples 10 --warmups 2 --output-dir ../benchmark-results/ois-audit
```

These focused rows retain the harness's two warmups, ten raw samples, validation
outside timing and result destruction after each timer. They are not directly
comparable with `timeit` measurements that include destruction and calibrated
inner loops. Sample two rounds of ten alternating fresh processes per side with
distinct output directories, record module/harness hashes, and report noise and
paired support. These focused runs are informational. The scheduled comparison
includes these cases in the full suite. Python traced bytes, native
tracked capacity and whole-process RSS describe separate allocation scopes;
none establishes real Excel OPER/Office conversion cost.

Native-only PWL query microbenchmarks additionally isolate integral reuse at
8/24/64/256 knots in `curve_calibration_perf`.

Native-only log-DF query microbenchmarks use the same 22-node curve and 4,096
permuted dates as `discount_queries`. They cover `LogDF anchor -> 4096 queries`,
`LogDF 4096 queries -> anchor`, `LogDF non-anchor -> 4096 queries`,
`LogDF non-anchor -> same non-anchor`, `LogDF anchor -> anchor`,
`LogDF anchor -> 4096 queries with base`, and
`LogDF non-anchor -> 4096 queries with base`.

`Product_New` only stores events; the timed `Product_DebugJson` call is needed to
execute the native preprocessor/parser. Its indexing and serialization cost is
also included. Python's MRG32 constructor fixes `precise=true`, while the legacy
native MRG32 normal case selects `precise=false`; this policy difference is
recorded rather than treated as equivalent timing. Production-factory
`Default`/`Precise` and 52-dimensional cases are native-only. Monte Carlo settings
have their own [normal precision policy](../../docs/methodology/monte-carlo/sampling.md#monte-carlo-normal-precision).
Sobol precision/polish flags match the native cases.

Native-only scale cases in `rate_risk_perf` cover PV and two-component AAD at
32/256/1,024 IRS with fixed maturity distributions and eight-node curves.
Appended 32/256-IRS cases measure prepared PV, prepared AAD and geometry
construction separately, with complete ordinary/prepared PV and gradient
equality checked before timing. These new native rows are informational when
the base revision lacks them; existing base rows remain gated.

To measure when preparation pays off for Python callers, use the diagnostic
below with a Release package. It checks each price against the comparison
fixture and records raw nanoseconds and binary identity in `results.json`.
The `prepare` row measures creation alone. For 1, 2, 10 and 100 calls, the
`prepared` total includes one fresh preparation and all calls. The `ordinary`
total prices the same trades directly. Each size uses two rounds of ten
samples with alternating order. Use `--size 32` or `--size 256` for a single
portfolio, or `--verify-only` for correctness checks.

```bash
python dal-python/benchmarks/measure_irs_preparation.py \
  --dal-package build/Release-linux/dal-python --output-dir build/irs-preparation
```

The single-curve quote portfolios retain the native N=2/5/16 and 1/120-trade
shapes. Joint XCCY uses five calibrated blocks (domestic discount/forward, foreign
discount/forward, basis), with N=2 or 10 quotes per block and 1/24 trades. Staged
basis portfolios use N=2/5/16 and 1/24 trades. XCCY fixtures use explicit flat
domestic/foreign curves and a deterministic basis quote ladder; the native fixture
generates quotes from sloped curves. XCCY node timing uses the joint calibration
fixture. These are related workloads, not identical native input sets.

Generic joint portfolios use the native three-layered-curve fixture with total
quote widths N=5/10/16 and 100/1,000 IRS. Flat-curve calibration quotes are derived
analytically in Python. Every third position receives fixed on 250,000 notional;
the others pay fixed on 1,000,000. The third curve is a structural-zero trade
dependency. The internal joint-node reference and native preparation/tape counters
are not exposed by Python and are not measured.

`nodes.aad_dv01.t32` and `nodes.aad_dv01.t256` reuse the third-party comparison's
single-curve IRS portfolios. Each native `RateTradeNodeSensitivitiesBatch` invocation
records and propagates reverse AAD, then returns all 21 non-anchor node derivatives
per trade. Conversion to zero-rate DV01 is included in timing. These two cases need
only DAL and the standard library; third-party packages are not needed by the
base/head gate. Their shared adapter and oracle files are included in suite hashes.

The two `xva.gsr.` cases use MRG32 with seed 42 and chunks of 256 paths.
Each times the complete `EvaluateGsrPortfolioXva` call with prebuilt Python
inputs, including native cube allocation and copies into owning Python buffers
when requested. The difference includes the cost of retaining paths in the
engine. Outside timing, both cases compare CVA and DVA with the other policy
and check NumPy views against buffer shapes and data pointers.

Native targets without direct Python kernel timing are listed individually by
`--coverage` and in every report:

| Coverage                          | Native targets                                                                                                                                         |
|-----------------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------|
| Indirect through another workload | `tape_perf`, `jit_perf`, `jacobian_perf`, `interp_perf`, `krylov_perf`, `specialfunctions_perf`, `ycinstrument_perf`, `threadpool_perf`, `stacks_perf` |
| No corresponding bound operation  | `matrix_perf`, `pde_perf`, `json_perf`, `banded_perf`, `cholesky_perf`, `black_perf`, `iv_brent_perf`                                                  |

Additional gaps within covered families include isolated script preprocessing and
parsing, direct BrownianBridge/IRN RNG fills, XCCY precompute/price/reset-aware and
approximate calibration cases, and internal quote-state probes. Matrix storage
conversion and MC call pricing are not substitutes for native matrix arithmetic
or analytic Black/IV kernels.

## Measurement and correctness

Raw fixture data, calibration of risk markets, reference results, and validation
run outside timing. Fresh MC product/model construction and calibration solves
are inside their respective workloads. Risk aggregation reuses immutable provenance and markets;
provenance construction has separate cases. Each case performs an untimed checked
call, then warmups, then measured calls. Validation after every call checks output
shapes, finite results, calibration residuals, matrix-retention policy, tree/compiled
PV and Greek agreement, batch/single node-risk agreement, provenance availability,
passive/quote-risk PV agreement and DV01 units. Vanilla MC also checks an independent
Black-Scholes formula. Unavailable or ineligible results fail the run.

`perf_counter_ns` measures one complete public workload per sample. Python argument
and return conversion are included; inspecting results and destroying the previous
result are excluded. GC remains enabled. No native executable is launched or
timed by this runner. Native initialization occurs before measurements.

Full mode defaults to ten samples and two warmups. Smoke mode uses one sample,
zero warmups, 1,024 RNG paths, 2,048 MC paths, four comparable AAD-risk trades,
and at most two trades in the other portfolio cases; calibration widths remain
intact for the original calibration cases. The additional comparable MC cases use
4,096 paths in smoke mode, and comparable calibrations use two quotes per block.
Workload metadata records actual sizes, even
when a case's stable name contains its full-profile trade count. Smoke timings
must not be compared with full timings. `DAL_NUM_THREADS` defaults to 4 when
unset and must be set before DAL is imported.

Outputs are `results.json` (schema `dal.python-benchmarks/1`) and `summary.md`.
They retain every raw nanosecond sample, minimum/median/maximum, failures, profile,
coverage, Python/platform/CPU identity, thread settings, native-module path and
SHA-256, suite source hashes, checkout SHA/status, and discoverable CMake flags.
The checkout SHA does not prove an installed wheel's source revision. Interrupted
runs retain `status: running`; failed cases have no successful timing row and the
runner exits nonzero. Reusing an output directory replaces its previous report.

Standalone runner measurements are informational. Python and C++ results have
different boundaries and must not be divided into a claimed language overhead
ratio. The scheduled Python gate below compares Python base/head runs separately from
the native nine-target gate. For manual comparisons,
retain separate output directories, use equivalent Release builds and workloads,
record both module hashes, fix thread settings, and interleave repeated processes
on the same quiet machine. Shared-host/WSL noise and a single timing run cannot
establish a regression.

The normal Python pytest suite executes every smoke workload and verifies the
runner's failure handling and the complete CMake target mapping. Adding a native
target without a documented coverage entry fails that inventory check. The
repository's Python 3.9 syntax gate includes benchmark sources.

## CI regression gate

The [Scheduled Benchmarks workflow](../../.github/workflows/benchmarks.yml)
runs on `master` at 06:00 and 18:00 Asia/Shanghai. A manual dispatch with
`mode=scheduled` runs the same suite on the selected revision. The
`Linux benchmarks` job compares that revision (`HEAD`) with its first parent
(`HEAD^1`) independently of push and pull request CI.

Both Release builds use the same CPython 3.13 interpreter, compiler, AAD backend,
native architecture flags and `DAL_NUM_THREADS=4`. The head Python test suite
must pass on the head module. Both modules must pass the head revision's
[benchmark tests](../tests/test_benchmarks.py) before timing. Failures in
the baseline's own historical test suite produce a warning. Its output and
exit status are retained in `python-baseline-tests/`.

The [paired Python gate](../../.github/scripts/check_python_benchmark_regressions.py)
runs the complete head workload suite on **both** native modules. Each fresh process
checks its package and native-extension paths before execution, performs one checked
preflight call and two warmups per case, and records one full-scale sample. Base/head
order alternates on every process pair. Two confirmation rounds each contain ten
pairs: 20 processes per side, with 20 samples for every case on each side. A case
fails only when its head minimum exceeds its base minimum by strictly more than
4% in both rounds **and** at least nine of ten matched process pairs exceed 4%
in each round. A minimum-only signal appears as unconfirmed in the report, so
an unusually fast sample on one side does not become a regression verdict.
Exactly +4% passes.

When the formal Python A/B step fails, CI runs a baseline A/A control and a head
A/A control after the gated comparisons. Each uses the original build and a copy
of its package and CMake cache in a separate build root. The complete suite runs
for two rounds of ten interleaved process pairs per control. The diagnostic checks
both slowdown directions on the same samples and retains the results and raw
reports in `python-baseline-aa` and `python-head-aa`.

Timing imbalances appear in `aa_warnings` with exit code 0. Identity, preflight
or sample validation failures exit 1 with an empty `aa_warnings` list. The formal
A/B gate retains its own verdict and eligible byte-identical native-module retry.
For build isolation, identity checks and report fields, see the
[Python A/A timing controls](../../.codex/references/benchmark-workflow.md#python-aa-timing-controls).

On a Python A/B failure the job also saves both built `dal` packages under
`python-reproduction/` for use with the recorded interpreter, platform and
native CPU flags.

The same head benchmark code and workload metadata must be used for both sides,
including when the base predates this benchmark suite. Every case in the complete
head inventory is measured and gated against the base library. When a base suite
exists, its inventory is also checked: removing or renaming a case fails. New cases must run against both
libraries. A missing base API,
incorrect/ineligible result, unexpected package path, changed binary or suite hash,
different workload/configuration, timeout, or incomplete sample set fails the gate.
The default and scheduled gate runs cover the full inventory. The paired gate
has no smoke mode.

For a focused local comparison, append one or more exact names with
`--case NAME` to the command below. Use the standalone runner's `--list`
to find names. Duplicate or unknown names fail. The full inventory removal
check still runs, and both arms and any identical-binary retry measure only
the selected workloads with unchanged sampling and thresholds. The report
identifies this subset. Omit all selectors to reproduce the full gate.

If a case needs a new API, make the API available in the comparison baseline
before adding the case to the timed inventory. Otherwise the head suite can
fail against the first parent before collecting samples. Check `worker.log`
for the missing attribute when the report says `Python benchmark worker exited`.

To reproduce it after creating two independent, equivalently configured workspace
Release builds with `DAL_BUILD_PYTHON=ON` and the same `Python3_EXECUTABLE`, run from
the head source checkout:

```bash
DAL_NUM_THREADS=4 python3 .github/scripts/check_python_benchmark_regressions.py \
  --base-source /path/to/base-source \
  --head-source . \
  --base-root /path/to/base-build \
  --head-root /path/to/head-build \
  --output-dir benchmark-results/python-paired \
  --samples 10 --confirmation-rounds 2 --threshold-percent 4 --retry-identical-binaries
```

The build-root arguments identify the CMake workspace roots, whose Python packages
are under `dal-python/`; do not pass installed/staged packages. The gate validates
Release configuration, matching compiler/options, and each build's source directory.
Source commit IDs, build configuration, native module paths/hashes, suite hashes,
raw timings, per-round minima and deltas are retained in
`results.json` (`dal.python-performance-gate/1`). Every worker has a `raw/NN-side/`
directory containing its normal runner reports and captured output. Errors still
produce a failing gate report; interrupted runs retain `status: running`.

The job appends the comparison to the GitHub Actions summary and uploads all Python
evidence inside the existing `benchmark-linux-*` artifact for 30 days, including on
failure. The scheduled Linux job requires both comparisons to pass.
Only Linux runs the paired Python performance gate.

## Third-party comparison

For a focused comparison on identical payment schedules, see
[coupon payments](#coupon-payments) and the [worked example (中文)](../../docs/valuation-comparisons.zh-CN.md).

The `Linux benchmarks` job also runs 43 workloads against DAL,
QuantLib-Python and rateslib. Every supported backend/case pair must execute and pass
its independent oracle. Only declared unsupported capabilities are reported as
`unsupported` with a reason and no timings: rateslib equity MC and GSR
swaption, and QuantLib simultaneous joint calibration. This gives 43 DAL,
39 QuantLib and 25 rateslib measured cases. InFine is not part of the Python
backend inventory; it is measured only in the separate native curve suite.
Missing dependencies, incorrect results, incomplete reports, changed
workloads/binaries or process timeouts fail the scheduled benchmark job.
Relative speed is reported without an absolute competitor speed threshold; the
separate base/head gate still enforces the 4% DAL regression rule.

The comparison uses CPython 3.13 and a Release DAL build. Benchmark-only dependencies
and their transitive dependencies are version/hash locked in
[`requirements-comparisons.txt`](requirements-comparisons.txt). The
[`QuantLib-Python` compatibility package](https://pypi.org/project/QuantLib-Python/)
is pinned to 1.18, its actual `QuantLib` dependency to 1.43, and `rateslib` to 2.7.1.
These packages are not added to DAL's wheel requirements. Rateslib has its own
[licence terms](https://rateslib.com/licence), including commercial/evaluation
licensing requirements; its licence notice remains visible in worker logs.

### Regenerating the pin file

`requirements-comparisons.txt` is generated from
[`requirements-comparisons.in`](requirements-comparisons.in) and installed with
`--require-hashes`, so it must be regenerated whenever the `.in` file changes
(new or upgraded comparison dependencies) or when intentionally bumping the
locked versions. Run from the repository root:

```bash
uv pip compile dal-python/benchmarks/requirements-comparisons.in \
  --python-version 3.13 --generate-hashes \
  --output-file dal-python/benchmarks/requirements-comparisons.txt
```

Commit the regenerated file together with the `.in` change. CI installs the
lockfile verbatim and does not compare it against the `.in` file, so keeping
the two in sync is the contributor's responsibility — a stale lockfile passes
CI unchanged until a yanked or re-hashed package breaks `--require-hashes`.

Run from the repository root, with the same interpreter used to build DAL:

```bash
uv pip install --require-hashes -r dal-python/benchmarks/requirements-comparisons.txt
PYTHONPATH="$PWD/build/Release-linux/dal-python" \
  python -m pytest dal-python/benchmarks/tests -q
python dal-python/benchmarks/run_comparisons.py \
  --dal-package build/Release-linux/dal-python \
  --output-dir benchmark-results/python-third-party \
  --samples 10 --rounds 2
```

The output directory must be new, so an old successful report cannot satisfy a
failed run. `--smoke` uses four queries/trades, 4,096 MC pricing paths (plus 2,048
separate training paths for early exercise), two calibration
quotes per block and one process per backend for
local correctness checks; CI always uses full sizes and at least two rounds of ten
fresh processes per backend. Backend order rotates for each sample and reverses
on the second round. Each process performs a checked preflight, two warmups, then
one measured invocation per case. Imports, fixture construction, reference values,
validation and returned-float-list destruction are outside timing. Instrument
construction/destruction is timed in the explicit cold cases, MC option cases and
calibration cases. GC stays enabled, DAL uses
four threads, and OMP/OpenBLAS/MKL use one thread.

For a focused native discount-factor query comparison across DAL, QuantLib and
InFine, use the native controller:

```bash
python dal-python/benchmarks/run_native_queries.py \
  --native-worker build/Release-native-queries/dal-cpp/benchmarks/native_query_comparison/native_query_comparison \
  --native-build-root build/Release-native-queries \
  --quantlib-build-root benchmark-results/quantlib-build \
  --quantlib-source benchmark-results/quantlib-source \
  --infine-build benchmark-results/infine-build \
  --output-dir benchmark-results/native-query-comparison \
  --case discount_queries \
  --samples 10 --rounds 2
```

Omitting `--case` in the native controller selects only `discount_queries`.
Omitting `--backends` and `--case` in the Python API comparison retains its
three-backend, 43-case suite. Repeat `--case` to select additional cases in
either controller. Filtering never relaxes numerical oracle or evidence checks.

### Native-only InFine worker

InFine is not a Python comparison backend. Its pinned C# worker is used only by
the native controller and native integration tests. The
[InFine source](https://github.com/infineco/quant-finance-library/tree/514ffe83b9ef8be0a29578c6f190b390267facf7)
is fixed at `514ffe83b9ef8be0a29578c6f190b390267facf7`. Install the x64 .NET
SDK **8.0.426**, then prepare it from the repository root:

```bash
git clone https://github.com/infineco/quant-finance-library.git benchmark-results/infine-source
git -C benchmark-results/infine-source checkout --detach 514ffe83b9ef8be0a29578c6f190b390267facf7
python dal-python/benchmarks/prepare_infine.py \
  --source benchmark-results/infine-source \
  --output benchmark-results/infine-build
```

The helper requires a clean pinned checkout and locked NuGet dependencies from
[`infine/packages.lock.json`](infine/packages.lock.json). The manifest records
source, adapter, binary, SDK, and runtime hashes. Workers reject changed
adapters, libraries, or runtimes. `DAL_INFINE_BUILD` enables the real native
integration tests; pass the same directory explicitly through `--infine-build`
to the native controller. It is not an argument to `run_comparisons.py`.

The native C# timer includes valuation, required setup, and managed array
creation. Process startup, JSON, Python communication, and oracle checks stay
outside timing. InFine host execution is sequential, tiered compilation is
disabled, and GC remains enabled. Current native coverage is discount querying
and single/staged curve calibration; MC, GSR, joint, and XCCY are not claimed by
this curve suite.

To intentionally update NuGet resolution, use the pinned source and SDK and run
`dotnet restore infine/Dal.Infine.Benchmarks.csproj` from this directory with
`-p:QflSource=/absolute/path/to/source -p:UpdateInfineLock=true` and an external
`--artifacts-path`. Review and commit the regenerated lock, then create a new
published worker with `prepare_infine.py`.

### Native C++/.NET curve comparisons

The native `discount_queries` and five-case curve suite reports are separate
from the Python API comparison above. DAL and QuantLib call C++ curves directly;
InFine calls its C# curve directly. No Python backend is imported by the native
controller. Python only creates shared fixtures, rotates fresh processes, and
aggregates native reports. Single-case outputs use
`dal.native-query-comparison/1` or `dal.native-calibration-comparison/1`; the
multi-case suite uses `dal.native-curve-comparison/1`, not
`dal.python-comparisons/8`.

The opt-in `DAL_CPP_BUILD_NATIVE_COMPARISONS` option defaults to `OFF`, so an
ordinary DAL configuration does not search for QuantLib. When enabled, it
requires `DAL_CPP_BUILD_BENCHMARKS=ON` and an exact QuantLib 1.43 CMake package.
The native worker is not part of the ordinary benchmark inventory or the
nine-target regression gate.

The acceptance source is QuantLib v1.43 commit
`6b57206e04598f092efee66e3b367efc84771995` (the commit peeled from the
annotated tag). QuantLib requires Boost headers. On Ubuntu, the following local
Boost 1.83 preparation needs no sudo or system package installation. The native
controller requires this checkout through `--quantlib-source` and verifies the
pinned commit and clean worktree before and after sampling. Run all commands
from the repository root:

```bash
mkdir -p benchmark-results/tools/boost-deb benchmark-results/tools/boost
(cd benchmark-results/tools/boost-deb && apt-get download libboost1.83-dev)
dpkg-deb -x benchmark-results/tools/boost-deb/*.deb benchmark-results/tools/boost

git clone --depth 1 --branch v1.43 https://github.com/lballabio/QuantLib.git \
  benchmark-results/quantlib-source
git -C benchmark-results/quantlib-source checkout --detach \
  6b57206e04598f092efee66e3b367efc84771995

cmake -S benchmark-results/quantlib-source -B benchmark-results/quantlib-build \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
  -DQL_BUILD_EXAMPLES=OFF -DQL_BUILD_TEST_SUITE=OFF \
  -DQL_INSTALL_BENCHMARK=OFF -DQL_INSTALL_EXAMPLES=OFF \
  -DQL_INSTALL_TEST_SUITE=OFF \
  -DBoost_NO_BOOST_CMAKE=ON -DBoost_NO_SYSTEM_PATHS=ON \
  -DBoost_ROOT="$PWD/benchmark-results/tools/boost/usr" \
  -DCMAKE_INSTALL_PREFIX="$PWD/benchmark-results/quantlib-install"
cmake --build benchmark-results/quantlib-build --target install --parallel 12
```

An existing Boost installation can be used instead by omitting the local
extraction and the two `Boost_NO_*`/`Boost_ROOT` options. Prepare the pinned
InFine worker as described above, then configure and build the native DAL worker:

```bash
cmake --preset=Release-linux -S . -B build/Release-native-queries \
  -DDAL_CPP_BUILD_BENCHMARKS=ON -DDAL_CPP_BUILD_NATIVE_COMPARISONS=ON \
  -DQuantLib_DIR="$PWD/benchmark-results/quantlib-install/lib/cmake/QuantLib" \
  -DDAL_BUILD_PUBLIC=OFF -DDAL_BUILD_PYTHON=OFF -DDAL_BUILD_EXCEL=OFF \
  -DDAL_BUILD_EXCEL_PORTABLE_TESTS=OFF
cmake --build build/Release-native-queries \
  --target native_query_comparison --parallel 12
```

Run the native acceptance comparison with ten fresh processes per backend in
each of two rounds:

```bash
python dal-python/benchmarks/run_native_queries.py \
  --native-worker build/Release-native-queries/dal-cpp/benchmarks/native_query_comparison/native_query_comparison \
  --native-build-root build/Release-native-queries \
  --quantlib-build-root benchmark-results/quantlib-build \
  --quantlib-source benchmark-results/quantlib-source \
  --infine-build benchmark-results/infine-build \
  --output-dir benchmark-results/native-cxx-query-comparison \
  --samples 10 --rounds 2
```

Before sampling, the controller clean-first rebuilds the QuantLib install and
native DAL worker, verifies their source and install identities, and records the
QuantLib library hash. Build time is outside the native timers.
Both clean-first builds use `CMAKE_BUILD_PARALLEL_LEVEL` when set to a positive
integer, defaulting to two concurrent compiler jobs. The scheduled Linux job
uses the same two-job limit for its initial native builds and controller rebuilds.
The two portable comparison builds share a fresh ccache directory in the
runner's temporary storage. The compiler launcher hashes compiler contents
and rechecks preprocessed input on each compile. CMake recreates the
libraries and links the worker again. The cache stays within the job.
Both CPU-tuned DAL builds for paired measurements run without ccache.

Backend order rotates and reverses in the second round. Each process performs
three checked warmups, then one native sample. `DAL_NUM_THREADS`, OMP, OpenBLAS,
and MKL are set to one thread. The output directory must be new.

DAL C++ and QuantLib C++ call native curves directly; InFine C# calls its native
.NET curve directly. Python/JSON/IPC/startup are outside timing. Curve and query
container construction is also outside timing, while native array/vector creation
is included. Every warmup and measured result is checked against all 4,096
independent reference values before a successful report can be written.

Reports retain raw native durations and values, binary/source hashes, CMake and
compiler settings, QuantLib/Boost versions, InFine runtime identity, Git identity,
and backend order. A clean DAL checkout is required, and both DAL and QuantLib
Git identities are rechecked before a report can pass. The CMake home directory
must resolve to that DAL checkout, and algorithm implementation sources are
hashed as well. Ratios are informational rather than a performance gate. C++
and .NET remain different runtimes; these native ratios and the Python API ratios
answer different questions and must not be used interchangeably.

Set `DAL_NATIVE_QUERY_WORKER` to the worker path and `DAL_INFINE_BUILD` to the
published InFine directory to enable the real native integration tests in
`tests/test_native_queries.py`.

#### Native single and staged calibration suites

`--case` defaults to `discount_queries`. The complete curve suite adds
`calibration_single_5`, `calibration_single_15`,
`calibration_multi_staged_5`, and `calibration_multi_staged_15`. Single cases
solve one curve with 5 or 15 annual IRS and emit 10 or 30 DFs. Staged cases
solve USD discounting and then USD forwarding with the solved discount curve,
emitting 20 or 60 DFs in discount-then-forward order.

DAL uses analytic Jacobian mode, tolerance `1e-12`, fit tolerance `1e-10`,
initial guess `0.025`, and no optional Jacobian/inverse diagnostics. QuantLib
uses `PiecewiseYieldCurve<Discount, LogLinear>` with bootstrap accuracy `1e-12`
and the staged exogenous discount handle. InFine uses native Brent log-linear
bootstraps with tolerance `1e-12` and its staged `ForecastInstrument` wrapper.
These are different algorithms and initial states, not claims of identical
iterations or equal accuracy-cost tradeoffs.

Every timed invocation constructs fresh instruments and initial curves, solves,
converts every DF, and creates the native output array/vector. Raw quote
generation, the independent oracle, Python, JSON, IPC, startup, and result
validation are outside timing. InFine's adapter parses quote arrays and query
dates before entering its native calibration lambda; its builders, swaps, solves,
and DF conversion remain inside timing. Every result is checked with `2e-8`
absolute and `1e-10` relative tolerance.

After changing the C# adapter, publish a new worker so its manifest matches the
updated source. Then run the complete five-case suite:

```bash
python dal-python/benchmarks/prepare_infine.py \
  --source benchmark-results/infine-source \
  --output benchmark-results/infine-build-native-calibration \
  --dotnet benchmark-results/tools/dotnet/dotnet

python dal-python/benchmarks/run_native_queries.py \
  --native-worker build/Release-native-queries/dal-cpp/benchmarks/native_query_comparison/native_query_comparison \
  --native-build-root build/Release-native-queries \
  --quantlib-build-root benchmark-results/quantlib-build \
  --quantlib-source benchmark-results/quantlib-source \
  --infine-build benchmark-results/infine-build-native-calibration \
  --output-dir benchmark-results/native-curve-suite \
  --case discount_queries \
  --case calibration_single_5 \
  --case calibration_single_15 \
  --case calibration_multi_staged_5 \
  --case calibration_multi_staged_15 \
  --samples 10 --rounds 2
```

The suite uses `dal.native-curve-comparison/1`, keeps per-case evidence and
provenance, and includes 300 worker invocations and 252,960 validated values.
`--summary-file <path>` appends a standalone case summary or, for a multi-case
run, only the merged suite summary. The scheduled Linux workflow uses this to
show the native table in the GitHub Actions step summary. Single-case schemas
remain unchanged. Joint and XCCY calibrations are outside this entry point.

### Coupon payments

Pass any combination of these optional selectors to either comparison
controller. The scheduled Python inventory and default native query stay
unchanged. A full case returns 4,096 values. Python smoke runs return four.

| Selector | Discount factors per result | Output |
| --- | --- | --- |
| `--case known_payment_pv` | Payment | 91 times the payment discount factor |
| `--case term_coupon_pv` | Start, end, payment | Simple unit-notional forward coupon paid two days after accrual ends |
| `--case term_coupon_delay_change` | Start, end, payment | Delayed coupon PV less the same coupon paid at accrual end |

Use the log-linear USD discount curve below. Accrual starts
`1 + (1777 * i) % 7500` days after the anchor for zero-based row `i`.
Add 91 calendar days to get the end and two more to get the payment date.
The payment lag overrides the zero-lag IRS convention. All dates are
unadjusted. A simple ACT/365F forward times accrual equals `D(start)/D(end) - 1`.
The oracle starts with `D(start) - D(end)` and discounts from end to payment.
Every output is checked with absolute tolerance 2e-12 and relative tolerance 1e-10.

The timed operation includes discount calls on prepared curves, arithmetic
and output allocation. Python includes intermediate lists of discount factors.
C++ and C# call the curves inside their own payout loops. Compare within
each controller. The [step-by-step guide](../../docs/valuation-comparisons.zh-CN.md)
includes both command lines, first-row results and further selectors for
recalibration, scenario pricing and Bermudan exercise.

### Discount and IRS pricing

| Case                | Full workload                                                   |
|---------------------|-----------------------------------------------------------------|
| `discount_queries`  | 4,096 distinct, permuted dates on a 22-node log-linear DF curve |
| `irs_pv_32`         | Price 32 forward-starting IRS, returning one PV per trade       |
| `irs_pv_256`        | Price 256 forward-starting IRS, returning one PV per trade      |
| `irs_dv01_32`       | Reprice 32 IRS on two prepared parallel-shifted zero curves     |
| `irs_dv01_256`      | Reprice 256 IRS on two prepared parallel-shifted zero curves    |
| `irs_node_dv01_32`  | Compute 21 zero-rate node DV01 buckets for each of 32 IRS       |
| `irs_node_dv01_256` | Compute 21 zero-rate node DV01 buckets for each of 256 IRS      |

The seven cases above retain their original order and timing boundaries. Six
additional cases at 32 and 256 trades distinguish repeated pricing costs:

- `irs_prepared_pv_*`: instruments and DAL `PreparedRateTrades_` geometry are
  prepared before timing; each invocation returns every trade PV.
- `irs_market_update_pv_*`: reuse instruments, price prebuilt +1bp then -1bp
  markets, and return the full up vector followed by the full down vector.
  QuantLib relinking and observer notifications are inside timing; switching
  curves invalidates floating-coupon caches on each leg of every invocation.
- `irs_cold_pv_*`: construct and destroy native trades/instruments from the same
  raw term dictionaries inside timing. Curves and markets are built before
  timing for all backends. This includes DAL term conversion and schedule
  construction as well as the equivalent third-party instrument construction.

Update cases represent two portfolio valuations; divide by two only when
reporting an explicitly labelled cost per valuation. All new cases check their
complete returned vectors against the independent oracle on every invocation.

The thirteen discount/IRS cases use valuation date 2025-01-15, USD, ACT/365F, annual fixed and IBOR legs,
unadjusted dates, no holidays, zero fixing/payment lag, and the same discount and
forecast curve. Trades start in 2026, mature over 2028–2045, and alternate payer
and receiver directions with varying positive notionals and coupons. The common
oracle independently computes the fixed coupon annuity and telescoping floating
leg from log-linear discount factors. Query tolerance is 2e-12 absolute; PV/parallel
DV01 tolerance is 2e-7 USD absolute; node DV01 tolerance is 2e-6 USD/bp absolute
to accommodate finite-difference truncation and cancellation. All use 1e-10 relative
tolerance. The node oracle differentiates those cashflows analytically, including
interpolation weights; tests also check off-node dates against independent bumps.

Parallel `irs_dv01_*` is `(PV(zero + 1bp) - PV(zero - 1bp)) / 2`, with the same
decimal-rate shift applied to both discounting and forecasting. It measures finite-difference
parallel zero-curve risk. Node `irs_node_dv01_*` returns `dPV/dzero_i * 1e-4`
for each non-anchor curve node, ordered by trade then node date. Both discounting
and forecasting consume the same active curve, so each bucket includes both effects.
These are curve-node derivatives, not calibrated quote-space risk.

DAL uses native reverse AAD through `RateTradeNodeSensitivitiesBatch`; log-DF
gradients are scaled by `-time_i * 1e-4`. Rateslib uses
[forward AD with Dual numbers](https://rateslib.com/py/en/2.0.x/u_dual.html)
(`ad=1` and `rateslib.dual.gradient`), scaling DF gradients by
`-time_i * DF_i * 1e-4`. The pinned QuantLib adapter uses central finite differences
with a 1e-6 decimal zero-rate step (0.01bp), scaled to USD/bp. It relinks and reprices
each of the 42 prepared shifted curves. QuantLib's finite-difference reference and
rateslib's forward AD are explicitly labelled separately from DAL's reverse AAD
in every raw result and summary; timings compare available algorithms as well as APIs.

Curve/trade construction is excluded. DAL tape recording and reverse propagation,
rateslib active pricing and gradient extraction, QuantLib relinking and repricing,
and bucket conversion are timed. Numeric oracle validation runs outside timing;
shape, eligibility and AD-type guards during conversion reject unsupported results.
Every invocation recalculates risk. The base/head 4% gate measures these DAL AAD
workloads too.

### Monte Carlo options

Eight `mc_{vanilla,barrier}_{price,greeks}_{16384,65536}` cases use native DAL
and QuantLib Monte Carlo under Black-Scholes. Spot and strike are 100,
volatility is 20%, the continuous rate is 3%, and dividend yield is 1%. Valuation
is 2025-01-15 and maturity is 364 days later, with ACT/365F time. The up-and-out call
has barrier 130, zero rebate and exactly 52 weekly observations including maturity.
QuantLib's [`MCBarrierEngine`](https://github.com/lballabio/QuantLib/blob/master/ql/pricingengines/barrier/mcbarrierengine.hpp)
uses `isBiased=True` to select discrete monitoring; its default continuous-barrier
correction would price a different payoff.

All use Sobol with no Brownian bridge or antithetics. DAL restarts at initial
point 0; QuantLib uses fixed seed 42, since seed 0 can randomize high-dimensional
direction initialization. Streams need not coincide between libraries. Product,
model and engine construction, preprocessing, simulation and conversion are timed
on every invocation, preventing cached NPV or reuse of a completed simulation.

Greek cases return `[PV, Delta, Vega, Rho]`, with sensitivities per unit spot,
decimal volatility and decimal rate. DAL vanilla uses reverse AAD. QuantLib
vanilla and all discrete-barrier engines use central differences with common
random numbers, with bumps of 1 spot unit, 0.01 volatility and 0.01 rate. The
barrier reference uses the same finite bumps. Hard barrier indicators are not
treated as having a valid naive pathwise derivative. Gamma and Theta are not
included in these first-order Greek workloads; the original DAL smoothed-AAD
barrier cases remain separate.

An analytic Black-Scholes oracle checks vanilla results. The discrete-barrier
oracle integrates Gaussian log-price transitions at every observation and handles
the final truncated call expectation analytically. Its 256/384-point convergence
is tested independently of either MC implementation. At 16,384 paths, absolute
`[PV, Delta, Vega, Rho]` tolerances are `[0.08, 0.01, 0.5, 0.5]` for vanilla and
`[0.25, 0.05, 3, 4]` for the barrier, scaled by `sqrt(16384 / paths)`. These are
explicit MC accuracy bounds, not deterministic equality or equal-error-cost
comparisons. Full output widths, finite values and each Greek are checked. The
JSON conventions and workload records retain path counts, bumps and methods.

### Bermudan and American Monte Carlo

Eight `mc_{bermudan,american}_{price,greeks}_{16384,65536}` cases compare the
native LSM engines on puts with spot/strike 100, volatility 20%, continuous rate
5%, zero dividends and ACT/365F time. Maturity is 546 days after 2025-01-15.
Bermudan exercise is every 91 days (six dates); the American approximation uses
every seven days (78 dates). Both include maturity. The American rows therefore
measure a weekly approximation, not continuous exercise.

Training uses **M = 16,384** paths independently of **N = 16,384 or 65,536**
pricing paths. The workload's `training_paths` field is passed separately to
both backends; smoke uses M = 2,048 and N = 4,096. DAL takes the first M Sobol
points for training and the following N points for pricing. These are disjoint
blocks, not independently randomized samples. QuantLib uses pseudorandom streams
with explicit calibration seed 43 and pricing seed 42. Changing a Sobol seed
does not generally separate its calibration and pricing paths, as documented in
QuantLib's pinned
[`MCLongstaffSchwartzEngine`](https://github.com/lballabio/QuantLib/blob/v1.43/ql/pricingengines/mclongstaffschwartzengine.hpp).
Neither backend uses Brownian bridge, antithetics or control variates here.

Both use degree-three monomials, but DAL normalizes spot from the training sample
and QuantLib scales spot by strike; their linear regression solvers differ.
QuantLib's
[`AmericanPathPricer`](https://github.com/lballabio/QuantLib/blob/v1.43/ql/pricingengines/vanilla/mcamericanengine.cpp)
adds the payoff as another basis column. For in-the-money puts it is linearly
dependent on the constant and spot columns; the two regression matrices are
therefore not identical despite spanning the same cubic polynomial space.
QuantLib's
[`MCAmericanEngine`](https://github.com/lballabio/QuantLib/blob/v1.43/ql/pricingengines/vanilla/mcamericanengine.hpp)
also accepts Bermudan exercise and permits exercise at every simulation grid
point. The equally spaced Bermudan dates and exactly six time steps avoid
introducing extra exercise opportunities. The American grid uses exactly 78 steps.

Both Greek backends use central differences with common random numbers and
bumps of 1 spot unit, 0.01 volatility and 0.01 rate. Each bumped valuation fits
a fresh policy. DAL's frozen-policy AAD estimates a different derivative and is
not used in these comparison rows; it remains covered by the native AAD examples
and tests. Every invocation times product/model/engine construction, preprocessing,
training, pricing and conversion; a Greek row includes seven complete valuations.
Equal path budgets do not imply equal accuracy or equal-error timing ratios.

Both benchmark references call DAL's public early-exercise PDE binding with
explicit fully implicit settings (`theta=1`, no Rannacher damping). The fine
grid has 2,401 uniform spot nodes from 0 to 400 and requests four ordinary time
steps per calendar day; the shared helper multiplies this density by eight,
giving at least 32 ordinary steps per day. The coarse grid has 1,201 nodes and
requests two ordinary steps per day, giving at least 16 after the same refinement.
This refinement passes the original price/Greek convergence bounds;
the original dense CN request fails the native strict linear-error check, so its
failure is not bypassed or its tolerance relaxed. The driver explicitly allows up to one million steps,
ten billion work units, 1 GiB numeric payload and 512 MiB workspace. Exercise is
projected only on each workload's matching Bermudan or weekly
American dates; the American reference therefore prices the same discrete
approximation as the MC engines. Exact calendar dates use ACT/365, and each
market's returned solution grid is cached for spot bumps. The RQMC and policy
sensitivity drivers use the same public binding; their steps-per-interval option
is mapped to a global density that meets eight times every requested interval minimum.
Tests compare these fine and coarse grids across the price and Greek bumps,
check the European limit against Black-Scholes,
and cross-check the price against a sixteen-step-per-day CRR tree. The
reference Greeks use the same finite bumps as the MC engines. Absolute
`[PV, Delta, Vega, Rho]` bounds are
`[0.25, 0.02, 1, 1.5] * sqrt(16384/N) + [0.05, 0.01, 0.5, 1] * sqrt(16384/M)`.
The training term retains an allowance for policy error when N increases.
The refinement is a benchmark configuration, not a general accuracy guarantee;
execution budgets do not set numerical precision.
These empirical accuracy bounds are not confidence intervals. Tests also reject
perturbed outputs and verify separate calibration/pricing settings and fresh fits.

The timing table shows actual N and M (including reduced smoke sizes). A second
table shows DAL/QuantLib values and the discrete-exercise PDE reference; Greek
rows show `[PV, Delta, Vega, Rho]`. Values shown are from each round's first
checked sample, while every sample is validated and retained in worker JSON.
Rateslib has no corresponding equity MC engine and is explicitly unsupported.

### Curve calibration

Ten `calibration_{single,multi_staged,multi_joint,xccy_staged,xccy_joint}_{5,15}`
cases calibrate non-flat markets at 5 or 15 annual quotes per block. Each curve has
annual log-linear DF pillars and a fixed unit anchor. Synthetic quotes come from
independent scalar annual IRS and fixed-notional USD/EUR XCCY cashflows, with
ACT/365F, no holidays or adjustments, and zero fixing/payment/settlement lag.
Each library constructs fresh instruments and initial curves, solves, and returns
every solved annual node and midpoint DF inside timing. Raw quotes and the oracle
are outside timing. The DF tolerance is 2e-8 absolute plus 1e-10 relative; a solver
success flag alone cannot pass the comparison.

- `single` solves a USD discount curve from annual fixed/float swaps.
- `multi_staged` solves USD discount then forward curves, using the solved
  discount curve in the second stage. DAL calls its public single-curve solver
  twice with optional Jacobian/inverse retention disabled.
- `multi_joint` solves both USD curves simultaneously, using DAL's joint API or
  rateslib's AD [`Solver`](https://rateslib.com/py/en/latest/c_solver.html).
- `xccy_staged` solves EUR discounting under USD collateral against fixed USD/EUR
  domestic discount and forecast curves. XCCY swaps exchange both principals and
  carry spread on the EUR leg, with USD per EUR spot 1.10. DAL's basis DF is
  converted as `EUR domestic DF / basis DF` before comparison. Its piecewise
  constant forward intervals reproduce the common log-linear DF curve exactly.
- `xccy_joint` solves all five discount/forecast/cross-currency blocks together
  using DAL's joint XCCY solver and rateslib's Solver/FXForwards/XCS APIs.

QuantLib uses fresh log-linear discount bootstraps and constant-notional XCCY basis
rate helpers for supported staged cases. Its Python API has no matching
simultaneous joint solver, so those four rows are explicitly unsupported. DAL's
optional final Jacobian and inverse retention is disabled; rateslib retains its
public solver AD state and status output. These comparisons include differences
between the available numerical methods. Supported solver failures remain errors.

For discount queries, DAL evaluates the curve directly. The
[DAL adapter](dal_comparisons/dal_adapter.py) uses `PriceRateTrades` for ordinary
and cold IRS pricing and parallel DV01, `PreparedRateTrades_Get_Prices` for
prepared and market-update pricing, and `RateTradeNodeSensitivitiesBatch` for
node DV01. QuantLib and rateslib price instrument lists.
All adapters return floats in input order,
including conversion cost. QuantLib's
`recalculate()` forces every NPV invocation to run its pricing engine. Rateslib's
public `curve_caching` setting is disabled, so discount queries measure interpolation
rather than cached date lookups, and `ad=0` selects passive pricing outside the
node-risk cases. QuantLib keeps its constructed schedules/coupons; DAL's public batch
call owns its internal preparation. On unchanged markets, QuantLib's floating
coupons may retain cached rates even after the swap's `recalculate()`;
DAL prepared pricing reevaluates rates and discount factors. The market-update
case explicitly measures invalidation and fresh pricing. These are comparisons
of the available APIs, not isolated identical native kernels.

### GSR swap and swaption

Four cases reproduce the [GSR example](../examples/014.gsr_swap_swaption.py) on
2026-09-28 with unit notional, a 2.5% continuously compounded input OIS curve,
`g = 0.02`, `H = 1`, a 3% fixed strike, and a one-year forward start:

| Case                           | Timed operation                                                                      | Backends                |
|--------------------------------|--------------------------------------------------------------------------------------|-------------------------|
| `gsr_swap_reused_cashflows_32` | Price 32 standard IRS trades with cashflows and instruments prepared before timing   | DAL, QuantLib, rateslib |
| `gsr_swap_fresh_cashflows_32`  | Price the same 32 IRS trades while rebuilding cashflows or instruments inside timing | DAL, QuantLib, rateslib |
| `gsr_swaption_price_65536`     | Reprice the European option with 65,536 Sobol paths in each MC backend               | DAL, QuantLib           |
| `gsr_swaption_gaussian1d_128`  | DAL's 65,536-path MC and QuantLib's 128-point Gaussian1d integration                 | DAL, QuantLib           |

Smoke mode uses four swaps and 4,096 Monte Carlo paths for each MC backend.
The underlying swap pays floating quarterly ACT/360 and fixed semiannually
on 30/360. Curves, DAL scripts, and short-rate models are built before timing.
Reused-swap mode prepares DAL `PreparedRateTrades_`, QuantLib `VanillaSwap`
objects, and rateslib `IRS` objects before timing. Fresh-swap mode calls DAL
`PriceRateTrades`, constructs each QuantLib swap, or constructs each rateslib
IRS during timing; raw trade terms and the curve are prepared beforehand.
QuantLib `recalculate()` forces its reused swap's pricing engine to run, but
unchanged floating coupons may keep cached rates. Each MC invocation restarts
its Sobol stream and generates all paths. The
static swap oracle is the discount-curve cashflow identity. The swaption oracle
integrates the GSR exercise payoff analytically under the expiry-forward
Gaussian measure; it does not use either backend's price. Static prices must
agree within `1e-10` per unit notional. The swaption bound is `2e-4` for MC
and `5e-6` for QuantLib Gaussian1d integration.

QuantLib uses its [`Gsr` model](https://github.com/lballabio/QuantLib/blob/master/ql/models/shortrate/onefactormodels/gsr.cpp)
with zero mean reversion and 2% state volatility. Its Python bindings expose
the Gsr state process and Sobol path generator, but no GSR swaption MC pricing
engine. The adapter drives one-step Gsr paths through the QuantLib generator,
then calls QuantLib bond and numeraire methods for each path. Under this
single-curve fixture, the floating leg telescopes to one minus the final
discount bond; the fixed coupon amounts come from a standard QuantLib swap.
The terminal-measure payoff is divided by the expiry numeraire and multiplied
by the initial numeraire. This is the DAL script's cash exercise value.
QuantLib's path payoff is assembled in Python, so Python/SWIG calls are part
of its measured MC cost; this is an API-level comparison, not a comparison of
two native C++ MC kernels. The Sobol implementations may draw different
sequences even with the same path budget.
The Gaussian1d case restores QuantLib's deterministic
[`Gaussian1dSwaptionEngine`](https://github.com/lballabio/QuantLib/blob/master/ql/pricingengines/swaption/gaussian1dswaptionengine.cpp)
with 128 integration points. DAL repeats its MC valuation as a common price
baseline in that row; the `Pricing N` column is DAL's path count, not the
QuantLib integration-point count.
[rateslib's IRS](https://rateslib.com/py/en/2.7.x/api/rateslib.instruments.IRS.html)
matches the static swap; its [swaption API](https://rateslib.com/py/en/2.7.x/api/rateslib.instruments.IRSCall.html)
uses implied volatility models rather than a GSR short-rate process, so that
cell is explicitly unsupported. Static IRS pricing is deterministic on all
backends. The two swap rows retain the effect of cashflow preparation and
instrument construction. Timings are reported as informational API comparisons.
Rateslib's 30E/360 and DAL's 30/360 fixed coupons are both exactly 0.5 for
these dates.

`results.json` (`dal.python-comparisons/8`) retains raw timings, minimum and median,
per-round ratios, conventions and provenance. Each process also retains its checked
output values, package versions, module paths/hashes, source and dependency-lock
hashes, DAL build flags, CPU/Python/thread settings and log.
Native-only InFine worker evidence is retained separately by the native controller.
`summary.md` and the Actions summary show per-round minima and
`third_party / DAL` ratios (>1 means DAL
took less time); unsupported cells show `N/A` and have no ratio or timing sample.
Both successful and failed evidence is uploaded in the existing
`benchmark-linux-*` artifact under `python-third-party/`.
