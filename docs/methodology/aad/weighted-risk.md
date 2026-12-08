# Weighted Script Risk

## Weighted Script Risk Results

`ValueByMonteCarloWithWeightedRisk` in `dal-public/src/value.hpp` returns an
owning passive `Script::WeightedRiskResult_` for one fixed weighted objective.
Select scalar slots using `request.selection_.outputs_`; omitted outputs select
`payoff`. Omitted weights are ones. Signed and zero weights are allowed, while
every selected component must remain finite even at weight zero. Empty, repeated
or unknown outputs, incompatible weights, exercise and fully expired products
fail before historical resolution or worker submission.

The driver evaluates the script once per path, gathers the requested slots and
constructs one weighted native root. Each path reverses its suffix once; each
batch reverses its prefix once. Constants, direct inputs, historical values and
aliases use the same recording lifecycle. The scalar objective specialization
has no weighted buffers or per-path selection branch.

`OutputAxis()`, `Weights()` and `ComponentMeans()` preserve requested order.
`WeightedValue()` is the objective mean; `Jacobian()` has shape `(1, n)` and
contains its mean gradient. Native gradients are not divided again during
projection. `ReportedJacobian()` applies selected input factors to a detached
copy. The complete input axis and actual preparation provenance are retained.
The result owns all these passive values and exposes no recording state.
Nonfinite projection errors identify the weighted objective's ordered component
IDs and weights; risk errors also identify the selected input coordinate.

The exact retained numeric budget is
`sizeof(double) * (1 + n + 2 * components)`: objective value, raw gradient,
component means and weights. Metadata, source snapshots, temporary worker/tape
storage and detached getter copies are outside this budget. Explicit empty
native inputs preserve AAD smoothing and the `(1, 0)` shape; disabling AAD
explicitly selects price-only execution and rejects nonempty risk selection.
See the [C++ example](../../public-api.md#weighted-script-risk).

Python exposes `WeightedRiskRequest_`, `MonteCarlo_ValueWithWeightedRisk` and
`Product_Get_RiskOutputs`. Typed requests/settings are copied before releasing
the GIL, and the passive result's matrix/container getters return independent
copies. The [Python reference](../../python/README.md#weighted-script-risk) describes
the keyword-only entry and read-only properties.

Excel uses immutable weighted request/result handles. Output-axis and component
tables retain IDs/labels/slots and selected weights/means, while raw/reported
gradients keep one row. Stored snapshot getters share the scalar result's
conversion rules and perform no valuation. See the
[worksheet reference](../../excel/README.md#weighted-script-risk).

## Native Request Planning

`ScriptRiskOutputAxis` reads the indexed product's scalar slots. The default
payoff has ID `payoff`. Other scalar slots use `output:<ordinal>` and retain
the variable label separately. The axis contains scalar slots only.
`PlanWeightedRiskRequest` resolves ordered choices and finite passive weights,
reuses input and reporting checks, and enforces the retained numeric payload.
The owning plan captures the valuation date and native or price-only choice
before history resolution or pricing. Prepared-axis validation checks identity
again after preparation. See [the native request types](../../../dal-cpp/dal/script/weightedrisk.hpp).
