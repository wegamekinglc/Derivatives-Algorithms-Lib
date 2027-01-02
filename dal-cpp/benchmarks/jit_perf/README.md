# DAL JIT and AADET comparison

Build from the repository root on Linux x86-64 with AVX2.
Disable [portable Excel tests](../../../docs/installation.md#optional-excel-targets)
because they require the public facade when the core tests provide Google Test.

```bash
cmake -S . -B build/jit -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDAL_CPP_BUILD_BENCHMARKS=ON -DDAL_CPP_BUILD_TESTS=ON \
  -DDAL_BUILD_PUBLIC=OFF -DDAL_BUILD_EXCEL_PORTABLE_TESTS=OFF
cmake --build build/jit --target jit_perf dal_cpp_tests -j 8
ctest --test-dir build/jit -R '^(jit_perf$|AadEngineTest\.|ScriptJitTest\.)' --output-on-failure
python3 -B dal-cpp/benchmarks/jit_perf/compare.py build/jit build/jit-perf --cpus 0 2 4 6 8 10 12 14
```

Choose one available logical CPU per physical core on the measurement host.
Use a fresh output directory. `--cases vector4 vector vector16` selects
the four-, eight- and sixteen-lane reverse sweeps. `--suite wave` runs the
long-path `LoopBlock`, 2D local-vol lookup, hybrid GSR, GSR-SLV and
second-order matrix. `--suite business` selects the six execution cases
below. `--suite all` combines all three plans.
`--check` returns a failure status for a slowdown, higher peak RSS or
inconclusive results on either measure.
This experiment compares two engines in the same binary. The repository's
separate branch regression checks use `tape_perf` and `jacobian_perf`.

On a machine with native AVX-512 support, compare the same Release binary
on one physical core with the two JIT instruction sets.

```bash
python3 -B dal-cpp/benchmarks/jit_perf/compare.py build/jit build/isa-results --suite isa --cpus 2
```

The ISA suite pairs AVX2 with AVX-512 for a call, a daily barrier, its
second-order risk, a portfolio Jacobian and calibration. It checks the
actual ISA and lane count for every sample. The speedup is the minimum
warm time for four lanes divided by the minimum for eight lanes.
The manual `jit-isa` mode of Scheduled Benchmarks uploads the CPU details,
sample data and binary fingerprints. Hosts without the requested hardware
fail the comparison.

To compare revisions on the same host, supply a full commit SHA as the
optional `jit_isa_base` workflow input. It adds separate `AVX2` and
`AVX512` results with 40 fresh process pairs per round for each build.
Both revisions must provide the selected cases and structured JIT output.
For a local comparison, use two Release builds in separate checkouts.

```bash
python3 -B dal-cpp/benchmarks/jit_perf/compare.py build/jit build/paired --suite isa \
  --baseline-build ../base/build/jit --fixed-isa AVX512 --cpus 2
```

## Coverage

`jit_perf --list` prints the available cases. Without arguments the executable
runs a numerical smoke check of both engines. On unsupported hosts CTest skips
the JIT comparison. To inspect a single fresh-process sample, run

```bash
DAL_NUM_THREADS=4 build/jit/dal-cpp/benchmarks/jit_perf/jit_perf asian JIT 16384
DAL_NUM_THREADS=4 build/jit/dal-cpp/benchmarks/jit_perf/jit_perf asian AADET 16384
python3 -B dal-cpp/benchmarks/jit_perf/compare.py build/jit build/jit-business --suite business --cpus 0 2 4 6
```

Each business case uses 16,384 pricing paths. The two portfolio cases
measure an individual unbudgeted batch on one worker. The other cases
use four workers.

| Case | Measured work |
| --- | --- |
| `forward_call` | Passive Script MC with a forward-only kernel |
| `lsmc_hard` | Bermudan put training and hard replay |
| `amc` | Exercise into swap cashflows with frozen-policy AAD |
| `calibration_mc` | GSR bond option, eight fitting batches and two gradient columns |
| `portfolio_weighted` | Weighted call and digital, including model and contract derivatives |
| `portfolio_jacobian` | Both output rows and their model and contract derivatives |

CalibrationMC prepares its plan during the cold request and reuses it
for warm requests. The portfolio is prepared before timing. The executable
checks actual pricing backends and rejects fallback or missing reuse.

The ten equity cases use an equity call, digital, arithmetic Asian,
lookback, up-and-out, two-asset basket and spread, and Bermudan put, call
and straddle. All exercise policies use 4,096 training paths. Three two-factor GSR
cases price a bond option, a cap strip and a swaption. A three-factor case
uses passive constants to price a delayed payment on a swap rate with an
active strike. All fourteen products require whole-path code generation
and reuse. Each GSR case runs with one and four workers and checks all
market and contract sensitivities. The `curve` case
calibrates 23 swaps and compares residuals, discount factors, the forward
Jacobian and its effective inverse. It checks that JIT reuses the shared
coupon graph across solver iterations. The remaining cases differentiate the
same recurrence with scalar seeds, 4, 8 or 16 vector lanes, or two directions
through the pointwise and shared second-order APIs. For the first-order
cases, the driver checks the final value and both partial derivatives in
every lane against the geometric sum for `z = z*x + y` starting at `z = x`.
These checks run outside the timed section.

The extended wave cases (`--suite wave`) cover a 250-day daily barrier call
(`upout250`), a 156-week 31x61 skewed LocalVol hybrid UOC (`lv_uoc`), a
LocalVol + 1F GSR hybrid option (`hybrid_lv_gsr`), a fine-substep GSR-SLV
quarterly cap (`gsr_slv`), and second-order BS call and 156-week UOC Greeks
(`so_call`, `so_uoc`).

The numeric command argument specifies paths for simulations, recurrence
length for derivative kernels and a placeholder of 1 for the fixed curve.
The paired plan uses 16,384 paths for all fourteen products on four workers,
65,536 paths for a call and Asian on one and eight workers, and 256 paths
for a small single-worker call. GSR and recurrence cases use 8,192 on one
worker. Scalar and eight-lane gradients also run 32 steps to capture mode
selection and recording overhead on short graphs. The scalar, all three
vector widths and pointwise second-order cases also run 65,536 steps to
expose the working set of a large recording.
Serial cases use one worker so compilation and sweep counters belong
to the calling thread.

## Reading the report

Each arm runs in a fresh process. Cold time includes the first valuation or
derivative request. Warm time averages repeated requests, including script
preparation and LSMC fitting. The model data and static fixture are set up
before the clock. The runner rejects the wrong engine, missing code, nonfinite
outputs and mismatched output dimensions.

For each case, `compare.py` takes the first sample of the first arm as the
reference. The absolute tolerance for each component is its coefficient
times `max(1, abs(reference))`. The coefficient is `1e-9` for mean PV and
`1e-8` for subsequent components, rising to `1e-7` for those components in
wave cases. The curve unit tests use an absolute tolerance of `1e-12`.

The no-argument `jit_perf` smoke check uses the same scale with JIT as the
reference. It uses `1e-9` for mean PV and `1e-8` for first-order risk even
in wave cases. For second-order risk the absolute tolerance is
`max(1e-7, 1e-8 * abs(JIT risk))`.

- `raw.jsonl` contains every observation and numeric output. `compile_us`
  measures runtime graph construction and emission for full-path scripts,
  or first-use sweep generation for other tasks. `code_bytes` counts emitted
  instructions. `worker_bytes` measures the JIT lane arrays and private risk sums for complete
  paths or retained tape capacity for scalar, vector, second-order and calibration
  cases. Second-order requests can release their entire arena at cleanup.
  Zero denotes either no retained space or no separate workspace measurement.
  `isa`, `lanes`, `forward_spills`, `reverse_spills`, `cache_hit` and `fallback`
  mirror `Script::AadExecution_` structured JIT diagnostics for script workloads.
  `engine` records the requested engine. `backend` reports the selected
  execution path, including `DOUBLE` for passive AADET requests.
  `plan_reused` identifies a prepared CalibrationMC plan. Its evaluation
  has zero new compilation time.
  Compare process peak RSS in `peak_kib` across all cases.
- `metadata.json` records source, executable, shared library, build settings,
  CPU affinity and the selected workloads. The runner checks identity again
  after the last pair.
- `summary.json` reports medians and warm minima. Speedup divides AADET's
  warm minimum by JIT's. Each round uses ten pairs and alternates the first
  arm. Compare the minimum warm time and median process peak RSS independently.
  Two extra rounds run if either ratio is between 1.02 and 1.06 or straddles
  1.04. A regression requires JIT to exceed AADET by more than 4% in every
  round for that metric. Conflicting rounds remain inconclusive. Cold time,
  generated code size and internal workspace size are reported separately.
