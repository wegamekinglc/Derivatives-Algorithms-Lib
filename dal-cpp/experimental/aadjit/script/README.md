# DAL Script MC with AADET, Adept and an AVX2 JIT

This standalone study tests whether a recorded, four-lane pricing and reverse
kernel is worth integrating into DAL. The JIT is an experimental implementation
of the AADC approach. The study uses no MatLogica software.

## What is measured

[The contracts](contract.cpp) are executable DAL event tables. They use the
same script constructs as the core digital, average option, up-and-out,
snowball and autocallable examples. Dates and terms are fixed for this study.
Every engine receives a `ScriptProduct_` processed with fuzzy conditions and
the same `ScriptCompiled_` bytecode. The evaluation date is 2024-01-02,
maturity is 2025-01-02, and the single equity has spot 100, volatility 20%,
rate 3% and dividend yield 1%. Each result is a mean discounted payoff plus
derivatives with respect to these four parameters per unit change.

| ID         | Cash flows and state                                                     |
|------------|--------------------------------------------------------------------------|
| call       | European call struck at 100                                              |
| digital    | Unit cash digital at 100 with a linear ramp from 99 to 101               |
| asian      | Twelve monthly APPEND operations followed by AVERAGE and a call at 100   |
| lookback   | Floating-strike put on the initial and monthly maximum                    |
| forward    | July spot sets the strike to 105% of that fixing                         |
| cliquet    | Monthly returns floored at −3%, capped at 5%, total floored at zero      |
| upout      | Call at 100 with 52 weekly checks at 125 before the final payment        |
| corridor   | Monthly payment of 0.75 for a fixing in the 90 to 110 band               |
| snowball   | Monthly knock-in at 75 and early redemption at 105 with accrued coupon   |
| phoenix    | Memory coupon at 80, call at 103 from month three, maturity barrier 70   |

The common request uses DAL's `BatchPlan_`, `RunSimulationBatches`, thread
pool and default Sobol normals without a bridge. The start index of each
batch is explicit. Workers calculate batch means, then the caller weights
them by path count in batch order. Each process loads one backend.

- [AADET](aadet.cpp) calls DAL's production `EvaluateAADBatch` with the
  compiled program, native Black–Scholes model, recording checkpoints and
  shared-prefix reverse sweep.
- [Adept](adept.cpp) instantiates DAL's Black–Scholes model and compiled
  evaluator on Adept 2.1.3 scalars. Each batch gets a local stack. A block
  of 64 paths shares model initialization and one reverse sweep. That block
  size is a study choice and has not been exhaustively tuned.
- [JIT](jit.cpp) lowers the same events and the Black–Scholes log-spot
  evolution to the [shared emitter](../jit.hpp). Workers reuse one read-only
  program with separate primal and adjoint buffers. Both sides of supported
  scalar branches are evaluated and blended. The four-lane routines still
  use scalar libm for exp and log. The JIT uses fixed market inputs per run.

## Reference measurements

On an i9-13900HX with WSL2 and GCC 15.2 Release, the eight-worker run
gave the following minimum warm times for 16,384 paths. Both round minima
favored JIT for all ten products, including cold execution. Other builds
were active on this machine. Treat small timing differences cautiously.

| Product  | Adept (ms) | AADET (ms) | JIT (ms) | vs Adept | vs AADET |
|----------|------------|------------|----------|----------|----------|
| call     |      0.636 |      0.692 |    0.372 |    1.71x |    1.86x |
| digital  |      0.837 |      0.581 |    0.326 |    2.57x |    1.78x |
| asian    |      5.105 |      2.171 |    1.041 |    4.90x |    2.09x |
| lookback |      5.170 |      2.308 |    1.039 |    4.97x |    2.22x |
| forward  |      0.853 |      0.578 |    0.345 |    2.48x |    1.68x |
| cliquet  |      6.879 |      4.130 |    1.132 |    6.08x |    3.65x |
| upout    |     12.466 |      7.874 |    4.039 |    3.09x |    1.95x |
| corridor |      5.674 |      3.432 |    1.441 |    3.94x |    2.38x |
| snowball |      7.715 |      3.685 |    1.431 |    5.39x |    2.58x |
| phoenix  |     12.117 |      5.674 |    1.862 |    6.51x |    3.05x |

Across products, the medians of the eight-worker peak RSS medians were
10.37 MiB for Adept, 20.70 MiB for AADET and 8.17 MiB for JIT. JIT setup
minima ranged from 46 to 613 µs. The JIT took 37 µs warm for 1,024 vanilla
paths on one worker and 82 µs with eight. Thread overhead can dominate.

Minimum backend C++ compile and link times were 9.35 s for Adept, 30.27 s
for AADET and 6.24 s for JIT. The respective median compiler peak RSS values
were 549, 1,053 and 556 MiB. The compilation units differ in template scope.
These figures depend on the test harness and prebuilt dependencies.

Across all 2,160 runtime samples, the largest within-case spreads were
6.80e-12 for price and 4.87e-12 for a first derivative (rounded up).
Independent tree-based finite differences differed by at most 2.81e-7.
The 16,384-path European call was 8.83633 versus 8.84034 analytically.
Cross-engine agreement leaves finite-sample integration error.

The results support an opt-in pilot for frequently reused single-asset
scripts. Before a production rollout, validate script admission, fallback
to the native engine, boundary behavior and portability. Keep AADET as the
default while those checks remain open.

## Reproduce

Use the [standalone build prerequisites](../README.md#run). Run from the
repository root and choose eight idle cores, one logical CPU per core.
The runtime sampling directory must be new. The build sampler needs GNU
time and the same CPU affinity. Run the three scripts in order.

```bash
src=dal-cpp/experimental/aadjit
b=build/aadjit/check
out=build/aadjit/script-run
cpus=2,4,6,8,10,12,14,16
cmake -S "$src" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build "$b" --target aadjit_tests script_jit_tests script_adept script_aadet script_jit -j4
ctest --test-dir "$b" -R '^(AadJitTest|ScriptJitTest)' --output-on-failure
taskset -c "$cpus" python3 "$src/script/measure.py" "$b" "$out"
taskset -c "$cpus" python3 "$src/script/buildtimes.py" "$out"
python3 "$src/script/report.py" "$out"
```

For a single diagnostic run use `DAL_NUM_THREADS=4 "$b/script/script_jit" phoenix 16384`.
Use `--list` to list product IDs. The other executable suffixes are
`adept` and `aadet`.

## Evidence and limits

[The tests](test_script.cpp) compare all engines to `MCSimulation<AAD::Number_>`
on 2,051 and 16,384 paths. The odd count checks partial packs and unequal
worker batches. Independent checks use the fuzzy double tree evaluator with
257 identical paths and a second market to avoid a kink on the first Sobol
point. Central differences bump spot by 1e-4 and the other parameters by
1e-6. The tests check a zero-return cliquet, a payoff tie and the digital
ramp. Writing each return as `(spot - prev) / prev` preserves a zero return
on an unchanged fixing even when division uses a rounded reciprocal.

[Runtime sampling](measure.py) checks all five outputs against the first
single-thread AADET sample, verifies the code and workspace sizes and saves
every process output. It uses 16,384 paths for all contracts at 1, 4 and
8 threads, plus 1,024 paths for a simple call and a stateful Phoenix to
expose startup costs. Cold time includes parsing, script compilation, backend
setup and the first request, including lazy thread startup. Warm time includes
Sobol generation, path simulation, script execution, reversal, aggregation
and synchronization. Process launch is excluded. Peak RSS is Linux VmHWM,
including linked code, the allocator and worker state. The JIT byte counters
cover only emitted code and workspace data.

[Build sampling](buildtimes.py) recompiles each backend translation unit
and relinks against prebuilt driver, shared contract and dependencies. Five
pinned CPU cores run independent sequences of matched, alternating single-job
builds. Binary hashes must match the runtime study. The AADET unit instantiates
the simulation batch templates. Build results depend on that split and
exclude initial DAL library compilation.

[The report](report.py) audits raw files, produces `comparison.csv` and
`report.md`, and compares call and smoothed digital estimates with analytic
Black–Scholes values. Timings use two interleaved rounds of ten processes.
A direction requires more than 4% difference in both round minima. Median
times and peak RSS help identify sensitivity to load. These are comparisons
between backends in one source tree, outside the production regression gate.

Only these single-asset contracts are supported. The JIT accepts a subset
of the legacy bytecode, with scalar branch writes, unconditional vector
append and average, and finite arithmetic on both sides of a branch. The
native evaluator short-circuits branch degrees within DAL epsilon of 0 or 1.
The prototype clamps the linear ramp at its endpoints. Exact agreement at
every floating-point boundary is unproven. Historical events, delayed
settlement, general vector programs, multi-asset paths, calibration and
LSMC exercise are outside this experiment. Production dispatch is unchanged.
