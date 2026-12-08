# Native AAD Examples

The matching [C++](../../../dal-cpp/examples/products/autocallables/README.md),
[Python](../../../dal-python/examples/autocallables/README.md) and
[Excel](../../../dal-excel/examples/autocallables/README.md) autocallable collections
cover ten contract structures with double prices and smoothed AAD derivatives.

These programs use DAL's built-in native AAD. Start with the workflow below;
each link points to executable source or a complete worksheet recipe. The
[installation guide](../../installation.md#native-aad-configuration) owns build options,
the [C++ facade guide](../../public-api.md) owns public entry points, and the
[Python](../../python/README.md) and [Excel](../../excel/README.md) guides own language input
and result contracts. Numerical definitions remain in the linked methodology.

## C++

The [core C++ catalog](../../../dal-cpp/examples/README.md) covers products, curves,
models and numerical methods. The native AAD operator and financial workflows
below are in `dal-cpp/examples/methods/`.

Configure the workspace and build these three example targets:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux -DDAL_BUILD_PUBLIC=ON -DDAL_PUBLIC_BUILD_EXAMPLES=ON
cmake --build build/Release-linux --target aad_operators aad_financial aad_public_risk -j 4
ctest --test-dir build/Release-linux -R '^(aad_operators|aad_financial|aad_public_risk)$' --output-on-failure
```

`aad_operators` and `aad_financial` live under `dal-cpp/examples/` and link only
`DAL::cpp`; they build without the public component. `aad_public_risk` is a
separate program under `dal-public/examples/` and links `DAL::public` when that
component and its examples are enabled. All are installed into `bin/`, take no
input files, and are registered as CTest `examples` smoke tests.

### Recorded operators and curvature

[`aad_operators.cpp`](../../../dal-cpp/examples/methods/aad_operators/aad_operators.cpp) demonstrates:

- A checked dense linear solve composed with a scalar objective; its reverse
  report remains readable after recording close.
- An implicit square-root equation with an explicit converged candidate and
  residual policy. The operator differentiates the equation at that candidate.
- A 3-by-4 structural Jacobian recovered from two compressed directions using
  declared conservative supports.
- A signed quadratic HVP computed by smooth forward-over-reverse AAD.

Every displayed derivative is checked against an independent analytic reference.
See [recorded solves](linear-solves.md), [implicit roots](implicit-roots.md),
[structural supports](structural-jacobians.md) and
[forward-over-reverse AAD](forward-over-reverse.md).
The driver uses its own active type; general native `higherOrder_` remains false.

### Financial risk and selected second-order Monte Carlo risk

[`aad_financial.cpp`](../../../dal-cpp/examples/methods/aad_financial/aad_financial.cpp) uses native
preparation and batch APIs to demonstrate:

- Ordered component outputs, a Jacobian in blocks of at most two output lanes and weighted VJP,
  checked against both a polynomial reference and the weighted Jacobian rows.
- A two-trade portfolio sharing one original model handle; preparation groups
  the trades and generates one shared scenario per path.
- Ordinary quadratic-payoff Monte Carlo pricing with named `spot` and `SCALE`
  selections. The same call returns Delta and diagonal Gamma/contract curvature,
  checked against exact pathwise identities.

The vanilla, digital, basket, average, autocallable, fixing, Hybrid, GSR and LSMC
catalog examples use the same `secondOrderInputs_` setting. They display Gamma
by default and selected Volga or contract curvature where applicable.
The [Bermudan examples](#frozen-policy-bermudan-risk) cover qualified compiled
Frozen-policy exercise. The
specialized market-IV local-volatility model remains price-only. See
[selected second-order risk](monte-carlo-second-order.md#selected-second-order-risk-in-monte-carlo-pricing).

### Pointwise second-order AAD and Dupire quote Greeks

[`aad_second_order.cpp`](../../../dal-cpp/examples/methods/aad_second_order/aad_second_order.cpp)
uses the same European Black–Scholes pricing callback with both interfaces.
The input columns are spot and decimal volatility, at `(103, 0.24)`. A
single row `v=(0,1)` passed to `AAD::EvaluateSecondOrder` gives
`HessianProducts()(0,1)` as Volga, the derivative of Vega with respect to
volatility. A separate `AAD::EvaluateSharedSecondOrder` request uses the two
basis rows and the signed row `(-2, 0.5)`. The program verifies Gamma,
Vanna, Volga and both coordinates of the mixed HVP against analytic Greeks.
See the [pointwise and shared driver contracts](second-order.md).

[`dupire_quote_second_order.cpp`](../../../dal-cpp/examples/models/dupire_quote_second_order/dupire_quote_second_order.cpp)
builds the six-quote snapshot and prepares the registered one-year call struck
at 105. It passes the plan's exact quote axis to `EvaluateDupireQuoteSecondOrder`.
A single `quote:3` basis direction uses pointwise AAD with the fixed Thomas
rollback. A three-row request adds
the `quote:2` basis direction and a mixed row and uses shared AAD. The table
prints PV, six quote Vegas and the three HVP columns in plan order. In the
`quote:3` basis HVP, entries `quote:3`, `quote:2` and `quote:1` give Volga,
cross-tenor and cross-strike curvature, respectively. Quote spreads are decimal
volatility units. Use round-to-nearest with gradual underflow as described in
the [fixed-plan contract](dupire-second-order.md).

Both programs link `DAL::cpp`, require no input files and are registered under
the CTest `examples` label. From the workspace root, initialize the dependencies
and run a Release build with only the core component enabled:

```bash
git submodule update --init dal-cpp/externals/rapidjson dal-cpp/externals/machinist
cmake -S . -B build/core-second-order -DCMAKE_BUILD_TYPE=Release \
  -DDAL_BUILD_PUBLIC=OFF -DDAL_BUILD_PYTHON=OFF -DDAL_BUILD_EXCEL=OFF \
  -DDAL_BUILD_EXCEL_PORTABLE_TESTS=OFF -DDAL_CPP_BUILD_TESTS=OFF \
  -DDAL_CPP_BUILD_BENCHMARKS=OFF -DDAL_CPP_BUILD_EXAMPLES=ON -DDAL_USE_EIGEN=OFF
cmake --build build/core-second-order --config Release --target aad_second_order dupire_quote_second_order --parallel 4
ctest --test-dir build/core-second-order -C Release --output-on-failure \
  -R '^(aad_second_order|dupire_quote_second_order)$' -V
```

### Frozen-policy Bermudan risk

[`lsmc_second_order`](../../../dal-cpp/examples/methods/lsmc_second_order/) uses
`DAL::cpp` to price a Black–Scholes Bermudan put and a one-factor GSR
Bermudan swaption. Each table reports PV, first derivatives and selected
diagonal second derivatives in the model and script's original coordinates.
Build it using the core-only configuration above.

```bash
cmake --build build/core-second-order --config Release --target lsmc_second_order --parallel 4
ctest --test-dir build/core-second-order -C Release --output-on-failure -R '^lsmc_second_order$' -V
python dal-python/examples/024.lsmc_second_order.py
```

### Public facade and owning results

The independent [`aad_public_risk.cpp`](../../../dal-public/examples/aad_public_risk/aad_public_risk.cpp)
uses facade builders and `ValueByMonteCarloWithWeightedRisk`, then checks a
second-order quadratic Monte Carlo request through ordinary `ValueByMonteCarlo`. It requests the
input order Y, X, attaches different reporting factors, releases the caller's
product/model handles and then reads the owning value, raw/report Jacobians,
axes and execution snapshot. Analytic checks distinguish coordinate order from
reporting units. This example complements the core preparation/batch workflows.

[`script_curve_quote_risk.cpp`](../../../dal-public/examples/script_curve_quote_risk/script_curve_quote_risk.cpp)
calibrates two Deposit quotes, captures explicit accuracy in an owning snapshot
and values the original fixed-coupon contract. It checks snapshot and per-PV
availability, displays signed USD PV/raw/DV01 in requested quote order and reads
a live-quote rejection after the inputs leave scope. See the
[script curve risk contract](../script_calibration_contract.md#script-curve-quote-risk-snapshots).

The core [compounded_ois](../../../dal-cpp/examples/curves/compounded_ois/compounded_ois.cpp)
uses only `DAL::cpp`, including with public disabled. The separate facade
[compounded_ois_quote_risk](../../../dal-public/examples/compounded_ois_quote_risk/compounded_ois_quote_risk.cpp)
links `DAL::public` and is enabled by `DAL_PUBLIC_BUILD_EXAMPLES`. Both show
four `/2` modes, same-source EXACT calibration, fixed K/N and full/PV-only
signed quote DV01 against complete quote recalibration. The legacy facade
[compounded_ois_script](../../../dal-public/examples/compounded_ois_script/compounded_ois_script.cpp)
retains its `/1` mixed-history/direct-native example. Target, CTest and installed
executable names match these program names; installed examples are in `bin/`.
See the [OIS calling guide](../../ccy-curves/compounded-ois.md) and
[installed core/public consumers](../../installation.md#installed-ois-consumers).

## Python

After installing or building `dal`, run from the repository root:

```bash
python dal-python/examples/001.european.py
python dal-python/examples/017.native_aad_risk.py
python dal-python/examples/023.dupire_quote_second_order.py
python dal-python/examples/025.mc_volga.py
python dal-python/examples/020.compounded_ois_quote_risk.py
```

[`017.native_aad_risk.py`](../../../dal-python/examples/017.native_aad_risk.py) mirrors the
financial C++ workflows and adds a call/put fixed-grid PDE result with the complete
rate/volatility/strike Jacobian. It prints the actual spot and raw derivative units.

[`023.dupire_quote_second_order.py`](../../../dal-python/examples/023.dupire_quote_second_order.py)
runs the fixed six-quote Dupire plan through the installed public facade. It
shows pointwise/shared execution, quote Vega and Hessian products; numerical
limits and input conventions are in the [fixed-plan contract](dupire-second-order.md).

[`025.mc_volga.py`](../../../dal-python/examples/025.mc_volga.py) values the smooth
terminal payoff `spot() ^ 2 / K` through ordinary script Monte Carlo. It
requests `second_order_inputs=["vol"]` and reads `d2_vol` from the returned
dictionary. An independent lognormal payoff formula, differentiated on the
same Sobol paths, verifies PV, Vega and Volga.

[`020.compounded_ois_quote_risk.py`](../../../dal-python/examples/020.compounded_ois_quote_risk.py)
shows the four OIS modes, owning audit, EXACT calibration and fixed-contract
full/PV-only signed DV01. Its checks also execute under `python -O`; it
distinguishes raw quote derivatives from native curve partials and retains an
owning unavailable diagnostic. A matching native module is required.

## Excel

- [Fixed-grid European PDE risk](../../excel/README.md#european-pde-risk)
  builds a request and reads the call/put prices, labeled Jacobian and
  solve-error diagnostics.
- [Structured scalar risk](../../excel/script-settings.md#structured-script-risk),
  [weighted risk](../../excel/README.md#weighted-script-risk) and
  [budgeted Jacobians](../../excel/README.md#budgeted-script-jacobians) show
  how to select coordinates and read result handles in worksheet formulas.

The [OIS worksheet contract](../../excel/README.md#explicit-compounded-ois) and
[calling recipe](../../ccy-curves/compounded-ois.md#excel-calling-recipe) give typed
convention/preparation handles and the prepared/evaluated 22/26-column audits.
Portable binding checks do not execute native XLL/OPER registration or Office
COM/spill; those require separate Windows/Excel evidence.
