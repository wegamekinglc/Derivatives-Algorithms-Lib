# Interpolation

This note describes the one- and two-dimensional interpolators exposed by the
`Dal::Interp` namespace (`dal-cpp/dal/math/interp/`). The focus is the mathematical
definition of each scheme, the boundary conditions it accepts, and where in the library
each is used. All one-dimensional interpolators inherit from `Interp1_` and are constructed
through factory functions rather than directly.

## Common Interface

Every one-dimensional interpolator is a `Storable_` subclass of `Interp1_`
(`dal-cpp/dal/math/interp/interp.hpp`) with

$$
\texttt{double operator()(double x) const}, \qquad \texttt{bool IsInBounds(double x) const}.
$$

Linear abscissae must be non-decreasing; cubic and log-linear abscissae must be
strictly increasing. Construction checks the scheme's knot count and requires
matching abscissa and ordinate sizes. Evaluation is by `LowerBound` on the knot vector followed by a
scheme-specific local formula; values exactly at a knot return the knot's $f$ value
without rounding error. The shared linear kernel used internally is

$$
f(x) = f_i + \frac{x - x_i}{x_{i+1} - x_i}\,(f_{i+1} - f_i), \qquad x \in [x_i, x_{i+1}],
$$

implemented by `InterpLinearImplX` in `dal-cpp/dal/math/interp/interp.hpp`.

| Scheme                        | Factory                | Header                                        |
|-------------------------------|------------------------|-----------------------------------------------|
| Linear                        | `Interp::NewLinear`    | `dal-cpp/dal/math/interp/interplinear.hpp`    |
| Log-linear                    | `Interp::NewLogLinear` | `dal-cpp/dal/math/interp/interploglinear.hpp` |
| Cubic spline                  | `Interp::NewCubic`     | `dal-cpp/dal/math/interp/interpcubic.hpp`     |
| Mixed log-DF (linear + cubic) | `NewMixedLogDF`        | `dal-cpp/dal/math/interp/interpmixed.hpp`     |
| Bilinear (2D)                 | `Interp::NewLinear2`   | `dal-cpp/dal/math/interp/interp2d.hpp`        |

## Passive Geometry and Typed Ordinates

Curve calibration also needs the same interpolation definition for passive `double`
values and tape-active `AAD::Number_` values. The interpolation geometry is independent
of the ordinate scalar type, so `dal-cpp/dal/math/interp/interpweights.hpp` separates the
two concerns:

- `LinearWeightGeometry_` and `NaturalCubicWeightGeometry_` store passive abscissae and
  return `(storage index, weight)` pairs for a query;
- `ApplyInterpWeights<T_>` applies those weights to `Vector_<T_>` ordinates.

Thus a value is always evaluated as

$$
f(x) = \sum_j w_j(x) f_j,
$$

where segment selection, knot positions, and weights remain passive while the ordinates
may be `double` or AAD-active. Exact-knot queries return a unit weight. Linear geometry
clamps outside its range. Natural-cubic geometry uses the first or last cubic segment for
extrapolation and generally returns a dense weight vector because a natural spline's
second derivatives depend globally on all ordinates.

The archive-backed `Interp1_` factories provide general-purpose interpolation.
For natural cubic queries with arbitrary `double` ordinates, the geometry
accumulates the weighted sum directly. Log-discount and zero-rate curves use a
prepared path for both passive and tape-active ordinates; it stores elimination
factors and knot curvatures in $O(N)$ space and
[evaluates each query locally](../yield-curves/log-discount.md#natural-cubic).

## Linear

Piecewise-linear interpolation between knots — the degree-one, piecewise-affine kernel
above. It is exact at knots, continuous, and has $O(h^2)$ interpolation error for a
sufficiently smooth scalar function. `IsInBounds` returns true for every query;
outside $[x_1, x_N]$ the kernel clamps to the nearest endpoint value (flat
extrapolation via the `LowerBound` edge cases).

`InterpLinearImplX<T_>` also accepts an active query. Within a segment its query
derivative is the segment slope, and its ordinate derivatives are the linear
weights. Segment selection uses the passive query value. Exact knots (including
repeated knots) return the first matching ordinate, with zero query derivative;
flat extrapolation also has zero query derivative. This branch convention does
not assert differentiability at a knot. The separate passive weight geometry
above differentiates only the ordinates.

Factory: `Interp::NewLinear(name, x, f)` (`dal-cpp/dal/math/interp/interplinear.hpp`).

## Smoothed Linear Fits

`Interp1NewLinearSmoothedAdjacent(name, x, y, smoothing, fitWeights)` fits
ordinates $z$ before constructing an ordinary linear interpolator. For
$\lambda=\texttt{smoothing}$ it minimizes

$$
\sum_{i=0}^{n-1} w_i(z_i-y_i)^2 +
\lambda \sum_{i=0}^{n-2}\frac{(z_{i+1}-z_i)^2}{x_{i+1}-x_i}.
$$

Use at least two strictly increasing finite knots and one finite observation
per knot. Smoothing and weights must be finite and nonnegative. Omit the
weights for a unit fit weight at every point. Positive smoothing allows a
zero weight at any knot as long as at least one weight is positive. With
zero smoothing every weight must be positive. Singular systems and
non-finite fits raise `Exception_`.

The compatibility factory `Interp1NewLinearSmoothed` and Excel's
`Interp1_New_Linear_Smoothed` isolate the first knot. For each edge
$i=1,\ldots,n-2$ they divide its penalty by
$\max(x_i-x_{i-1},10^{-9})$ and allow repeated knots. With positive
smoothing the first weight must be positive and the remaining group
must have a positive weight. The core entry points are `SmoothedAdjacentVals`
and `SmoothedVals`, respectively.

For $x=(0,1,2)$, $y=(1,3,5)$, unit weights and $\lambda=1$, the adjacent
fit returns $(2,3,4)$. The compatibility fit returns $(1,11/3,13/3)$.

## Log-Linear

Interpolates linearly in $\ln f$ rather than in $f$:

$$
f(x) = \exp\!\left( \ln f_i + \frac{x - x_i}{x_{i+1} - x_i}\,(\ln f_{i+1} - \ln f_i) \right).
$$

This is the natural choice for strictly positive quantities that scale geometrically with
the abscissa — discount factors, forward rates, volatilities — because it preserves
positivity exactly: a convex combination of logs can never produce a negative value.

Factory: `Interp::NewLogLinear(name, x, f)` (`dal-cpp/dal/math/interp/interploglinear.hpp`).
Requires $N \ge 2$ and **every $f_i > 0$** (checked at construction). This scheme is the
default for the `LOG_DISCOUNT` curve parameterization — see
[Log-discount curve](../yield-curves/log-discount.md).

## Cubic Spline

A cubic spline through the knots: a piecewise-cubic polynomial on each
$[x_i, x_{i+1}]$ that is $C^2$ continuous, with second derivatives $f''_i$ at the knots
solved once at construction by the standard tri-diagonal elimination (the routine is based
on the *Numerical Recipes* `spline`/`splint` pair). Evaluation between knots uses the local
Hermite form

$$
f(x)=a f_i+b f_{i+1}-\frac{a b h^2}{6}\left[(1+a)f_i''+(1+b)f_{i+1}''\right]
$$

with $h = x_{i+1}-x_i$, $b = (x-x_i)/h$, $a = 1-b$.

The two end conditions are supplied as a `Boundary_(order, value)` pair, where `order`
selects which derivative is pinned at the boundary:

- **Order 1:** `lhs` pins $f'(x_1)$ and `rhs` pins $f'(x_N)$ to its respective
  `value_`.
- **Order 2:** `lhs` pins $f''(x_1)$ and `rhs` pins $f''(x_N)$ to its respective
  `value_`.
- **Order 3:** each endpoint segment's third derivative is pinned to the
  respective `lhs`/`rhs` `value_`.

`Boundary_(2, 0.0)` on both ends gives the classic natural spline (zero end curvature).

Factory: `Interp::NewCubic(name, x, f, lhs, rhs)` (`dal-cpp/dal/math/interp/interpcubic.hpp`).
Supply $N > 2$ and strictly increasing $x$. `IsInBounds` reports whether a query
lies in the knot range; it does not guard evaluation. Outside that range,
`operator()` extends the first or last cubic segment. The curve-specific
natural-cubic weight geometry uses the same polynomial definition. Log-DF curves
apply their own explicit boundary policy; see [Log-discount curve](../yield-curves/log-discount.md).
Archive reconstruction checks the same knot constraints and requires `fpp`
to have one second derivative per knot; malformed archives throw `Exception_`.

## Mixed Log-DF

A composite scheme used by the log-discount curve. The abscissa is the year fraction and
the ordinate is $\ln P$. For compatibility with the existing `MIXED` curve contract, the
scheme is **linear in $\ln P$ through the cutoff** `cutoffYf_` and a cubic spline beyond
the cutoff. The cubic tail uses the configurable `Boundary_` conditions carried by
`MixedSchemeSpec_`; the curve builder supplies natural conditions by default.

The cutoff must coincide with one of the knot abscissae so that both sub-interpolators
reproduce its value exactly. The linear head and cubic tail are built on overlapping
sub-arrays that both include the cutoff knot; because each sub-interpolator is exact at its
own knots, the two pieces agree at the cutoff and the composite curve is $C^0$ continuous
across the join. First- and second-derivative continuity are not imposed. Construction
therefore searches the knot vector for the abscissa equal to `cutoffYf_` rather than
silently snapping an in-between value to a knot.

Factory: `NewMixedLogDF(name, yf, logDF, spec)` where `spec` is a `MixedSchemeSpec_`
carrying `cutoffYf_` and the two cubic `Boundary_` conditions
(`dal-cpp/dal/math/interp/interpmixed.hpp`). This scheme backs the `MIXED` value of
`LogDfScheme_` — see [Log-discount curve](../yield-curves/log-discount.md).

`Tape::DiscountLogDF_` uses storage index $\max(1,N-5)$ as the cutoff.
Both passive and active curves prepare curvatures over the tail and evaluate
locally; zero-rate curves use the same prepared path for their mapped log-DF values.

## Bilinear (2D)

Tensor-product linear interpolation on a rectilinear grid: linear in $y$ along each row,
then linear in $x$ across the two bracketing rows,

$$
f(x, y) = (1-t)\,f(x_{\text{lo}}, y) + t\,f(x_{\text{hi}}, y), \qquad
t = \frac{x - x_{\text{lo}}}{x_{\text{hi}} - x_{\text{lo}}},
$$

with the per-row $f(x_{\text{lo}}, y)$ and $f(x_{\text{hi}}, y)$ obtained by the same
linear interpolation rule as the 1D case. It is implemented by `Interp2Linear_` and constructed through
`Interp::NewLinear2(name, x, y, f)` where `f` is a row-major `Matrix_<>` of shape
$(N_x, N_y)$ (`dal-cpp/dal/math/interp/interp2d.hpp`).
Both axes must be nonempty and non-decreasing. A singleton axis is supported;
queries outside the grid clamp to its boundary values.
The kernel locates each axis once and reads at most four matrix entries.
Repeated $x$ knots select the last matching row, and repeated $y$ knots
select the first matching column.
`AAD::RiskView_` applies the same axis validation when constructed from a grid;
its default constructor represents an empty risk view and returns zero spread.

## Selection Guidance

- Use **linear** for noisy or sparse data where higher-order smoothness would amplify
  noise, and for piecewise-linear forwards in calibration (see
  [Yield curve construction](../yield-curves/construction.md)).
- Use **log-linear** for any strictly positive, geometrically-scaling quantity — discount
  factors and forward rates are the canonical cases.
- Use **cubic** when $C^2$ smoothness matters (e.g. second-derivative-dependent risk) and
  the data is dense enough to support it; pick end conditions deliberately.
- Use **mixed log-DF** when compatibility with DAL's linear-head/natural-cubic-tail
  log-discount convention is required. Use a pure scheme when one interpolation shape is
  desired across the entire curve.
- Use **bilinear** for surfaces quoted on a regular grid (e.g. option volatility by
  expiry and strike).

## Examples

The archive-backed factories are the public general-purpose surface. A linear
interpolator is built and evaluated directly from its knots:

```cpp
// from dal-cpp/dal/math/interp/interplinear.hpp
#include <dal/math/interp/interplinear.hpp>

using namespace Dal;

const Vector_<> x = {1.0, 2.0, 3.0, 5.0, 10.0};
const Vector_<> f = {0.05, 0.06, 0.07, 0.09, 0.12};

std::unique_ptr<Interp1_> interp(Interp::NewLinear("fwd", x, f));
const double v = (*interp)(4.0);   // linear between the knots bracketing 4.0
```

The interpolation schemes that underpin the curve layer are exercised
end to end by the log-discount curve calibration program, which builds the same
curve under `LOG_LINEAR`, `LOG_CUBIC_NATURAL`, and `MIXED` schemes and compares
the resulting node discount factors and forward rates. See
[`dal-cpp/examples/curves/interpolate_curve/`](../../dal-cpp/examples/curves/interpolate_curve)
for a runnable version; its per-scheme calibration call is:

```cpp
// from dal-cpp/examples/curves/interpolate_curve/interpolate_curve.cpp
CurveCalibrationSpec_ spec;
spec.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
spec.solveMode_        = CurveSolveMode_::Value_::EXACT;
spec.logDfScheme_      = LogDfScheme_::Value_::LOG_LINEAR;   // or LOG_CUBIC_NATURAL, MIXED
const auto result = CalibrateYieldCurve(spec);

const auto* logDf = dynamic_cast<const DiscountLogDF_*>(result.curve_.get());
REQUIRE(logDf, "calibrated curve is not a DiscountLogDF_");
const Vector_<Date_> dates = logDf->NodeDates();
const Vector_<> nodeDf = logDf->NodeDF();          // scheme-dependent knot DFs
```

## See Also

- [Log-discount curve](../yield-curves/log-discount.md) — uses log-linear, cubic, and mixed
  interpolation on $\ln P$ as its `LogDfScheme_` parameterization.
- [Yield curve construction](../yield-curves/construction.md) — the piecewise-linear and
  piecewise-constant forward parameterizations are built on the linear kernel.
