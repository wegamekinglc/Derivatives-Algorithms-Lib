# Native second-order Greeks benchmarks

`tape_perf --second-order-greeks` measures owning requests for the native
`EvaluateSecondOrder` API. The cases are a spot/volatility Black–Scholes call
and a two-asset arithmetic basket with 48 fixed conditional Black quadrature
nodes. The basket coordinates are the two spots, two volatilities and
correlation. Both request all basis directions and a signed mixed direction.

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

Both arms use the same pricing template and validate PV, the complete
gradient, every directional derivative and every HVP coordinate. The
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
then clears and deactivates the tape within the request. The DAL arm calls
the public pointwise API.

Each case preflights both arms and warms each arm ten times. Sample pairs
alternate DAL-first and XAD-first on the same thread. Raw rows contain the
order and per-request nanoseconds. Summaries report nearest-rank P50/p95 for
each arm and for the paired DAL/XAD ratio. Use a quiet machine and fixed CPU
affinity when comparing repeated runs. The CTest runner uses `--verify-only`
and gates numerical correctness.

The [Python runner](../../../dal-python/benchmarks/README.md#second-order-greeks)
also measures the published Frozen LSMC put and swaption as standalone DAL
workloads.
