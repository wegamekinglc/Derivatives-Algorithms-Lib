# Yield-Curve Calibration Adjoints

## Tape-Layer Primitives for Curve Calibration

Beyond the scalar arithmetic operators and special functions that record
derivatives for pricing, the library provides **templated curve types** under
`namespace Dal::Tape` that extend the tape into yield-curve construction itself.
Each records the dependence of discount factors on the curve's free parameters
so that reverse-mode AAD gives the Jacobian of calibration residuals with
respect to the selected curve coordinates. The underdetermined solver uses
this matrix to compute a step.

### Piecewise-Constant Forward Curve — `Tape::DiscountPWC_<T_, B_>`

```text
dal-cpp/dal/curve/ycconst.hpp
```

This curve stores one typed right-hand forward value per knot and a typed cumulative
integral. Date comparisons, segment selection, and elapsed-day weights remain passive;
the forward values, integral, exponential, and optional base multiplication stay on
`T_`. The passive specialization delegates to `PiecewiseConstant_` for its public
arithmetic contract, while the active specialization records derivatives through the
same piecewise-constant integral.

### Piecewise-Linear Forward Curve — `Tape::DiscountPWLF_<T_, B_>`

```text
dal-cpp/dal/curve/ycpwlf.hpp
```

This curve interpolates forward rates piecewise-linearly on the scalar type `T_` and
integrates to log-discount factors, so every discount-factor read records the
dependence on the $2 \cdot n_{\text{knots}}$ forward-rate parameters
(`fLeftT_`, `fRightT_`). The base type `B_` is a second template parameter:
`B_ = DiscountCurve_<double>` for baseless curves (base treated as a constant);
`B_ = DiscountCurve_<T_>` for base-layered curves, where the base's own
parameters also carry adjoints and the reverse sweep propagates OIS
sensitivities through the base multiplication into the discount-curve free
nodes.

The forward-to-log-DF integration reproduces the four-branch
`PiecewiseLinear_::IntegralTo` logic (below first knot, beyond last knot,
on-knot shortcut, in-range partial trapezoid) with `double` knot abscissae and
`T_` forward values. The running integral is stored in the `Vector_<T_>`
`sofarT_` member, recomputed by `UpdateT()` whenever the forward parameters
change.

### Log-Discount Curve — `Tape::DiscountLogDF_<T_, B_>`

```text
dal-cpp/dal/curve/yclogdf.hpp
```

The curve stores typed node log DFs and passive year fractions. The active
curve applies `LogDfInterpolation_` weights to typed ordinates. The passive
curve prepares cubic curvatures for the same spline. Both share pre-anchor
behavior and right-tail secant extrapolation. Natural-cubic
weights are globally supported; the mixed scheme is local in its linear head and global
within its cubic tail.

All three curve templates accept `B_ = DiscountCurve_<double>` for a passive or absent
base and `B_ = DiscountCurve_<T_>` for a base built in the same recording. The latter
propagates cross-curve adjoints through base composition regardless of representation.

### Joint Multi-Curve Routing — `Tape::JointCurveBlock_<T_>`

```text
dal-cpp/dal/curve/jointycctx.hpp
```

The multi-curve analogue of the single-curve `Tape::YCCtx_<T_>`. It holds one
`const DiscountCurve_<T_>*` per collateral and one per forward tenor, and
provides `Discount(collateral)` and `Forward(tenor, collateral)` reads that
mirror `CurveBlock_`'s routing (including the OIS fallback and the
forward-to-discount fallback). The pointer maps are non-owning references to
curves built in the same `Gradient` call. Unlike `YCCtx_<T_>`, which is bound to
a single curve, `JointCurveBlock_<T_>` enables the multi-curve reads (discount
at one curve, forecast at another) that IBOR-projection instruments require.

### Projection-Capable Rate Base — `Tape::JointRate_<T_>`

```text
dal-cpp/dal/curve/jointrate.hpp
```

A sibling of the single-curve `Tape::Rate_<T_>` (which is bound to `YCCtx_<T_>`
and reads a single curve). `JointRate_<T_>` declares a pure virtual
`T_ operator()(const JointCurveBlock_<T_>& block)` so each subclass can read
both a discount curve AND a forecast curve in the `T_` domain. The three
projection-capable subclasses are:

- `DepositRateProj_<T_>` -- single-period forecast read,
- `ForwardRateProj_<T_>` -- covers FRA and Future (convexity adjustment stays
  `double`),
- `SwapRateProj_<T_>` -- swap par rate with float-leg forecast reads and
  fixed-leg discount reads.

This hierarchy prices the IBOR projection slice of a joint calibration, where
$\text{forecast} \neq \text{discount}$. The OIS-discount slice (where
$\text{forecast} = \text{discount}$) does not need these and rides the
inherited `Swap_::PrecomputeT<T_>`.

### Recording Contract for the Joint Path

Single and joint calibration read all parameter columns. Both can use a
[compiled kernel](engines.md#execution-and-limits) that computes Jacobian
rows in batches. On the tape path, `TapeResidualJacobian`
rewinds through `TapeGuard_`, registers the free parameters in
[layout order](../../yield-curves/jacobian-risk.md#supported-representations-and-column-layouts)
and records all residuals in one forward pass. It calls `HarvestCurveJacobian`
without row widths and returns a dense `XCurveJacobian_`.

In scalar mode, the harvester sets $\bar r_i = 1$ for each row. The first row
always calls `PropagateToStart` over the full recording, even for a leaf.
This consumes outstanding intermediate seeds, so direct callers should
start with clear adjoints to isolate the first residual's derivative.

For multiple rows and at least one column, the harvester can cache one
input adjoint pointer per column for the duration of the call. This requires
the current scalar tape, no reverse-event state, disabled lifetime diagnostics
and no active buffer budget. Reverse events can rebind inputs. Without the
cache, each row calls `PropagateToStart`. With the cache, later rows follow
these rules.

- A leaf (`NumArguments() == 0`) needs no sweep, even on a multi-block tape.
- If the recording's begin and end iterators refer to the same node block
  and the non-leaf root lies in `[begin, end)`, the sweep runs from that root
  (inclusive) back to `begin`. Reverse edges reach only earlier nodes.
- Other non-leaf rows use the full recording, including when the end
  iterator has advanced from a full block to the next block.

Each scalar row reads the requested columns, including aliases, before
clearing every independent input adjoint. An explicit `rowWidths` entry
limits only the number of leading columns copied. The remaining entries
stay zero. Even a zero-width row follows the same propagation and clearing
rules.

## Vector Jacobian Harvesting

Core C++ calibrators that use `HarvestCurveJacobian` can select a fixed vector
width with `AAD::SetNumResultsForAAD(true, width)` before recording. The
harvester requires the current tape, seeds one output per active channel
and calls `PropagateToStart` once per batch in output order.
For dense rows it copies the active channels of each input together.
It clears the input channels and output roots before the next block.
Short rows and a partial last block retain the same
matrix dimensions as scalar harvesting. Scalar mode with width one is the
default. A caller-owned `AAD::TapeCapacityScope_` can bound the retained tape
capacity for the chosen width. The returned matrix uses separate storage.
See [the curve Jacobian harvester](../../../dal-cpp/dal/curve/aadjacobian.cpp),
[yield-curve construction](../../yield-curves/construction.md) and the
[underdetermined search](../underdetermined_search.md).
