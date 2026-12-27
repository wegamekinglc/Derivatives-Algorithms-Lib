# Structured Scalar Script Risk

Use `ValueByMonteCarloWithRisk` for the default script payoff and an ordered
selection of first-order sensitivities. The result owns its risk coordinates
and the provenance needed to interpret them after pricing has completed.
For several outputs, see [weighted risk](weighted-risk.md) and
[script Jacobians](script-jacobians.md).

## Public Result Validation

Public Monte Carlo valuation requires both the reported mean and requested
sensitivities to be finite. An invalid sensitivity raises `InvalidRisk` with the
output and input names; a non-finite aggregate mean raises `InvalidPayoff`.
This validation does not make an undefined local derivative mathematically valid.
For example, the native derivative of `sqrt(0)` is infinite. A finite reported value is
therefore insufficient evidence of differentiability at an endpoint.

## Structured Scalar Risk Results

`ValueByMonteCarloWithRisk` in `dal-public/src/value.hpp` runs one valuation and
returns a passive `Script::RiskResult_`. Its default simulation enables native
AAD. For price-only execution, set `enableAad_ = false` and leave
`secondOrderInputs_` empty. Omitted inputs then select no risk columns.
Selecting [second-order inputs](monte-carlo-second-order.md) enables AAD
independently of the flag.

The output ID is `payoff`; its raw Jacobian always has shape `(1, n)`, including
`(1, 0)` for an explicit empty input selection. Omitted native inputs select all columns;
explicit IDs select and reorder them. Model IDs are `model:<ordinal>` and script
constant IDs are `constant:<ordinal>`. These IDs are local to the stored complete
axis definition and numeric snapshot. Display labels do not determine extraction.
Coordinates retain native units and optional physical units. BS and correlated
BS units follow their typed parameter layout; other model families and arbitrary
script constants retain an unknown physical unit. No currency or financial
scale is inferred from a display name. Explicit empty native inputs preserve the
smoothed native estimator; they do not switch to passive hard decisions.

`Jacobian()` returns raw derivatives. `ReportedJacobian()` returns a separate
matrix with each requested positive finite reporting factor applied once.
`SecondOrderValues()` returns the diagonal in `SecondOrderNames()` order.
With `fullHessian_ = true`, both axes of `Hessian()` follow that same order,
independently of the first-order column selection. Otherwise the matrix is empty.
`LegacyValues()` projects `PV`, raw first derivatives, selected diagonal
entries and any requested cross derivatives. It rejects colliding display
keys. Equal model and script display names remain distinct in structured columns.
Getters expose no active numbers and do not rerun calculation.

`numericPayloadBudgetBytes_` bounds returned value and raw-Jacobian numeric
storage. It excludes metadata, source storage, worker/tape memory and getter
copies. Ordinary script valuation validates path count, selection, factors
and budget before date capture, history resolution, compilation and worker
submission. An AMC cashflow source resolves valuation settings before planning
the risk selection. Nonfinite requested values or derivatives and reporting
overflow fail before result publication.

The result retains the resolved evaluation date, model-data JSON snapshot,
complete numeric coordinate axis, product definition, simulation settings and
the actual observation keys/frozen historical values from preparation. Native
LSM `RetrainedBump` uses the method label `NativeAADWithRetrainedPolicySecant`;
its policy secant is not represented as a wholly analytic derivative. Paths per
replicate and actual pricing-replicate count are explicit. An expired result
is labelled `Expired` and its stored path count is the requested count. No
uncomputed standard error is supplied.

The lower-level `Script::ProjectMonteCarloRiskResult` in
`dal/script/riskresults.hpp` converts an existing `SimResults_` without valuation
or a reverse sweep. It divides the payoff sum by the positive path count once;
existing mean gradients are copied unchanged. Its provenance is caller-supplied
conversion metadata and cannot certify execution. The public valuation entry
constructs provenance from its own sealed preparation.

Python exposes keyword-only `RiskRequest_` and `MonteCarlo_ValueWithRisk`.
Result properties are read-only; matrix/container getters return detached
copies. Excel uses immutable request/result handles and `RISKRESULT.GET.*`
getters. A zero-column Jacobian spills one blank Excel cell; `GET.SHAPE` reports
the exact `(1, 0)` extent. See the [C++ guide](../../public-api.md#structured-script-risk),
[Python guide](../../python/README.md#structured-script-risk) and
[Excel guide](../../excel/script-settings.md#structured-script-risk).
