# One recorded Black–Scholes path versus Adept and AADET

This opt-in Linux experiment compiles a fixed path into AVX2 machine code and
measures price and four first derivatives together. It runs outside the normal
DAL build. Adept stays private to the experiment. The JIT reads nodes from
the [experimental recorder](../primalreplay/replaygraph.hpp).

The [Script MC study](script/README.md) compares ten DAL scripts using
DAL's Sobol generator, batch scheduling and native valuation as a reference.
The [extended study](extended/README.md) adds correlated equities, Bermudan
exercise with a frozen DAL policy and two-factor Gaussian interest rates.
The microbenchmark below uses pre-generated Gaussian inputs and OpenMP.

## Fixed-work scaling

The AADC-style JIT here is a DAL prototype. This experiment uses no
MatLogica software. It measures the combined effect of graph reuse,
machine code generation and four-lane execution on one model family.

The scaling run used GCC 15.2 Release on an i9-13900HX under WSL2 with
OpenMP workers pinned to separate guest cores. Other builds were active
on the host. Each cell contains the **minimum warm time in milliseconds**
over 20 processes. The three values are for **1 / 4 / 8 workers** in that
order. The two speedups compare each eight-worker baseline with the
eight-worker JIT. Total paths stay fixed.

| Observations | Paths  | Adept | AADET | JIT | vs Adept | vs AADET |
|-------------:|-------:|------:|------:|----:|---------:|---------:|
| 1  | 65,536 | 7.267 / 3.392 / 1.830 | 3.647 / 1.218 / 0.635 | 1.677 / 0.666 / 0.336 | 5.44x | 1.89x |
| 12 | 1,024  | 0.311 / 0.131 / 0.068 | 0.494 / 0.168 / 0.087 | 0.126 / 0.055 / 0.029 | 2.32x | 2.98x |
| 12 | 65,536 | 18.800 / 7.857 / 4.128 | 28.338 / 8.944 / 5.153 | 7.521 / 3.326 / 1.700 | 2.43x | 3.03x |
| 52 | 65,536 | 59.184 / 19.851 / 11.882 | 118.401 / 33.756 / 18.744 | 28.134 / 9.343 / 6.023 | 1.97x | 3.11x |

The JIT led on warm minima in both rounds for every row and worker count.
The largest absolute difference across prices and sensitivities was below
2.87e-12. These results describe this noisy machine. For example, weekly
eight-worker **medians** were 13.05 ms for Adept, 22.17 ms for AADET and
6.89 ms for the JIT. AADET reduced its minimum time by 6.32x from one to
eight workers in that case, starting from a longer serial time than Adept.

The 1,024-path monthly batch illustrates the cost of startup. Its JIT warm
minimum fell from 126 µs to 29 µs with eight workers, while the cold
minimum rose from 229 µs to 505 µs. The weekly 65,536-path case took
7.20 ms cold on eight workers, including 175 µs to emit machine code.
The separate serial run measured monthly cold minima of 86 µs for Adept
and 99 µs for JIT at 256 paths, then 264 µs and 175 µs at 1,024 paths.

## Build and memory

Runtime memory below uses the weekly 65,536-path case. The common Gaussian
input occupies 26 MiB. RSS entries are medians of process peaks. The
single-job C++ build measurement applies to all worker counts.

| Measure | Adept | AADET | JIT |
|---------|------:|------:|----:|
| C++ compile and link, minimum (s) | 1.22 | 1.09 | 2.87 |
| Build peak RSS (MiB) | 299.9 | 198.1 | 400.0 |
| Run peak RSS, 1 worker (MiB) | 30.77 | 32.29 | 30.93 |
| Run peak RSS, 8 workers (MiB) | 30.95 | 42.25 | 31.15 |
| Tape or code and workspaces, 8 workers (bytes) | 33,648 | 70,016 | 185,264 |
| Reserved capacity, 8 workers (bytes) | 167,772,928 | 11,796,480 | 200,192 |

The weekly JIT holds 17,840 bytes of shared machine code and 20,928 bytes
of mutable data per worker. Its live payload is larger than either tape's.
Reserved capacity and process RSS measure different things.

## Run

Use a Linux x86-64 CPU with AVX2, CMake 3.21+, Ninja, a C++17 compiler with OpenMP, Python 3,
GNU time and taskset. Initialize DAL's core submodules and GoogleTest. The
standalone configuration fetches checksum-pinned Adept 2.1.3 and Xbyak 7.24.2
sources. For an offline build, point `FETCHCONTENT_SOURCE_DIR_ADEPT` and
`FETCHCONTENT_SOURCE_DIR_XBYAK` at matching extracted sources.

Run from the repository root. Adjust the CPU IDs to use idle cores on your
machine, with one logical CPU per core. Each command needs a new output
directory.

```bash
src=dal-cpp/experimental/aadjit
b=build/aadjit/check
cmake -S "$src" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build "$b" --target aadjit_tests adept_study aadet_study jit_study -j 8
ctest --test-dir "$b" -R '^AadJitTest' --output-on-failure
taskset -c 2,4,6,8,10,12,14,16 python3 "$src/runstudy.py" "$b" build/aadjit/scaling --scaling
taskset -c 2 python3 "$src/runstudy.py" "$b" build/aadjit/openmp
```

The scaling command rotates the order of 1, 4 and 8 workers, pins them to
the first 1, 4 or 8 CPUs in the supplied set, and reuses the same binaries.
The second command measures serial workloads and rebuilds the three drivers.
Run the commands sequentially. Each saves individual outputs under `raw/`,
plus `environment.json`, `tests.txt`, `results.json` and `summary.md`.
For one diagnostic run, `"$b/jit_study" 12 65536 8` takes observations,
total paths and optional workers (default 1). Paths must divide evenly across
workers.

## What the three programs compute

[The shared workload](workload.hpp) uses one year, spot and strike 100,
volatility 20%, rate 3% and dividend yield 1%. Each step multiplies spot by
the exact geometric Brownian motion growth factor for that interval.
The call pays the positive part of the arithmetic average of the observed
spots minus strike, discounted to time zero. One observation gives a European
call. A tie selects zero derivative. Each result contains mean discounted
payoff, delta, vega, rate sensitivity and dividend yield sensitivity, all per
unit change. All three use double precision and the same path-major Gaussian
data generated from seed 2701 with the same C++ standard library. Each
worker receives a contiguous range of the same draws. The primary thread
reduces equal-sized worker results in worker index order.

- [Adept](baseline.hpp) reuses one active stack and input variables per worker. Each
  path records the model and payoff and runs a scalar adjoint sweep.
- [AADET](aadet.hpp) links the current static DAL core. It records model
  coefficients once per worker per request, rewinds to a mark per path, accumulates
  adjoints there and reverses the shared prefix once.
- [JIT](jit.hpp) records the shared expression once and emits a single
  straight-line forward and reverse routine using Xbyak. Workers share
  read-only code and use distinct workspace indices. Each workspace slot
  holds four paths. Normal draws are passive in reverse. The first write
  to an adjoint replaces the previous batch's value. A masked positive part
  handles different exercise decisions. Partial batches repeat a valid lane
  and discard padding during reduction. Packing and reduction are timed.
  All three arms call scalar `std::exp` with contraction disabled in the driver.

The JIT supports only the arithmetic used here, a fixed observation count
from 1 through 252 and finite inputs in the tested domain. The code and
workspace grow with the unrolled graph. Each concurrent call to `Evaluate`
needs exclusive access to its workspace index.

## Reading the evidence

- **C++ build** measures rebuilding the shared driver and linking one executable
  with one build job. DAL and Adept libraries are already built. Xbyak is
  header-only. The timer excludes configuration, downloads and dependency
  builds. GNU time reports peak compiler/build RSS.
- **Setup** covers engine construction and OpenMP team startup. JIT setup
  includes tracing, assembly, workspace allocation and executable memory
  protection. The nested `emit_ns` interval covers assembly through code
  finalization. Tape recording and reverse execution belong to evaluation.
- **Cold** starts before setup and ends after the first request. **Warm**
  averages subsequent requests in that process, with enough repetitions to
  process at least roughly one million normal draws for small workloads.
  Both include synchronization and reduction. Both exclude generating the
  common input buffer and starting the process.
- **Memory** reports process high-water RSS from Linux `VmHWM`, including
  the common input buffer of `8 * paths * steps` bytes. Payload and capacity
  apply to the final recording or retained JIT code and workspace. Adept
  uses its stack counters. AADET uses `MeasureTape`. JIT code bytes are
  counted once. Workspace and tape counters sum across workers. Object
  size, vector metadata, allocator bookkeeping, temporary
  compilation state and other libraries are outside these payload counters.
  Reserved capacity can exceed resident memory substantially.

The three binaries run in alternating orders for two rounds of ten processes
per case. Timings use the minimum in each round and across both rounds. A
direction requires a difference above 4% in both rounds. RSS reports median
and maximum. The runner checks all five result components for every matched
triple against the first single-worker results and verifies executable
hashes after recompilation.

The large cases use 65,536 paths with 1, 12 and 52 observations. They measure
the effects of graph length on execution, code size and working storage.
The scaling run includes a 1,024-path monthly batch to measure thread
overhead. The serial run adds monthly batches of 4 and 256 paths for
cold-start costs. Unit tests cover concurrent workspaces, path partitioning,
partial vectors, market changes, a tie, analytic single-fixing Greeks and
multi-fixing finite differences. These are informational comparisons
of three engines on one model family. The production tape, script engine,
bindings and scheduled regression suite are unchanged.
