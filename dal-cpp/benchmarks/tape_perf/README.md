# Native AAD benchmarks

## First-order comparison

The optional XAD build below also enables `tape_perf --first-order`.
Use `--first-order --xad-first` on alternate runs to balance execution order.
Both libraries register one independent input at 1 and apply
$x \leftarrow 1.0001x + 0.0001$ for 50,000 steps with passive coefficients.
The recording timer includes resetting the previous recording and registering
the input. The two replay timers measure clearing and seeding alone, then
clearing, seeding, one reverse sweep and reading the input gradient together.
Each library's storage policy can defer work between phases. Both the value
and the repeated gradient are checked against the closed form.

DAL reports logical and allocated storage. XAD reports `Tape::getMemory()`
for the recorded graph after replay. These counters use different accounting
rules and neither measures peak process memory.

## Second-order Greeks

`tape_perf --second-order-greeks` measures owning requests with one
direction and multiple directions on each fixed pricing kernel.

| Case | Directions | Default DAL method |
| --- | --- | --- |
| `black_scholes_1d` | Spot basis | `NativeSpotCallDoubleWeights` |
| `black_scholes` | Spot and volatility bases, plus a signed mixed row | `NativeSpotCallDoubleWeights` |
| `conditional_basket_1d` | First spot basis | `NativeBasketComposedAAD` |
| `conditional_basket` | Five bases and a signed mixed row | `NativeSharedPrimalSecondOrderAAD` |
| `dupire_quotes_1d` | `quote:3` basis | `NativePointwiseSecondOrderAAD` with the fixed Thomas rollback |
| `dupire_quotes_2d` | `quote:3` and `quote:2` bases | `NativeSharedPrimalSecondOrderAAD` |
| `dupire_quotes_3d` | `quote:3`, `quote:2` and a signed mixed row | `NativeSharedPrimalSecondOrderAAD` |
| `dupire_quotes_4d` | Three-direction case plus negative `quote:3` | `NativeSharedPrimalSecondOrderAAD` |
| `dupire_quotes_5d` | Four-direction case plus negative `quote:2` | `NativeSharedPrimalSecondOrderAAD` |

The arithmetic basket uses 48 fixed conditional Black quadrature nodes
and five inputs in order, spot A, spot B, vol A, vol B and correlation.
Both equity kernels also retain a generic `EvaluateSecondOrder`
baseline. The fixed Dupire rows use `EvaluateDupireQuoteSecondOrder`
with the registered six-quote, strike-105, one-year call and its 81×64
grid. XAD records the same scalar calibration and PDE pricing kernel
with the same six quote coordinates and ordered directions. Plan
construction and qualification precede timing.

## Build and run

Configure from the repository root with the core dependencies initialized.
The default build uses DAL alone. The scheduled benchmark workflow builds only
this DAL arm; the optional XAD reference arm below is a local or dedicated-job
validation path against the pinned dependency.

```bash
cmake -S dal-cpp -B build/greeks-core -DCMAKE_BUILD_TYPE=Release \
  -DDAL_CPP_BUILD_TESTS=OFF -DDAL_CPP_BUILD_EXAMPLES=OFF \
  -DDAL_CPP_BUILD_BENCHMARKS=ON -DBUILD_SHARED_LIBS=OFF
cmake --build build/greeks-core --target tape_perf --parallel 8
ctest --test-dir build/greeks-core -R '^tape_perf_second_order_greeks$' --output-on-failure
```

To add the reference arm, use a separate Release build with a clean upstream
XAD v1.8.0 checkout at the pinned commit. XAD is linked only into the opt-in
benchmark executable, which is run from the build tree.

```bash
git clone https://github.com/auto-differentiation/xad.git build/xad-1.8.0
git -C build/xad-1.8.0 checkout --detach 52d5513513286d67be081761761a2363060e5cd1
cmake -S dal-cpp -B build/greeks-xad -DCMAKE_BUILD_TYPE=Release \
  -DDAL_CPP_BUILD_TESTS=OFF -DDAL_CPP_BUILD_EXAMPLES=OFF \
  -DDAL_CPP_BUILD_BENCHMARKS=ON -DBUILD_SHARED_LIBS=OFF \
  -DDAL_CPP_XAD_BENCHMARK_SOURCE="$PWD/build/xad-1.8.0"
cmake --build build/greeks-xad --target tape_perf --parallel 8
ctest --test-dir build/greeks-xad -R '^tape_perf_second_order_greeks$' --output-on-failure
DAL_NUM_THREADS=1 build/greeks-xad/benchmarks/tape_perf/tape_perf \
  --second-order-greeks --samples 200 > greeks-samples.csv
```

## Preflight and measurement

All methods use the same pricing inputs, directions and reference outputs.
The generic DAL and XAD equity arms use the same pricing templates.
The shared DAL basket also uses the basket template. The specialized
Spot and single-direction basket arms use analytic local weights.
Preflight validates PV, the complete gradient, every directional derivative
and every HVP coordinate. The Black–Scholes reference uses analytic Gamma,
vanna and volga. The independent basket reference evaluates the conditional lognormal distribution at
55 decimal digits and differentiates the price. Regenerate it with
`python reference/secondorderbasketreference.py` from this directory with
`mpmath` installed. Basket branches are fixed at the declared point, with
a conditional strike margin checked at each node. The Dupire checks reuse
the qualified 48-digit fixed-grid PV, six Vegas and three HVP rows,
including the `quote:3` Volga, cross-tenor and cross-strike terms.

Each warm request starts with inactive tape storage and a prebuilt fixture.
Each library applies its own retention policy. The timer includes input
snapshots, tape recording, reverse sweeps, construction of an owning result,
tape cleanup and result destruction.
XAD uses `AReal<FReal<double>>` and one `computeAdjoints()` per direction,
then clears and deactivates the tape within the request.

Preflight checks the observed method and work counts. Spot, composed
basket, generic pointwise, fixed Thomas and XAD record and reverse one
time per direction. The six-direction shared basket records once and
sweeps two three-direction blocks. Shared Dupire records once per request.
Preflight expects one tangent and one reverse sweep for two or three
Dupire directions, and two of each for four or five directions. All shared
calls check for zero pointwise replay. The `work` rows report callback
evaluations, recordings, tangent sweeps and reverse sweeps in that order.
XAD work counts come from its pricing callback count during preflight,
outside timing.

Each case warms each arm ten times. Equity cycles through all six
orderings with XAD and alternates the two DAL routes without it.
Dupire alternates the public DAL call and XAD when enabled. The default
build times the public Dupire route on its own. Every sample group
has one request per applicable method on the same thread. The two
DAL/XAD equity ratios use the same XAD sample. Raw rows give the sample
group, position, method and nanoseconds. Summary and ratio rows use nearest-rank P50/p95. Ratios
are calculated within each group before reduction. Use a quiet machine
and fixed CPU affinity when comparing repeated runs. CTest uses
`--verify-only` for numerical and tape-work checks.

The [Python runner](../../../dal-python/benchmarks/README.md#second-order-greeks)
also measures the published Frozen LSMC put and swaption as standalone DAL
workloads.
