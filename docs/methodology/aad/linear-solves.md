# Recorded Linear Solves

Native linear solves record one reverse event for an entire system. Use dense
coordinates for derivatives with respect to physical matrix entries or packed
coordinates for symmetric and banded parameterizations. The checked overloads
also return solve-accuracy reports.

## Recorded Dense Linear Solves

`Dal::AAD::LinearSolve` in `dal/math/aad/linearsolve.hpp` composes a dense
`AX = B` solve with ordinary native expressions in an explicit recording scope.
The three overloads accept active A/active B, passive A/active B or active
A/passive B. A fully passive solve uses the numeric
[linear-solve operator](../matrix.md#dense-linear-solve-pullback).

```cpp
#include <dal/math/aad/linearsolve.hpp>
#include <dal/math/aad/native.hpp>

AAD::RecordingScope_ scope;
AAD::Number_ input;
scope.RegisterInput(input, 3.0);
scope.StartRecording();
SquareMatrix_<> a(1);
a(0, 0) = 2.0;
Matrix_<AAD::Number_> b(1, 1);
b(0, 0) = input;
auto x = AAD::LinearSolve(&scope, a, b);
AAD::Number_ objective = x(0, 0) * x(0, 0);
scope.FinishRecording();
scope.ClearAdjoints();
AAD::NativeOperations_::SetSeed(objective, 1.0);
scope.Reverse();
const double gradient = AAD::NativeOperations_::ReadAdjoint(input); // 1.5
scope.Close();
```

The recording owns factors, the solution and slot bindings independently of
caller matrices. A solve records zero-edge output slots and one reverse event.
Each scalar/vector channel solves `A^T Lambda = W` and accumulates
`bar-B += Lambda`, `bar-A += -Lambda X^T` into active entries. Aliases add their
contributions. Passive A omits the matrix contribution. Output seeds are
consumed; input accumulation and immutable caches survive repeated sweeps.
The existing full, suffix and prefix reverse methods preserve operator ordering.
Suffix restoration releases discarded caches before rewinding slots; closing
the scope releases all event storage. Tape copying and moving are unsupported.

Finite tape budgets admit event descriptors, table capacity, caches and reverse
scratch before allocation and refund failed allocations. Table growth includes
the old and new storage while both exist. The budget peak includes admitted
reservations even if a later allocation fails. Returned X container storage
belongs to the caller's buffer context; its slots belong to the tape. Retained
caches suspend request-buffer accounting, while reverse scratch can obey both
the tape and request-buffer ceilings. Those scratch measurements overlap and
must not be added as separate RSS contributions.

The call requires the scope's owner thread and RECORDING state, compatible
dimensions, live active inputs, finite values and valid pivot tolerance.
Numerical policies match the numeric operator. Construction/reverse failure
invalidates the graph and rejects adjoint reads until reset; a subsequent
independent scope can recover. Optional lifetime diagnostics additionally reject
stale source epochs/generations. Default builds retain the existing raw Number
lifetime contract. This overload family provides first-order dense-entry
derivatives. Packed symmetric and banded parameters use the
[coordinate overloads](#recorded-solve-coordinates). Higher order and public user
callbacks require separate support.

`LinearSolveWithDiagnostics` in `dal/math/aad/linearsolvediagnostics.hpp`
accepts the same three activity combinations and pivot tolerance. Its
`DiagnosedLinearSolveResult_` owns `solution_` and passive `diagnostics_` with
the [numeric diagnostic definitions](../matrix.md#optional-solve-diagnostics).
It reuses one factorization for the solution, diagnostics and repeated reverse;
diagnostic values create no native nodes and are not differentiated.

```cpp
#include <dal/math/aad/linearsolvediagnostics.hpp>

auto result = AAD::LinearSolveWithDiagnostics(&scope, a, b);
AAD::Number_ objective = result.solution_(0, 0) * result.solution_(0, 0);
const double reciprocal = result.diagnostics_.reciprocalConditionInfinity_;
```

The detached report remains readable after input-container mutation, checkpoint
restoration or recording close. Its output Numbers follow the ordinary tape
lifetime contract. Cached diagnostic values and construction scratch belong to
the tape account; the returned report is copied into caller-budget storage
before output publication. Allocation or diagnostic inverse-range failure
invalidates the graph and refunds uncommitted storage. The ordinary `LinearSolve`
retains its existing cache and work. Diagnostic computation adds the numeric
diagnostic cost and one caller-owned vector of per-RHS errors.

## Recorded Solve Accuracy

`LinearSolveWithAccuracy` in `dal/math/aad/linearsolveaccuracy.hpp` records a
dense solve with an explicit [accuracy policy](../matrix.md#explicit-forward-and-transpose-accuracy).
It supports the same three activity combinations as the ordinary dense solve.
The returned `CheckedLinearSolveResult_` owns `solution_`, forward `diagnostics_`
and an opaque `event_` identity. The event retains one checked numeric cache;
its physical transpose and declared limits remain fixed across reverse sweeps.

```cpp
#include <dal/math/aad/linearsolveaccuracy.hpp>

const LinearSolveAccuracyPolicy_ policy{1e-12, 1e-12};
auto result = AAD::LinearSolveWithAccuracy(&scope, a, b, policy);
AAD::Number_ objective = result.solution_(0, 0) * result.solution_(0, 0);
scope.FinishRecording();
scope.ClearAdjoints();
AAD::NativeOperations_::SetSeed(objective, 1.0);
const auto reports = AAD::ReverseWithSolveAccuracy(&scope);
const auto& errors = reports.Report(result.event_).transposeBackwardErrors_;
```

The transpose check uses the actual seeds accumulated from ordinary expressions
and later events. Report rows identify RHS columns; report columns identify AAD
channels, including zero channels. Scalar mode and vector width one are distinct.
Each owning entry retains its event/recording identity, unique reverse invocation
identity and mode. Entries follow execution order. Repeated reverse returns a
new invocation; earlier reports remain detached historical values.

`ReverseSuffixWithSolveAccuracy` and `ReversePrefixWithSolveAccuracy` take the
scope and checkpoint explicitly. They report only events executed in that
window. Looking up an absent or discarded event throws. Restoring a suffix never
reuses its event identity. Reports remain readable after source destruction,
restore and scope close; their active solution Numbers retain the tape lifetime
contract.

The ordinary `scope.Reverse()` also enforces checked-event limits, without
collecting reports. A policy, numerical, contribution or allocation failure
invalidates the graph and returns no collection, including reports prepared by
earlier events in the same sweep. Existing native adjoints are not rolled back;
reads remain rejected until cleanup.

Returned diagnostics, report matrices and entry storage obey caller buffer
budgets. Event caches and reverse scratch obey tape budgets; scratch can also
overlap the caller ceiling. The optional interface adds physical residual checks
and report storage. It supplies first-order dense derivatives; packed parameters
use the [checked coordinate interface](#recorded-coordinate-accuracy).

## Recorded Solve Coordinates

`dal/math/aad/linearsolvecoordinates.hpp` adds `AAD::LinearSolve` overloads
for a `LinearSolveCoordinates_` layout, packed parameters and a dense RHS.
The [numeric layout](../matrix.md#symmetric-and-banded-solve-coordinates) defines
parameter order: lower-triangle row order for symmetric matrices, or the actual
in-band entries in row order, excluding boundary padding. The three activity
combinations are active parameters/active RHS, passive parameters/active RHS
and active parameters/passive RHS. Fully passive calls use
`CoordinateLinearSolvePullback_` directly.

```cpp
#include <dal/math/aad/linearsolvecoordinates.hpp>
#include <dal/math/aad/native.hpp>

using namespace Dal;

AAD::RecordingScope_ scope;
AAD::Number_ coupling;
scope.RegisterInput(coupling, 1.0);
scope.StartRecording();
const auto layout = LinearSolveCoordinates_::Symmetric(2);
const Vector_<AAD::Number_> parameters = {3.0, coupling, 2.0};
Matrix_<> rhs(2, 1);
rhs(0, 0) = 1.0;
rhs(1, 0) = 2.0;
auto x = AAD::LinearSolve(&scope, layout, parameters, rhs);
AAD::Number_ objective = 3.0 * x(0, 0) - x(1, 0);
scope.FinishRecording();
scope.ClearAdjoints();
AAD::NativeOperations_::SetSeed(objective, 1.0);
scope.Reverse();
const double gradient = AAD::NativeOperations_::ReadAdjoint(coupling); // -1.4
scope.Close();
```

One event owns the numeric cache and the packed active bindings. It publishes
one zero-edge slot per solution entry, without expanding parameters to a dense
active matrix or recording fixed out-of-band zeros. Symmetric off-diagonal
gradients add both physical-entry contributions; they are not averaged.
Repeated parameters and aliases shared with the RHS or surrounding expressions
accumulate into their original slots. An active parameter whose value is zero
still receives its derivative.

Scalar and vector sweeps, output-seed consumption, checkpoints, thread ownership,
failure invalidation and tape/caller budgets follow the recorded dense-solve
contract. Source containers may change after capture; retained factors, solution
and bindings remain owned by the event. Passive parameters omit parameter
contraction, including its unused overflow checks. Only exact-zero seed channels
skip reverse work; requested nonfinite contributions invalidate the recording.

For p parameters and m RHS columns, the event retains O(p) parameter bindings
and contracts gradients in O(pm), with O(p+nm) reverse outputs. LU factors remain
dense, so factorization costs O(n^3) and transpose substitution costs O(n^2m).
These ordinary coordinate overloads provide first-order derivatives. Physical
accuracy checks and owning reports use the optional interface below.

## Recorded Coordinate Accuracy

`dal/math/aad/linearsolvecoordinateaccuracy.hpp` adds
`AAD::LinearSolveWithAccuracy` for a layout, packed parameters, dense RHS and
explicit accuracy policy. Parameters and RHS can both be active, or either can
be passive. It returns the same `CheckedLinearSolveResult_` as dense checked
solves, so full, suffix and prefix collection can include both event families.

```cpp
#include <dal/math/aad/linearsolvecoordinateaccuracy.hpp>

AAD::RecordingScope_ scope;
AAD::Number_ offDiagonal;
scope.RegisterInput(offDiagonal, 1.0);
scope.StartRecording();
Vector_<AAD::Number_> parameters{AAD::Number_(3.0), offDiagonal, AAD::Number_(2.0)};
Matrix_<> rhs(2, 1);
rhs(0, 0) = 1.0;
rhs(1, 0) = 2.0;
auto checked = AAD::LinearSolveWithAccuracy(
    &scope, LinearSolveCoordinates_::Symmetric(2), parameters, rhs,
    LinearSolveAccuracyPolicy_{0.0, 0.0});
AAD::Number_ objective = 2.0 * checked.solution_(0, 0) - checked.solution_(1, 0);
scope.FinishRecording();
scope.ClearAdjoints();
AAD::NativeOperations_::SetSeed(objective, 1.0);
const auto reports = AAD::ReverseWithSolveAccuracy(&scope);
const auto& errors = reports.Report(checked.event_).transposeBackwardErrors_;
// offDiagonal's adjoint is -1.0; errors(0, 0) is zero.
scope.Close();
```

The event owns one [checked physical coordinate cache](../matrix.md#checked-coordinate-accuracy),
captured policy and O(p) active parameter bindings. Symmetric off-diagonal
gradients sum both physical contributions; zero-valued parameters retain risk.
Reverse contracts directly into p parameter contributions without a dense
matrix gradient. Passive parameters omit unused parameter work and overflow.
The physical factorization, condition estimate, transpose and residual work
remain dense. Packing does not provide a sparse or tridiagonal solver.

Forward limits apply before output publication. Transpose limits apply to the
actual seeds accumulated through expressions and later events, including
ordinary `scope.Reverse()`. Per-invocation report axes, identities, historical
ownership and failure behavior follow [recorded solve accuracy](#recorded-solve-accuracy).
The report covers m RHS columns by actual AAD channels, including zeros.
No derivative clipping, automatic regularization or relaxed pivot policy occurs.

Returned diagnostics, solution containers and reports obey caller buffer
budgets. Retained cache/bindings and reverse scratch obey tape budgets; report
allocation precedes scratch so the caller peak includes their overlap. A failed
capture publishes no outputs. A failed reverse returns no partial collection
and invalidates adjoint reads, while earlier successful reports stay readable.
The interface provides first-order physical-system derivatives. Related
recorded operators share the accuracy-report collection contract.
See [implicit roots](implicit-roots.md) and [sampled PDE theta steps](pde-theta-steps.md).
