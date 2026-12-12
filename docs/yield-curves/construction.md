# Yield Curve Construction

This note describes the mathematics of the yield-curve framework: how discount
factors are represented, how a curve is parameterised, and how it is calibrated
to market instruments. The emphasis is on the financial mathematics and the
construction algorithm, not on the code that implements them.

## Mathematical Objects

A single-currency interest-rate curve is captured by the **discount factor**
$P(t_0, T)$ — today's value of one unit of currency paid at $T$. Everything else
is derived from it.

The library can parameterize the curve through the **instantaneous forward rate
$f(t)$**, node log discount factors, or continuously compounded zero rates. For the
forward representations, time is measured in days and the integral is annualized by
dividing by $365$:

$$
P(t_0, T) = \exp\!\left( -\frac{1}{365}\int_{t_0}^{T} f(t)\,dt \right).
$$

All other objects follow from this single definition.

- **Instantaneous forward rate** $f(t)$ is the continuously-compounded rate for an
  infinitesimal period at $t$; it is the quantity integrated above.

- **Zero (spot) rate** $z(T)$ is the continuously compounded constant rate giving the
  same discount factor. With $\tau(T)$ measured by the curve's configured day count,
  $P(t_0,T) = e^{-z(T)\,\tau(T)}$. Under ACT/365F this is also
  $z(T) = \tfrac{1}{T-t_0}\int_{t_0}^{T} f\,dt$ when $f$ is expressed per annum.

- **Forward discount factor** between two future dates follows from the ratio:

  $$
  P(t_1, t_2) = \frac{P(t_0, t_2)}{P(t_0, t_1)} = \exp\!\left( -\frac{1}{365}\int_{t_1}^{t_2} f(t)\,dt \right).
  $$

Choosing $f$ as the state variable makes the integral — and therefore every
discount factor — a closed-form function of the curve parameters, which is what
makes both calibration and AAD sensitivities efficient.

## Curve Parameterisations

The forward-rate forms describe $f(t)$ through a small number of parameters anchored at
**knot dates** $t_1 < t_2 < \dots < t_K$. Both forward forms precompute the cumulative
integral $S(t) = \int_{t_0}^{t} f(u)\,du$ at each knot so
that a discount factor is a single subtraction and scaling, $P(t_1,t_2) =
\exp\!\big(-(S(t_2) - S(t_1))/365\big)$.

### Piecewise-Constant Forwards

$f(t)$ is a step function: it holds the value $f_i$ on $[t_i, t_{i+1})$. This uses
$K$ parameters (one per knot). The cumulative integral is exact and trivial:

$$
S(t_i) = S(t_{i-1}) + (t_i - t_{i-1})\,f_{i-1},
$$

and for a date $t \in [t_{i-1}, t_i)$,

$$
S(t) = S(t_{i-1}) + (t - t_{i-1})\,f_{i-1}.
$$

Before the first knot the rate is held flat at $f_1$.

### Piecewise-Linear Forwards

$f(t)$ is linear between knots, with separate left- and right-limit values
at each knot. The forward rate can jump at a knot unless those limits agree. This uses $2K$
parameters. Within $[t_i, t_{i+1}]$ the rate interpolates linearly,

$$
f(t) = f_i^{R} + \frac{t - t_i}{t_{i+1}-t_i}\left(f_{i+1}^{L} - f_i^{R}\right),
$$

and the integral over a knot interval is the trapezoid area,

$$
S(t_i) = S(t_{i-1}) + \tfrac{1}{2}\left(f_{i-1}^{R} + f_i^{L}\right)(t_i - t_{i-1}).
$$

Outside the knot range $f$ is held flat at the nearest endpoint value.

Piecewise-linear forwards allow slopes between knots at the price of twice as
many parameters. Continuity at knots depends on the fitted left/right values;
the representation alone does not enforce it. The calibration layer can use either form.

### Log-Discount Factors

`LOG_DISCOUNT` stores $\ell_i=\log P(t_0,t_i)$ at future nodes and pins an anchor
node $(t_0,0)$. It contributes one free parameter per future node and interpolates
$\ell(t)$ using log-linear, natural-cubic, or mixed linear/cubic geometry. The curve
definition layer prepends the storage anchor for joint declarations and keeps it out of
the solver vector. See [Log-discount curve](log-discount.md) for the exact boundary,
extrapolation, and column-order contracts.

### Continuously Compounded Zero Rates

`ZERO_RATE` stores one continuously compounded decimal zero rate $z_i$ at each
strictly-future node $t_i$. The anchor $t_0$ is internal and pinned; there is no
$z(t_0)$ parameter and no division by a zero year fraction. The configured curve day
count supplies

$$
\tau_i=\mathrm{YearFrac}(t_0,t_i), \qquad \ell_i=-z_i\tau_i,
$$

with the implicit anchor ordinate $\ell_0=0$. The mapped ordinates follow the
same interpolation and boundary rules as `LOG_DISCOUNT`. Zero-rate curves
evaluate the weights against the mapped node values on each query.

| `LogDfScheme_`      | Mapped log-DF shape                        | Minimum future zero-rate nodes |
|---------------------|--------------------------------------------|--------------------------------|
| `LOG_LINEAR`        | piecewise linear                           | 1                              |
| `LOG_CUBIC_NATURAL` | natural cubic with zero endpoint curvature | 2                              |
| `MIXED`             | linear head and natural-cubic tail         | 3                              |

Consequently the schemes have exactly the shared log-DF boundary policy: before the
anchor, linear and mixed clamp to zero while natural cubic extends its first polynomial;
beyond the last node, every scheme uses the final two-node log-DF secant. Zero rates are
not interpolated directly. The day count is used both for the node mapping and for every
query date; it must support context-free `YearFrac(anchor,date)` evaluation. For example,
ACT/365L requires schedule context and is therefore not a valid direct curve basis.

`DiscountZeroRate_` remains a zero-rate representation after calibration, cloning, and
archive round trips. `NX()` is the number of future nodes and `ApplyDX` bumps the stored
zero rates in future-date order, rather than bumping their mapped log discount factors.
Core callers construct it with `NewDiscountZeroRate(name, ccy, anchor, futureDates,
zeroRates, dayCount, scheme, base)`; the public C++, Python, and Excel equivalents are
listed in the [public API guide](../public-api.md).

For calibration, scalar `initialGuess_` is a decimal continuously compounded zero rate
copied to every free node; `initialGuessPerNode_`, when supplied through the core or
public C++ spec, is one such rate per future node in the same order. LOG_DISCOUNT retains
its separate flat-rate-to-log-DF default seed.

Stored zero rates may be zero or negative but must be finite. The exponential keeps every
finite curve-component discount factor positive.

### Persistence contract

Piecewise-linear discount curves use the archive-backed `DiscountPWLF` schema.
Zero-rate curves use the `DiscountZeroRate_v1` schema, which stores the anchor,
future dates, zero rates, day count, interpolation scheme, and optional base curve.
Piecewise-constant discount curves created by `NewDiscountPWC` support pricing,
fitting, cloning, and base-curve layering, but they do not have an archive schema
and are not persistable. Calling their `Write` operation throws a DAL exception
that identifies persistence as unsupported; applications must retain the knot
dates, right-hand forward values, currency, and optional base needed to
reconstruct the curve.

## Deriving Market Rates from the Curve

Once $f(t)$ — hence $P(\cdot,\cdot)$ — is known, observable rates follow from
no-arbitrage relations.

**Forward LIBOR / IBOR.** A simply-compounded forward rate for the accrual period
$[T, T+\tau]$ is

$$
L(T, T+\tau) = \frac{1}{\tau}\left( \frac{1}{P(T, T+\tau)} - 1 \right),
$$

where $\tau$ is the year fraction under the relevant day-count convention. This is
the standard relation that a forward rate agreement has zero value at inception.

**Swap par rate.** The fixed rate that makes a vanilla swap worth zero is the
ratio of the floating-leg PV to the fixed-leg annuity, both computed from the same
discount factors.

These relations turn the curve into a pricing engine for the calibration
instruments (deposits, futures/STIR, swaps).

## Multi-Curve Framework

Post-2008 markets discount and forecast on *different* curves. The framework
supports this through **base-curve layering**: a curve's discount factor is the
product of its own factor and that of an optional base curve,

$$
P(t_1,t_2) = P_{\text{spread}}(t_1,t_2)\,\cdot\,P_{\text{base}}(t_1,t_2).
$$

The typical construction uses an OIS curve as the base for discounting, with
tenor-specific spread curves layered on top to forecast each IBOR tenor (1M, 3M,
6M, ...). Discounting requests are routed to the appropriate collateral curve,
falling back to OIS when a specific collateral curve is absent; forecasting is
routed to the relevant tenor curve, falling back to the single discount curve in a
single-curve setup.

The `CollateralType_` enum distinguishes only the curve families the framework
actually builds (OIS, GC); tenor-specific collateral is **not** encoded as a
distinct enum value. The `CollateralType_Libor(tenor)` factory therefore returns
`GC` and ignores its `tenor` argument — tenor distinctions live on the
projection-curve side (the `useProjectionCurve_` / `forecastTenor_` fields of
`RateIndexConvention_`), not on the collateral type.

Because the spread is multiplicative in discount factors (additive in the
integrated forward rate), the dependency of derived curves on their base is exact
and is tracked so that a bump to the base curve flows consistently through every
curve that layers on it — the basis for bump-and-reprice risk.
For `ZERO_RATE`, the stored $z_i$ describe the continuously compounded spread
component: $\ell_{\text{total}}(t)=\ell_{\text{zero}}(t)+\ell_{\text{base}}(t)$.
They are not the absolute zero rates of the multiplied curve.

## Calibration as a Root-Finding Problem

Calibration finds curve parameters $x$ (forward rates, node log DFs, or node zero
rates) that reprice a set of market instruments. For each instrument $j$ define a
**residual**

$$
r_j(x) = \text{model rate}_j(x) - \text{market rate}_j,
$$

and seek $x$ with $r_j(x) = 0$ for all $j$. Each residual is a smooth function of
$x$ through the discount-factor integrals, so the system can be solved by
Newton-type iteration, and the Jacobian $\partial r_j/\partial x_i$ is available
analytically via AAD.

### Underdetermination and Smoothness

A piecewise-linear curve carries $2K$ parameters but the market often quotes fewer
than $2K$ instruments, so the system is **underdetermined**: multiple curves can
reprice the data. The exact solver prefers small weighted parameter movements
at each local linearisation. For a full-row-rank Jacobian $J(x)$, its Newton
direction solves

$$
\min_s \; \tfrac{1}{2}\,s^{\mathsf T} W s
\quad \text{subject to} \quad J(x)s = -r(x),
$$

with $W$ a symmetric positive-definite weight matrix. Choosing $W$ to penalise
differences between neighbouring knots (a tridiagonal smoothing operator)
suppresses spurious oscillation between instrument maturities. The mechanics of
this local direction, backtracking, and the approximate-fit variant for inconsistent
quotes are covered in [Underdetermined search](../methodology/underdetermined_search.md).
This step rule does not guarantee a unique nonlinear solution or a global minimum
of the total displacement from the initial guess. Generic joint calibration with
an explicitly requested inverse uses the distinct fixed-subspace selection described
in [Generic joint quote DV01](joint-quote-risk.md#calibration-and-the-selected-solution).

Because the smoothing penalty is evaluated in the parameter vector's native space,
`ZERO_RATE` (penalising curvature in $z$) and `LOG_DISCOUNT` (penalising curvature
in $\ell = -z\tau$) generally select different fitted curves from the same
instruments and smoothing weight — the two are alternative coordinates with
distinct solution paths, not a re-expression of a single curve.

`APPROXIMATE` stops when the residual norm reaches `fitTolerance_`; it does not
continue to a unique, Jacobian-independent curve inside that feasible region. Consequently,
`ANALYTIC` and `BUMPED` can follow different local linearisations and return different
parameter vectors while both satisfy the documented fit tolerance. Use one Jacobian mode
consistently when curve-level reproducibility matters. `BUMPED` remains the compatibility
reference for results produced before a representation gained AAD support; exact-mode tests
separately require analytic and bumped curves to agree.

### Bootstrapping Order

Instruments are ordered by maturity, but the calibration solves all residuals
together rather than fixing successive pillars in separate solves. Knots can be
supplied by the caller, taken from the instrument
maturities, or formed from the union of both. After the solve, repricing residuals
(RMS and maximum absolute error) quantify the fit quality, and the effective
(weighted) Jacobian inverse is retained so that risk sensitivities can be obtained
without re-solving the system. That inverse carries a `tolerance_` factor from the
solver's residual scaling — see [Yield-Curve Jacobian and Inverse-Jacobian
Risk](jacobian-risk.md) before consuming it.

### Curve Instrument Date and Tenor Conventions

The discount-factor index `DF_` (in `dal-cpp/dal/indice/index/ir.hpp`) fixes the
date semantics of curve instruments. Its `maturity_` and `start_` cells may each
hold a fixed date, a number-of-days offset, or a tenor offset. Both offsets are
measured **from the fixing date**, not from the start date. A forward-started
quote with `"2Y"` as `start_` and `"3Y"` as `maturity_` therefore matures at
$T_{\text{fixing}} + 3Y$, not at $T_{\text{fixing}} + 2Y + 3Y$. Leaving `start_`
empty denotes the usual spot-started index.

### Single-Curve AAD Calibration Internals

When `CurveJacobianMode_::ANALYTIC` is set and the calibration is eligible, the
residual function `YieldCurveCalibrationFunc_` in
`dal-cpp/dal/curve/calibration.cpp` overrides `Underdetermined::Function_::Gradient`
to supply an AAD-tape Jacobian instead of returning `nullptr` (which would trigger
dense bumping). PWC, PWL, log-DF, and zero-rate curves are all built through the same
`CurveDefinition_`, `CurveParameterLayout_`, and scalar-templated factory used by the
passive residual path.

**TapeGuard.** Each analytic-Jacobian cycle is bracketed by `TapeGuard_`, an RAII
scope that calls `Dal::AAD::Rewind` on the active tape at construction and (via its
destructor) at scope exit, even on exception. `Rewind` resets the tape's write
cursor so the next recording reuses the already-allocated node blocks, avoiding
the free/re-allocate cycle of `Clear` on every iteration; the reused storage is
overwritten in place by the next forward pass. The guard does **not** open a
recording — the recording is opened explicitly by `AnalyticJacobian` after
`RegisterIndependent` (the native registration order).

**Eligibility predicate.** `EligibleForAnalyticJacobian()` is a pure query over
member state: every implemented curve representation is admitted at the curve-method
gate, while the path still requires `calibrateDiscountCurve_ == true` and checks that
every instrument passes `InstrumentEligibleForAnalyticJacobian`. Each fall-through path emits a `NOTICE`
naming the offending condition. The predicate never throws — ineligibility routes
through `return nullptr` so the solver dense-bumps. The verdict is evaluated once
per `CalibrateYieldCurve` call and cached in the solver's `analyticEligibility_`
member, so every `NOTICE` fires at most once.

Per-instrument eligibility requires the instrument to:

- Have a type among `Deposit_`, `FRA_`, `Future_`, and `Swap_` (the set for which
  templated `Tape::Rate_<T_>` subclasses exist).
- **Not** use a projection curve (`useProjectionCurve_ == false`), so forecast
  equals discount (both read from the single calibrated curve).
- Trade at the curve anchor date (`TradeDate() == today_`), because the
  templated rates read $P(\text{tradeDate}, p)$ from the calibrated curve
  directly. Spot-started instruments trade before their effective start, so the
  real trade date — not `TimeSpan().first` — must be checked.

**Analytic Jacobian construction.** `AnalyticJacobian` performs one reverse sweep
per residual row:

1. Register the flat solver vector in layout order. PWC contributes one right-hand
   forward per knot; PWL contributes interleaved left/right forwards; log-DF contributes
   future-node log DFs; and ZERO_RATE contributes future-node continuously compounded
   decimal rates. Both pinned representations keep their storage anchor fixed at zero.
2. Open the recording with `Dal::AAD::NewRecording(*tape)`.
3. Forward pass: build the selected `Tape::Discount*_<Number_>` through
   `BuildDiscountCurveT`, construct each `Tape::Rate_<Number_>` via
   `PrecomputeT<Number_>()`, and evaluate residuals.
4. For each row $i$: seed $\bar r_i = 1$, propagate to start,
   and harvest every applicable flat parameter adjoint as
   $\partial r_i / \partial x_j$. `HarvestCurveJacobian` clears independent leaf
   adjoints after extraction; propagation consumes intermediate adjoints.

The native single-result path supports every eligible representation and is
harvested at full width. Maturity-based truncation is intentionally avoided because
payment lags and business-day adjustments can move a curve read beyond an instrument's
nominal maturity.

**Forward Jacobian at the solution.** The solver's convergence branch can capture
an unscaled forward Jacobian $J$ at the solved $x^\star$ by calling
`func.Gradient(x, f)` once at the solution and copying the returned Jacobian. This is requested only
when `jacobianMode_ == ANALYTIC AND solveMode_ == EXACT AND eligible`; callers
pass `nullptr` otherwise so the solver leaves the output empty. The output appears
on `CurveCalibrationDiagnostics_::jacobian_` (shape $m \times n_{\mathrm{params}}$), unscaled
— it is the plain $J$ before the solver's `DivideRows(tol_)` row-scaling.
`CurveCalibrationOptions_::computeForwardJacobian_` defaults to `true`; setting
it to `false` skips this at-solution sweep and leaves `jacobian_` empty.

## Construction Pipeline

```text
market instruments (deposits, STIR, swaps)
        │  define residuals r_j(x) = model_j(x) − market_j
        ▼
underdetermined solver  (local min ½‖s‖²_W  s.t. J(x)s=−r(x))
        │  Jacobian via AAD; smoothness via weight matrix W
        ▼
curve parameters x   (PWC: K, PWL: 2K, log DF / zero rate: K future nodes)
        │  typed integration or interpolation with passive geometry
        ▼
discount factors  P(t₁,t₂) = exp(ℓ(t₂)−ℓ(t₁)) × P_base
        │
        ▼
multi-curve routing: OIS discounting + tenor forecasting
```

## Joint Simultaneous Calibration and AAD Analytic Jacobian

`CalibrateJointMultiCurve` (`dal-cpp/dal/curve/jointcalibration.hpp`) solves
all discount and forward curves simultaneously from one **stacked parameter
vector** $x$. Each curve is declared by a `JointCurveDeclaration_` and the
joint spec carries a single `solveMode_`, `tolerance_`, and `smoothingWeight_`.
The smoother is **block-diagonal**: each declaration's own layout-defined parameters are
penalised independently, so a knot perturbation on the OIS curve does not
directly enter the 3M-curve's smoothing norm.

### AAD Analytic Jacobian

The joint calibration residual function overrides
`Underdetermined::Function_::Gradient` (`dal-cpp/dal/curve/jointcalibration.cpp`)
with a backend-neutral reverse-sweep Jacobian. On an eligible spec the solver
receives an exact analytic Jacobian $J_{ij} = \partial r_i / \partial x_j$
rather than running $P+1$ dense-bump evaluations.

**Recording contract.** The native AAD contract is:

$$
\text{Rewind} \rightarrow \text{RegisterIndependent}(x_k) \;\forall k \;
\rightarrow \text{NewRecording} \rightarrow \text{forward pass} \rightarrow
\text{per-row } \{\text{ZeroAdjoints},\; \bar{r}_i = 1,\;
\text{PropagateToStart},\; \text{harvest}\}.
$$

Each declaration contributes a flat slice in public declaration order: $K$ PWC values,
$2K$ interleaved PWL values, $K$ future-node log DFs, or $K$ future-node zero rates.
Joint log-DF and zero-rate definitions prepend `today_` as their pinned storage anchor
without changing the declaration's public future-knot vector.

**Tape-layer primitives.** The scalar-templated curve and routing types are:

| Type                              | Role                                                     | Header                             |
|-----------------------------------|----------------------------------------------------------|------------------------------------|
| `Tape::DiscountPWC_<T_, B_>`      | Typed PWC-forward integration with optional typed base   | `dal-cpp/dal/curve/ycconst.hpp`    |
| `Tape::DiscountPWLF_<T_, B_>`     | Typed PWL-forward integration with optional typed base   | `dal-cpp/dal/curve/ycpwlf.hpp`     |
| `Tape::DiscountLogDF_<T_, B_>`    | Typed log-DF interpolation for all `LogDfScheme_` values | `dal-cpp/dal/curve/yclogdf.hpp`    |
| `Tape::DiscountZeroRate_<T_, B_>` | Typed zero-rate mapping and log-DF interpolation         | `dal-cpp/dal/curve/yczerorate.hpp` |
| `Tape::JointCurveBlock_<T_>`      | Multi-curve discount/forward routing in the `T_` domain  | `dal-cpp/dal/curve/jointycctx.hpp` |
| `Tape::JointRate_<T_>`            | Projection-capable rate base over a joint block          | `dal-cpp/dal/curve/jointrate.hpp`  |

`BuildDiscountCurveT` dispatches once from each declaration's `CurveDefinition_` to
the required typed curve. The AAD path uses a two-pass build: discount declarations first,
then forward declarations with either an empty/passive base or a
`DiscountCurve_<Number_>` base from the same solve. This applies uniformly to PWC, PWL,
log-DF, and zero-rate curves, so the reverse sweep propagates OIS adjoints through any
base-layered representation.

**OIS-discount vs IBOR-projection routing.** The OIS-discount slice (where
$\text{forecast} = \text{discount}$) rides the inherited
`Swap_::PrecomputeT<T_>` -- both the AAD path and the double path share the
identical simple-rate arithmetic, so the Jacobian is correct. The IBOR
projection slice (where $\text{forecast}(3M) \neq \text{discount}(OIS)$) is
priced through the new `Tape::JointRate_<T_>` hierarchy:
`DepositRateProj_<T_>`, `ForwardRateProj_<T_>` (covering FRA and Future), and
`SwapRateProj_<T_>`, each reading both a discount and a forecast curve via the
`JointCurveBlock_<T_>` routing context.

**Eligibility.** The AAD path engages only when every joint declaration
satisfies:

- `parameterization_` is one of `PIECEWISE_CONSTANT_FWD`, `PIECEWISE_LINEAR_FWD`,
  `LOG_DISCOUNT`, or `ZERO_RATE`; the latter two accept any log-DF interpolation scheme,
- every instrument is a `Deposit_`, `FRA_`, `Future_`, or `Swap_` (including
  `OISSwap_`, which inherits `Swap_` and rides `Swap_::PrecomputeT<T_>`),
- `liborBasis_ == ACT_365F` (required by the templated simple-rate instrument
  arithmetic),
- forward declarations project and resolve their target collateral against a discount
  declaration in the same spec; base layering may combine any implemented pair of curve
  representations.

Joint declarations always use strictly-future knot dates. ZERO_RATE may be used for a
discount declaration, a forward declaration, or both, and may be mixed with the other
representations. Public C++ and Python expose `CalibrateJointMultiCurveBundle`;
Excel exposes `CALIBRATE.JOINTMULTICURVE`. The
[generic joint quote-risk guide](joint-quote-risk.md) describes construction,
inverse retention, and provenance on those surfaces.

Each failing condition emits a one-time `NOTICE` naming the declaration index
and the condition; the solver then dense-bumps unchanged. The verdict is
evaluated once per `CalibrateJointMultiCurve` call and cached, so every
`NOTICE` fires at most once.

**Options and result.** `JointMultiCurveCalibrationOptions_` carries the
`CurveJacobianMode_ jacobianMode_` field, defaulting to `ANALYTIC` (matching
the single-curve default). The single-arg `CalibrateJointMultiCurve(spec)`
delegates to the two-arg overload with a default-constructed options, so
existing callers exercise the AAD path on eligible specs.

The `JointMultiCurveCalibrationResult_` struct provides
`jacobianAtSolution_` -- the unscaled analytic forward Jacobian
$d(\text{residual}_i) / d(\text{param}_j)$ at the solved point, shape
`(totalResiduals) x (totalFreeParams)`. Populated only when
`jacobianMode_ == ANALYTIC` AND the spec is eligible AND
`solveMode_ == EXACT` AND `computeJacobianAtSolution_ == true`; empty otherwise.
`computeJacobianAtSolution_` defaults to `true` to preserve the existing
diagnostics surface. The result owns a passive `Matrix_<>`. Internally, the
analytic gradient provider returns an `XCurveJacobian_`
(`dal-cpp/dal/curve/curvejacobian.hpp`), the same dense subclass used by the
single-curve AAD path.

`computeEffJacobianInverse_` is a separate opt-in, defaulting to `false`.
For an exact underdetermined solve it selects the initial-Jacobian subspace;
for a square solve it retains the local weighted mapping. The result reports
inverse availability, mapping, actual Jacobian mode, and the declaration ranges.
See [Generic joint quote DV01](joint-quote-risk.md) for the scaling and
recalibration contract.

**Native AAD coverage.** The analytic path produces a correct Jacobian, verified
by element-wise agreement against a central finite-difference bump of the
joint residual function. The oracle tests live at
`dal-cpp/tests/curve/test_joint_analytic_jacobian.cpp`.

### Joint vs staged calibration drift

`CalibrateJointMultiCurve` (simultaneous) and `CalibrateMultiCurve` (sequential
stages) both repricing the same instrument set to the same `fitTolerance_` do
not produce byte-identical curves: the joint solve lands a few parts in
$10^7$ off the staged solve on the OIS slice and up to a few parts in $10^5$
on the 3M slice. The drift is expected and is not a bug — it is the
mathematical consequence of solving the two curves together rather than one at
a time.

When both paths base-layer the 3M forward over the OIS discount curve (the
joint path via `JointCurveDeclaration_::baseLayeredOverDiscount_`, the staged
path via `ApplyStageDefaults`), both smoothers act on the OIS **spread**
forward $f_{\text{abs}} - f_{\text{ois}}$, so the stored 3M curves are
structurally identical (`DiscountPWLF_` with base = OIS). This eliminates the
much larger representation-mismatch drift (around $3\times10^{-4}$ on the 3M
short end) that appears when the two paths smooth different quantities.

The residual drift has two sources:

- **OIS slice (BAR-B, informational).** The joint OIS slice is co-determined
  with the 3M-spread slice: the OIS columns of the joint Jacobian carry entries
  from the 3M residual rows (IBOR annuities discount through OIS), and the
  3M-spread parameters depend on the OIS base. The coupled solve therefore lands
  the OIS knots a few $10^{-7}$ off the OIS-only staged solve. Base layering
  widens this slightly (from $\sim4\times10^{-8}$ to $\sim6\times10^{-7}$)
  because the spread smoothing couples the OIS and 3M-spread searches more
  strongly.
- **3M slice (BAR-C, informational).** With both paths smoothing the spread,
  the residual drift is the OIS-slice difference above propagating through the
  3M base handle, plus a small boundary contribution at the 1Y and 10Y knots
  where the piecewise-linear system is least constrained. The 2Y–7Y core agrees
  to $\sim10^{-7}$ (the OIS-agreement level); the maximum is $\sim2.4\times10^{-5}$
  at the 1Y pillar — about $14\times$ tighter than the baseless default.

These drift figures are reported by the example
`dal-cpp/examples/curves/joint_multi_curve_calibration/joint_multi_curve_calibration.cpp`
as informational measurements (BAR-B, BAR-C), not gated. The example's sole
pass/fail gate (BAR-A) checks that both paths converge and reprice every
instrument to `10 * fitTolerance_`. A curve-routing bug — for example, the joint
3M leg fixing off the wrong curve — would show up at the $10^{-2}$ level, far
above the measured drift, so the informational diagnostic still discriminates
correct wiring from mis-routing.

## Examples

The snippets below are condensed from the standalone example programs under
`dal-cpp/examples/` and adapt their real call sequences. They show the public
calibration surface declared in `dal-cpp/dal/curve/calibration.hpp`,
`dal-cpp/dal/curve/curveblock.hpp`, and `dal-cpp/dal/curve/ycinstrument.hpp`.
Class and enum names, factory functions, and include paths match the current
source; see the citations in each example.

### Single-curve bootstrap from deposits, futures, and swaps

This mirrors `dal-cpp/examples/curves/euribor3m_curve/euribor3m_curve.cpp`: a classic
single-curve Euribor 3M bootstrap that discounts and forecasts off one curve
(no OIS data). The instrument set is deposit + STIR futures + vanilla swaps,
assembled into a `CurveCalibrationSpec_` and solved by `CalibrateYieldCurve`.
See [`dal-cpp/examples/curves/euribor3m_curve/`](../../dal-cpp/examples/curves/euribor3m_curve)
for a runnable version.

```cpp
// from dal-cpp/examples/curves/euribor3m_curve/euribor3m_curve.cpp
#include <dal/curve/calibration.hpp>
#include <dal/curve/ycinstrument.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/protocol/rateconvention.hpp>
#include <dal/time/date.hpp>
#include <dal/time/daybasis.hpp>
#include <dal/time/holidays.hpp>
#include <dal/time/periodlength.hpp>

using namespace Dal;

// Trade date and spot, on the TARGET calendar (Euribor T+2).
const Date_ today(2026, 4, 30);
const Holidays_ target("TARGET");

// Single-curve conventions: forecast routes to the discount curve.
RateIndexConvention_ euribor3m = Ccy::Conventions::LiborIndex()(Ccy_("EUR"));
euribor3m.useProjectionCurve_ = false;            // single curve: 3M forecast == discount
euribor3m.forecastTenor_       = PeriodLength_("3M");
euribor3m.dayBasis_            = DayBasis_("ACT_360");
euribor3m.fixingHolidays_      = target;
euribor3m.accrualHolidays_     = target;

RateLegConvention_ fixedLeg = Ccy::Conventions::SwapFixedLeg()(Ccy_("EUR"));
fixedLeg.paymentFrequency_ = PeriodLength_("12M");
fixedLeg.dayBasis_         = DayBasis_("30_360");
fixedLeg.accrualHolidays_  = target;
fixedLeg.paymentHolidays_  = target;

RateLegConvention_ floatLeg = Ccy::Conventions::SwapFloatLeg()(Ccy_("EUR"));
floatLeg.paymentFrequency_ = PeriodLength_("3M");
floatLeg.dayBasis_         = DayBasis_("ACT_360");

// Instruments: a 3M cash deposit, a serial 3M future, and a vanilla IRS.
const Handle_<YCInstrument_> deposit(new Deposit_(today,
                                                  spot,
                                                  Date::AddMonths(spot, 3),
                                                  0.021990,            // 3M cash rate
                                                  euribor3m));
const Handle_<YCInstrument_> future(new Future_(today,
                                                Date_(2026, 6, 17),  // IMM settle (3rd Wed)
                                                Date_(2026, 9, 16),  // underlying 3M end
                                                0.0224992,           // convexity-adjusted rate
                                                euribor3m,
                                                0.0));
const Handle_<YCInstrument_> swap(new Swap_(today,
                                            spot,
                                            Date::AddMonths(spot, 60), // 5Y
                                            0.0279255,                  // mid swap rate
                                            fixedLeg,
                                            euribor3m,
                                            floatLeg));

// Assemble the spec: one pillar per instrument maturity, piecewise-linear forwards,
// EXACT solve. (For an overdetermined system — more quotes than free knots — switch
// solveMode_ to CurveSolveMode_::Value_::APPROXIMATE; see the multi-curve example.)
CurveCalibrationSpec_ spec;
spec.today_                 = today;
spec.ccy_                   = "EUR";
spec.curveName_             = "euribor3m";
spec.targetCollateral_      = CollateralType_(CollateralType_::Value_::OIS);
spec.calibrateDiscountCurve_ = true;
spec.parameterization_      = CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD;
spec.knotPolicy_            = CurveKnotPolicy_::Value_::INPUT;
spec.liborBasis_            = DayBasis_("ACT_365F");
spec.instruments_           = {deposit, future, swap};
spec.knotDates_             = {deposit->TimeSpan().second,
                               future->TimeSpan().second,
                               swap->TimeSpan().second};

const CurveCalibrationResult_ result = CalibrateYieldCurve(spec);

// Read discount factors and continuously-compounded zero rates off the calibrated curve.
for (const int months : {6, 12, 24, 60, 120}) {
    const Date_ d   = Date::AddMonths(today, months);
    const double df = (*result.curve_)(today, d);
    const double yf = static_cast<double>(d - today) / 365.0;
    const double z  = -std::log(df) / yf;       // continuously-compounded zero
    // ...
}
```

The `CurveCalibrationDiagnostics_` returned in `result.diagnostics_` carries
per-instrument market/model rates and residuals, plus `rmsResidual_` and
`maxAbsResidual_`; the `effJacobianInverse_` matrix maps quote bumps to
forward-rate parameters without re-solving. Note that its units include an extra
`tolerance_` factor (the solver scales residuals by `1/tolerance_` before forming
the pseudoinverse), so a sensitivity transform must read
`r = gᵀ · effJacobianInverse_ / tolerance_` — see [Yield-Curve Jacobian and
Inverse-Jacobian Risk](jacobian-risk.md). Exact solves populate it by
default; `CurveCalibrationOptions_::computeEffJacobianInverse_ = false` skips
the pseudoinverse construction and leaves the matrix empty.

API citations:

- `CurveCalibrationSpec_` fields and `CalibrateYieldCurve` overloads — `dal-cpp/dal/curve/calibration.hpp`.
- `Deposit_`, `Future_`, `Swap_` constructors — `dal-cpp/dal/curve/ycinstrument.hpp`.
- `DiscountCurve_::operator()(Date_, Date_)` returns the discount factor — `dal-cpp/dal/curve/discount.hpp`.

### Sequential multi-curve calibration (OIS discounting + tenor forecasting)

This mirrors `dal-cpp/examples/curves/curve_calibration/curve_calibration.cpp`. Two
stages share a knot grid: stage 1 calibrates the OIS discount curve from OIS
deposits and OIS swaps; stage 2 calibrates the 3M forecasting curve from FRAs
and IRS, holding the discount curve fixed. Each stage quotes 20 instruments
onto 9 knots, an overdetermined system, so both stages use the least-squares
`APPROXIMATE` solver. See
[`dal-cpp/examples/curves/curve_calibration/`](../../dal-cpp/examples/curves/curve_calibration)
for a runnable version.

```cpp
// from dal-cpp/examples/curves/curve_calibration/curve_calibration.cpp
#include <dal/curve/calibration.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/piecewiselinear.hpp>
#include <dal/curve/ycimp.hpp>
#include <dal/protocol/collateraltype.hpp>

// Stage 1 — OIS discount curve.
CurveCalibrationSpec_ oisStage;
oisStage.today_                = today;
oisStage.ccy_                  = "USD";
oisStage.curveName_            = "ois";
oisStage.targetCollateral_     = CollateralType_(CollateralType_::Value_::OIS);
oisStage.solveMode_            = CurveSolveMode_::Value_::APPROXIMATE;
oisStage.fitTolerance_         = 1e-8;
oisStage.knotDates_            = {Date::AddMonths(today, 1),  Date::AddMonths(today, 3),
                                  Date::AddMonths(today, 6),  Date::AddMonths(today, 12),
                                  Date::AddMonths(today, 24), Date::AddMonths(today, 36),
                                  Date::AddMonths(today, 60), Date::AddMonths(today, 84),
                                  Date::AddMonths(today, 120)};
oisStage.instruments_          = /* OIS deposits + OISSwap_ handles */;

// Stage 2 — 3M forecasting curve, discount curve held fixed.
CurveCalibrationSpec_ liborStage;
liborStage.today_                 = today;
liborStage.ccy_                   = "USD";
liborStage.curveName_             = "libor3m";
liborStage.calibrateDiscountCurve_ = false;          // forecast-only stage
liborStage.targetCollateral_      = CollateralType_(CollateralType_::Value_::OIS);
liborStage.targetTenor_           = libor3m.forecastTenor_;  // PeriodLength_("3M")
liborStage.knotDates_             = oisStage.knotDates_;
liborStage.solveMode_             = CurveSolveMode_::Value_::APPROXIMATE;
liborStage.fitTolerance_          = 1e-8;
liborStage.instruments_           = /* FRA_ + Swap_ handles */;

MultiCurveCalibrationSpec_ multi;
multi.name_       = "usd_example";
multi.ccy_        = "USD";
multi.liborBasis_ = libor3m.dayBasis_;
multi.stages_     = {oisStage, liborStage};

const MultiCurveCalibrationResult_ result = CalibrateMultiCurve(multi);

// Reprice a 3x6 FRA off the calibrated multi-curve block.
const CurveBlock_ bundle("usd_example",
                         "USD",
                         result.discountCurves_,
                         result.forwardCurves_,
                         libor3m.dayBasis_);
const auto fraRate = fra3x6->Precompute(Handle_<YieldCurve_>());
const double modelFra = (*fraRate)(bundle);
```

Same-currency staged quote risk requires square, full-rank EXACT stages.
The core overload taking only a `StagedMultiCurveCalibrationRecord_` after
the specification captures one discount stage and one forecast stage.
Use `StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT` to capture one OIS
discount stage followed by one or more distinct forecast tenors on the same
valuation date. Each forecast stage uses that fitted OIS curve for discounting
and as its base. Each instrument selects the forecast tenor declared by its
own stage.

```cpp
StagedMultiCurveCalibrationRecord_ record;
const auto fitted = CalibrateMultiCurve(sharedDiscountSpec, StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT, &record);
```

An empty `record.unavailableReason_` after the call identifies a usable
record. Each stage owns its fitted curve, effective spec
with resolved knots, free-parameter descriptors and solution. For input quote
`i` in stage `s`, `record.stages_[s].residualRowByInput_[i]` indexes
`fitted.diagnostics_[s].residuals_`. Both indices are zero-based and local
to that stage.

For a trade with native PV gradients on the discount and forward parameters,
concatenate the gradients in stage order and call `MapStagedQuoteRisk` from
`dal/curve/quoteriskmapping.hpp`. For the unscaled model-rate residuals,
let $A$ be the discount stage Jacobian, $C_s$ the forecast stage Jacobian and
$B_s$ the forecast residual Jacobian with respect to discount parameters.
The capture of $B_s$ holds the
native forward parameters fixed and varies the discount curve on both its
discounting and forward-base routes.

The mapping solves $C_s^T v_s=g_s$ for each forecast stage, then
$A^T u=g_0-\sum_s B_s^T v_s$ using the recorded factors. Each forecast
contribution enters the same discount quote axis. On success, `sensitivities_`
lists the discount then forecast quote derivatives in each stage's original input order, in PV
currency per unit decimal quote. Each stage retains its calibration tolerance
in `spec_.tolerance_`. The factor diagnostics expose the reciprocal infinity-norm
condition number. The shared OIS mode requires a finite reciprocal condition
above 64 times binary64 machine epsilon. `transposeBackwardErrors_` reports the componentwise backward
error of each solve in stage order, with a limit of $10^{-12}$. A failed
mapping returns `unavailableReason_` and empty numeric vectors.

For portfolio risk, bind the record to the pricing market with the fitted
discount and forward handles. The market component names are caller-defined.

```cpp
RateQuoteRiskProvenanceConfig_ config{"EUR", {{"stage:0", "ESTR"}, {"stage:1", "Euribor6M"}, {"stage:2", "Euribor3M"}}};
auto source = BuildStagedMultiCurveQuoteRiskProvenance(record, market, config);
auto risk = AggregateRatePortfolioQuoteRisk(trades, market, {source});
```

The factory checks that all stage factors, fitted handles, solutions and
input quote sequences belong to the same calibration. A mixed record raises
`QUOTE_RISK_STAGED_CAPTURE_MISMATCH` before portfolio pricing.
The factory captures the valuation time and fixing snapshot. Aggregation
checks both and the fitted handles before collecting trade gradients. The
discount gradient includes direct discounting and the forward curve's base
dependency. Each eligible trade contributes its complete gradient to its PV
currency total. Bucket keys have the form `stage:s:i`, where `i` is the
zero-based input quote ordinal within stage `s`. Buckets carry the signed
PV derivative per unit decimal quote and its product with $10^{-4}$ as DV01.
`StagedMapping()` exposes the captured stages and their individual tolerances.
The shared OIS mode records its mapping version in the quote axis and state.
The two-stage mode keeps its original axis and state identities.
Shared OIS risk uses an isolated scalar pricing tape when the caller has
an active AAD recording or vector adjoint mode. This preserves the caller's
graph and recording mode.
For an XCCY trade, this same-currency source produces a trade metadata row
with `STAGED_MULTI_CURVE_XCCY_TRADE_UNSUPPORTED` in `originalNodeRiskReason_`.
Eligible same-currency trades in the portfolio still contribute their full buckets.

Read `unavailableStage_` and `unavailableReason_` when a record cannot
support risk. A stage-count error identifies the bundle. A successful ordinary
fit, including an approximate fit, still contributes its curve and diagnostics.
Staged risk accepts the built-in deposit, FRA, STIR, future, swap and OIS swap
pricing implementations. A custom subclass can override ordinary pricing, so
its fitted curve is retained with a risk rejection.

An empty instrument handle identifies its original input index. A duplicate
forecast tenor identifies the stage and tenor. If a stage
raises a calibration or pricing exception, the recording overload returns the
completed stages and the error text. The one-argument call propagates the
exception.

The installed C++ facade accepts an explicit capture request and carries the
record alongside the ordinary curve maps and diagnostics.

```cpp
const auto bundle = CalibrateMultiCurveBundle(sharedDiscountSpec, StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT);
market.curveComponents_["ESTR"] = bundle.discountCurves_.at(CollateralType_("OIS"));
market.curveComponents_["Euribor6M"] = bundle.forwardCurves_.at(PeriodLength_("6M"));
market.curveComponents_["Euribor3M"] = bundle.forwardCurves_.at(PeriodLength_("3M"));
auto source = BuildStagedMultiCurveQuoteRiskProvenance(bundle, market, config);
auto risk = AggregateRatePortfolioQuoteRisk(trades, market, {source});
```

The boolean overload selects two-stage capture for `true` and returns a null
`riskRecord_` for `false`. The dedicated factory reports
`bundle QUOTE_RISK_STAGED_RECORD_NOT_REQUESTED` for this result.

API citations:

- `OISSwap_` and `FRA_` constructors — `dal-cpp/dal/curve/ycinstrument.hpp`.
- `MultiCurveCalibrationSpec_` and `CalibrateMultiCurve` — `dal-cpp/dal/curve/calibration.hpp`.
- `CurveBlock_` multi-curve constructor — `dal-cpp/dal/curve/curveblock.hpp`.

### Flat starting curve for synthetic examples

When no market quotes are available (e.g. building a market to derive implied
quotes), a flat forward curve is built directly with `NewDiscountPWLF`. This is
the helper used in both `curve_calibration.cpp` and
`xccy_curve_calibration.cpp` (see
[`dal-cpp/examples/curves/curve_calibration/`](../../dal-cpp/examples/curves/curve_calibration)
and
[`dal-cpp/examples/curves/xccy_curve_calibration/`](../../dal-cpp/examples/curves/xccy_curve_calibration)):

```cpp
// from dal-cpp/examples/curves/curve_calibration/curve_calibration.cpp (MakeFlatDiscountCurve)
#include <dal/curve/piecewiselinear.hpp>
#include <dal/curve/ycimp.hpp>

const Vector_<Date_> knots = {Date::AddMonths(today, 1),  Date::AddMonths(today, 3),
                              Date::AddMonths(today, 6),  Date::AddMonths(today, 12),
                              Date::AddMonths(today, 24), Date::AddMonths(today, 36),
                              Date::AddMonths(today, 60), Date::AddMonths(today, 84),
                              Date::AddMonths(today, 120)};
const Vector_<> values(knots.size(), 0.02);   // flat 2% forward rate

// Layer an optional base curve by passing it as the last argument (multi-curve
// spread construction — see the multi-curve framework above).
Handle_<DiscountCurve_> flat(
    NewDiscountPWLF("flat", "USD", PiecewiseLinear_(knots, values, values)));
```

API citations:

- `PiecewiseLinear_(knots, fLeft, fRight)` — `dal-cpp/dal/curve/piecewiselinear.hpp`.
- `NewDiscountPWLF(name, ccy, fwds, base)` — `dal-cpp/dal/curve/ycimp.hpp`.

### Joint simultaneous multi-curve calibration

This mirrors `dal-cpp/examples/curves/joint_multi_curve_calibration/joint_multi_curve_calibration.cpp`.
The joint path solves OIS discount and IBOR-3M forward curves in one
`CalibrateJointMultiCurve` call over a stacked parameter vector, rather than the
two staged `CalibrateMultiCurve` calls illustrated above. See
[`dal-cpp/examples/curves/joint_multi_curve_calibration/`](../../dal-cpp/examples/curves/joint_multi_curve_calibration)
for a runnable version. Each declaration contributes one `JointCurveDeclaration_`
that names its collateral, tenor, and whether it calibrates a discount or forward
slot; the spec carries the single shared `solveMode_` and `fitTolerance_`.

```cpp
// from dal-cpp/examples/curves/joint_multi_curve_calibration/joint_multi_curve_calibration.cpp
JointCurveDeclaration_ oisDecl;
oisDecl.curveName_            = "joint_ois";
oisDecl.instruments_          = market.ois;
oisDecl.knotDates_            = knots;
oisDecl.targetCollateral_     = CollateralType_(CollateralType_::Value_::OIS);
oisDecl.calibrateDiscountCurve_ = true;

JointCurveDeclaration_ liborDecl;
liborDecl.curveName_            = "joint_3m";
liborDecl.instruments_          = market.libor;
liborDecl.knotDates_            = knots;
liborDecl.targetCollateral_     = CollateralType_(CollateralType_::Value_::OIS);
liborDecl.targetTenor_          = market.forecastTenor;
liborDecl.calibrateDiscountCurve_ = false;
// Base-layer the 3M forward over the OIS discount so the smoother acts on the
// spread forward (matches the staged path's ApplyStageDefaults).
liborDecl.baseLayeredOverDiscount_ = true;

JointMultiCurveCalibrationSpec_ jointSpec;
jointSpec.today_          = today;
jointSpec.ccy_            = ccy.String();
jointSpec.liborBasis_     = market.liborBasis;
jointSpec.solveMode_      = CurveSolveMode_::Value_::EXACT;
jointSpec.curves_         = {oisDecl, liborDecl};

const auto jointResult = CalibrateJointMultiCurve(jointSpec);
```

API citations:

- `JointCurveDeclaration_` and `CalibrateJointMultiCurve` — `dal-cpp/dal/curve/jointcalibration.hpp`.
- See [Joint simultaneous calibration and AAD analytic Jacobian](#joint-simultaneous-calibration-and-aad-analytic-jacobian)
  for the joint-vs-staged drift analysis and the stacked AAD Jacobian.

### Log-discount curve across all three schemes

This mirrors `dal-cpp/examples/curves/interpolate_curve/interpolate_curve.cpp`. The
program calibrates the same instrument set three times under `LOG_DISCOUNT`,
varying only `logDfScheme_` across `LOG_LINEAR`, `LOG_CUBIC_NATURAL`, and
`MIXED`, then compares the solved node discount factors, the 1-year forward
rates at each node, and the per-scheme repricing residuals. See
[`dal-cpp/examples/curves/interpolate_curve/`](../../dal-cpp/examples/curves/interpolate_curve)
for a runnable version. See [Log-Discount Curve](log-discount.md) for the
boundary, extrapolation, and column-order contracts that distinguish the three
schemes.

```cpp
// from dal-cpp/examples/curves/interpolate_curve/interpolate_curve.cpp
CurveCalibrationSpec_ spec;
spec.today_            = today;
spec.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
spec.knotPolicy_       = CurveKnotPolicy_::Value_::INPUT;
spec.solveMode_        = CurveSolveMode_::Value_::EXACT;
spec.liborBasis_       = DayBasis_("ACT_365F");
spec.knotDates_        = PtirdsKnotDates();
spec.instruments_      = PtirdsInstruments(today);
spec.logDfScheme_      = scheme;   // one of LOG_LINEAR, LOG_CUBIC_NATURAL, MIXED

const auto result = CalibrateYieldCurve(spec);
const auto* curve = dynamic_cast<const DiscountLogDF_*>(result.curve_.get());
REQUIRE(curve, "calibrated curve is not a DiscountLogDF_");
const Vector_<> nodeDf = curve->NodeDF();      // P(today, nodeDate) per storage node
```

API citations:

- `CurveCalibrationSpec_::logDfScheme_` — `dal-cpp/dal/curve/calibration.hpp`.
- `DiscountLogDF_::NodeDates()`, `NodeDF()`, `NodeLogDF()` — `dal-cpp/dal/curve/yclogdf.hpp`.

## See Also

- [Underdetermined search](../methodology/underdetermined_search.md) — the optimisation method
  that performs the calibration solve.
- [Cross-currency calibration](../ccy-curves/pricing-calibration.md) — extends this framework to a
  cross-currency basis curve.
- [AAD methodology](../methodology/aad/README.md) — supplies the analytic Jacobian used in calibration
  and the curve risk sensitivities.
- [Log-Discount Curve](log-discount.md) — scalar-generic log-DF interpolation and
  its pinned-anchor column layout.
- [Script Engine](../methodology/script_engine.md) — the preprocessing and evaluation pipeline for
  script-based payoff descriptions.
