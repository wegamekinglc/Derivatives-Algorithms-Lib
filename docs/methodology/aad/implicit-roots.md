# Implicit-Root Adjoints

Use an owning implicit-root linearization to propagate adjoints through a
converged equation candidate. Use the recorded overload to compose that
pullback with native expressions and other events in the same recording.
See the [recorded operator example](examples.md#recorded-operators-and-curvature).

## Owning Implicit-Root Linearization

`ImplicitRootLinearization_` in `dal/math/optimization/implicitroot.hpp` maps
adjoints of a supplied root candidate to its equation inputs. For the square
equation $R(\theta,q)=0$, capture the residual, complete parameter Jacobian
$J=R_\theta$ and input Jacobian $K=R_q$ together at the supplied point. Then
solve $J^T\lambda=w$ and return $\bar q=-K^T\lambda$. Add any direct objective
dependence on $q$ separately.

The caller supplies the candidate and local root branch. The operator does
not run a nonlinear solver or differentiate a finite number of its iterations.
For a stationarity equation, supply its complete derivative, including
residual-Hessian terms. A Gauss–Newton approximation defines a different map.

The equation is evaluated once at owning copies of the candidate and inputs.
The captured result owns its point, residuals, accuracy policy, input Jacobian
and one checked parameter-Jacobian cache. The equation object and original
containers may be destroyed afterward. Repeated and concurrent const reverse
requests use independent results and scratch.

```cpp
#include <dal/math/optimization/implicitroot.hpp>

class QuadraticEquation_ final : public Dal::ImplicitRootEquation_ {
public:
    Dal::ImplicitRootEvaluation_ Evaluate(const Dal::Vector_<>& theta,
                                          const Dal::Vector_<>& q) const override {
        return {Dal::Vector_<>{theta[0] * theta[0] - q[0]},
                Dal::SquareMatrix_<>(1, 2.0 * theta[0]), Dal::Matrix_<>(1, 1, -1.0)};
    }
};

const QuadraticEquation_ equation;
const Dal::ImplicitRootAccuracyPolicy_ accuracy{Dal::Vector_<>{1e-12}, 1e-12};
const Dal::ImplicitRootLinearization_ root(equation, Dal::Vector_<>{2.0},
                                          Dal::Vector_<>{4.0}, accuracy);
const auto risk = root.Reverse(Dal::Matrix_<>(1, 1, 1.0));
// risk.inputs_(0, 0) is 1/4; the candidate -2 gives -1/4.
```

Each finite nonnegative `residualAbsoluteLimits_` entry is an inclusive limit
in that equation's units. `Residuals()` and `Policy()` retain the observations
and limits. Admitting a nonzero residual gives a linearization at that candidate;
it does not certify root or sensitivity error. A zero limit requires the
observed residual to be exactly zero. Physical Jacobian condition is reported
separately by `ReciprocalJacobianConditionInfinity()`.

With $n>0$ parameters, $k\geq0$ inputs and $m>0$ independent root-seed columns,
`Reverse` accepts an $n\times m$ matrix and returns $k\times m$ `inputs_` plus
$m$ actual `transposeBackwardErrors_`. Each transpose solve must meet the
declared finite limit in $[0,1]$. Zero input rows retain the seed/report column
axis and still perform the requested accuracy checks. Invalid shape/range,
singular Jacobians, unsupported normalized inverse range in condition
measurement, failed accuracy or overflowing requested risks reject the request.
Nonzero contraction operands whose product rounds to zero also reject, even
when the exact final sum would be representable. Representable subnormal
products remain supported. The transpose report does not certify contraction
rounding. A rejected reverse leaves the owning cache usable for subsequent
supported requests.

Capture uses dense factorization and condition work, with retained storage
$O(n^2+nk+n+k)$. Reverse costs $O(m(n^2+nk))$ and returns $O(km+m)$ storage,
with $O(n)$ local transpose scratch. It reuses the factorization and contracts
input risks directly. Caller buffer budgets include actual retained capacity
and overlapping scratch. This interface uses owning double-valued points and
results.

## Recorded Implicit Roots

`AAD::ImplicitRootWithAccuracy` in `dal/math/aad/implicitroot.hpp` records the
same complete equation linearization in an explicit native scope. It accepts
a passive candidate, `Vector_<AAD::Number_>` equation inputs and the explicit
accuracy policy. Its `CheckedImplicitRootResult_` owns a vector of output
Numbers, passive forward diagnostics and a shared `SolveAccuracyEvent_` token.

Using the quadratic equation above:

```cpp
#include <dal/math/aad/implicitroot.hpp>
#include <dal/math/aad/native.hpp>

Dal::AAD::RecordingScope_ scope;
Dal::AAD::Number_ q;
scope.RegisterInput(q, 4.0);
scope.StartRecording();
auto root = Dal::AAD::ImplicitRootWithAccuracy(
    &scope, equation, Dal::Vector_<>{2.0}, Dal::Vector_<Dal::AAD::Number_>{q}, accuracy);
Dal::AAD::Number_ objective = 3.0 * root.parameters_[0] + q;
scope.FinishRecording();
scope.ClearAdjoints();
Dal::AAD::NativeOperations_::SetSeed(objective, 1.0);
const auto reports = Dal::AAD::ReverseWithSolveAccuracy(&scope);
const double risk = Dal::AAD::NativeOperations_::ReadAdjoint(q); // 7/4
scope.Close();
```

The candidate selects the local branch and supplies the exact forward values.
Each Number input declares a differentiable equation slot; repeated aliases
sum their contributions. Direct objective input dependence composes through
ordinary expressions. Zero equation inputs remain supported. One event owns
the numeric cache and input/output bindings. It evaluates the equation once
at owning doubles and retains no callback or nonlinear iteration graph.
The recording must still be active when evaluation returns; a callback that
ends recording causes capture to fail before any root output is published.

Forward `diagnostics_` owns `residuals_`, `policy_` and
`reciprocalConditionInfinity_`. The captured-point interpretation and complete
stationarity Jacobian requirements above also apply here. For each AAD channel,
reverse solves one transpose RHS formed from all parameter seeds. Its actual
error report is therefore **1-by-channel-width**, including exact-zero channels.
Root, dense and coordinate events share full, suffix and prefix report collection,
checkpoint ordering and invocation identities. Ordinary `scope.Reverse()` also
enforces the declared transpose limit. Historical reports and diagnostics remain
readable after restoration or close; output Numbers follow the tape lifetime.

Returned vectors, diagnostics and invocation reports obey caller budgets.
Capture first constructs the validated numeric linearization in the caller
context, then deep-copies it into the event without another factorization.
This keeps callback-managed buffers outside event ownership; their side effects
remain caller-owned if the callback throws. Caller peak includes staged bindings,
numeric construction and the overlap with returned outputs/diagnostics.
Retained cache/bindings and reverse scratch obey tape budgets; with a caller
budget active, the same scratch also counts toward its peak alongside reports.
These overlapping measurements describe the same allocation. Failed capture
publishes no root outputs. Failed reverse, unsupported numerical range or
nonfinite accumulated input risk invalidates the recording and returns no
partial collection. The interface provides first-order C++ equation derivatives.
