# Native second-order Greeks benchmarks

`tape_perf --second-order-greeks` measures the optimized DAL route and the
generic pointwise baseline on two fixed pricing cases. Both request all
basis directions and a signed mixed direction.

| Case | Inputs | Default DAL method |
| --- | --- | --- |
| Black–Scholes call | Spot and volatility | `NativeSpotCallDoubleWeights` |
| Arithmetic basket call, 48 conditional Black quadrature nodes | Two spots, two volatilities and correlation | `NativeSharedPrimalSecondOrderAAD` |

The generic DAL baseline calls `EvaluateSecondOrder` and reports
`NativePointwiseSecondOrderAAD`.

## Build and run

Configure from the repository root with the core dependencies initialized.
The default build uses DAL alone.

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
The generic DAL and XAD arms use the same pricing template. The shared DAL
basket uses that basket template, and the optimized call uses the Spot
double-weight implementation of the same Black–Scholes formula.
Preflight validates PV, the complete gradient, every directional derivative
and every HVP coordinate. The
Black–Scholes reference uses analytic Gamma, vanna and volga. The basket
independent reference evaluates the conditional lognormal distribution at
55 decimal digits and differentiates the price. Regenerate it with
`python reference/secondorderbasketreference.py` from this directory with
`mpmath` installed. Basket branches are fixed at the declared point, with
a conditional strike margin checked at each node.

Each warm request starts with inactive tape storage and a prebuilt fixture.
Each library applies its own retention policy. The timer includes input
snapshots, tape recording, reverse sweeps, construction of an owning result,
tape cleanup and result destruction.
XAD uses `AReal<FReal<double>>` and one `computeAdjoints()` per direction,
then clears and deactivates the tape within the request.

Preflight checks the observed method and work counts. Spot, generic
pointwise and XAD record and reverse once per direction. The shared basket
records once and sweeps two blocks of three directions, with zero pointwise
replay. The `work` rows count only separate tangent sweeps. XAD work counts
come from its pricing callback count during preflight, outside timing.

Each case warms each arm ten times. Without XAD the two arms alternate
order. With XAD the requests cycle through all six orderings on the same
thread. Each sample group has one request per method and both DAL/XAD ratios
use the same XAD sample. Raw rows give the sample group, position, method
and nanoseconds. Summary and ratio rows use nearest-rank P50/p95. Ratios
are calculated within each group before reduction. Use a quiet machine
and fixed CPU affinity when comparing repeated runs. CTest uses
`--verify-only` for numerical and tape-work checks.

The [Python runner](../../../dal-python/benchmarks/README.md#second-order-greeks)
also measures the published Frozen LSMC put and swaption as standalone DAL
workloads.
