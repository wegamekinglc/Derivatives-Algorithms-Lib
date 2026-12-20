# Extended DAL Script MC experiment

This standalone study compares Adept, DAL AADET and the experimental AVX2
JIT on three families of prepared DAL scripts. It uses the AADC approach
without MatLogica software. The normal DAL targets are unchanged.

## Coverage and scope

| Code | Cases and reason |
|------|------------------|
| [Product preparation](contract.cpp) and [path evaluator](path.hpp) | Basket call, spread call, worst-of put and quarterly best-of calls cover correlated FIX requests, extrema and multiple cash flows. |
| DAL LSMC training and frozen replay | Bermudan put, call and straddle exercise on seven dates before maturity, covering two exercise directions and a two-sided payoff. |
| Two-factor Gaussian short rate path | Bond call, four consecutive caplets and a payer swaption cover multiple fixing dates, both sides of the loading knot and multiple maturities on one date. |
| [Adept](adept.cpp), [AADET](aadet.cpp), [JIT](jit.cpp) and [request scheduling](../script/contract.cpp) | Use 16,384 pricing paths at 1, 4 and 8 threads. At 1,024 paths use basket, Bermudan put and swaption to check how startup changes the result for one representative of each family. Tests add 2,051 paths for SIMD tails and 257 for finite differences. |
| [Shared driver](../script/driver.cpp) and samplers | Rebuild both Script MC drivers, smoke-test the original suite and run the JIT tests. The earlier product timings are outside this new study. |

For a borderline result, [the confirmation sampler](confirm.py) collects
two further rounds only for the affected product, size, worker count and
engines. The initial 1,024-path eight-worker basket and swaption results
crossed the 4% boundary between rounds against AADET, so both cases need
this check. The original samples and verdicts stay visible.

The benchmark uses a fixed set of models and supported script instructions.
It excludes general opcode fallback, stochastic volatility, recalibration,
retrained LSMC sensitivities, second derivatives and unrelated DAL workloads.
No production library or facade changed.

The timing uses the same DAL script bytecode, event times, observation plan,
Sobol sequence, scheduling and reduction in all three arms. All arms use
specialized model formulas for these configurations. The two tapes execute
the decoded operations on each path. JIT records them once and reuses the
resulting four-lane code. The comparison includes eliminating that dispatch.
Full DAL `MCSimulation<AAD::Number_>` is an independent correctness reference,
outside the three timed arms.

| Family | Active inputs in output order | Base market and fixed inputs |
|--------|-------------------------------|--------------|
| Correlated equities | Spot A, spot B, volatility A, volatility B | Spots 100/95, volatilities 20%/28%, dividends 1%/2%, rate 3%, correlation 0.35 |
| Bermudans | Spot, volatility, rate, dividend yield | Base 100, 24%, 4%, 5.5%. Exercise smoothing width 0.5 |
| Two-factor GSR | 1Y and 5Y OIS log discount factors, factor 1 and factor 2 volatility | Base −0.03, −0.17, 0.016, 0.011. Correlation 0.25. Factor loadings (1, −0.4) up to year one and (0.8, 0.6) afterwards |

The GSR specialization assumes constant volatilities and all sample dates
within the first year. Each step projects the integrated short rate onto
the same two correlated shocks as the terminal state. The curve interpolates
log discount factors. Maturities use multiples of 365 days from 2024-01-02.

For LSMC, DAL trains a degree-three continuation regression on the first
4,096 Sobol paths. The timed extraction includes one discarded pricing
probe from the diagnostics API. Pricing starts at index 4,096. Each warm
request reuses the fit. Differentiation holds the coefficients and
normalization fixed, including when bumping the inputs. The test compares
all four partial derivatives per unit and the price to the native simulation,
then uses central differences of the same specialized paths at a second market.
This checks implementation agreement and leaves Monte Carlo sampling and
regression errors unmeasured.

## Reference run

Release on an i9-13900HX running WSL2 with GCC 15.2.0, with eight distinct
guest cores available. The table gives the median across products of the
per-product baseline minimum divided by the JIT minimum at 16,384 paths.
A direction requires more than 4% improvement in both rounds of ten
interleaved process samples. All ten products passed this test in both
warm and cold modes against each baseline at 1, 4 and 8 threads.

| Workers and group | Warm vs Adept | Warm vs AADET | Cold vs Adept | Cold vs AADET |
|-------------------|--------------:|--------------:|--------------:|--------------:|
| 1, all | 4.02× | 2.49× | 3.32× | 2.49× |
| 4, all | 4.31× | 2.72× | 2.36× | 2.08× |
| 8, all | 2.75× | 1.75× | 2.20× | 3.30× |
| 8, equities | 2.71× | 1.51× | 2.12× | 3.80× |
| 8, LSMC | 7.31× | 3.13× | 2.72× | 1.92× |
| 8, rates | 2.53× | 1.61× | 1.98× | 3.29× |

On eight workers, AADET beat Adept for all ten warm workloads with a
median speedup of 1.76×. Cold results include thread and tape startup.
The JIT's minimum preparation cost was 41–232 µs, including 19–171 µs of
code emission. Median peak process RSS across products was 10.35 MiB for
Adept, 21.10 MiB for AADET and 9.84 MiB for JIT. Each process ran one
backend, including the common DAL setup and any training.

Backend C++ compile and link times had medians of 5.57 s, 4.74 s and
7.38 s respectively. The build sampler reuses common objects and libraries.
Five pinned cores each run sequential matched triples in alternating order.
Each of the 60 binaries matched the hash of the corresponding timed program.

The largest absolute differences from native simulation across worker
counts were below 2.85e-14 for price and 2.65e-12 for a first derivative.
The maximum central difference error was below 1.29e-7. The main study
contains 2,340 process samples. The 80 extra small-batch samples favored
the JIT in both extra rounds, though the original rounds disagreed.

The results support a pilot for repeated frozen-policy valuation. Fitting
is shared work across engines and limits first-request gains. At 1,024
paths a single worker priced the basket faster than eight. Scheduling and
WSL2 noise affect sub-millisecond cases. Production adoption still needs
admission checks, invalidation when a fit changes and native fallback.

## Reproduce

Use the [standalone prerequisites](../README.md#run) and a new output
directory. Pick eight physical cores and run the commands from the repository
root. The minimum, median and each round's minimum appear in
`comparison.csv`. The Chinese `report.md` also includes native errors and
separate regression training, JIT preparation and code emission times.
The `script_ns` field includes `training_ns`. The `prepare_ns` field includes
`emit_ns`.

```bash
src=dal-cpp/experimental/aadjit
b=build/aadjit/check
out=build/aadjit/extended-run
cpus=2,4,6,8,10,12,14,16
cmake -S "$src" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DDAL_CPP_BUILD_BENCHMARKS=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build "$b" --target aadjit_tests script_jit_tests script_jit script_aadet script_adept extended_jit_tests extended_jit extended_aadet extended_adept -j4
ctest --test-dir "$b" -R '^(AadJitTest|ScriptJitTest|ExtendedJitTest)' --output-on-failure
taskset -c "$cpus" python3 -B "$src/script/measure.py" "$b" "$out" --suite extended
taskset -c "$cpus" python3 -B "$src/script/buildtimes.py" "$out"
taskset -c "$cpus" python3 -B "$src/extended/confirm.py" "$out"
python3 -B "$src/extended/summarize.py" "$out"
```

For a single run, use `DAL_NUM_THREADS=4 "$b/extended/extended_jit" bermput 16384`.
The other two suffixes are `aadet` and `adept`. The executable accepts
`--list` for the supported product names.
