# Recording Scopes and Checkpoints

Use `AAD::RecordingScope_` to register independent inputs, build a graph and
extract adjoints while the graph is live. A checkpoint keeps a shared prefix
available for repeated suffixes. See the [recording API](../../../dal-cpp/dal/math/aad/recording.hpp).

## Checkpoints and Tape Reuse

The tape grows with recorded operations. Repeated evaluations can keep a
checkpoint before their repeated work and reuse storage for each suffix.

- A **mark** records a position on the tape.
- **`RewindToMark`** discards everything recorded after the mark, reusing that memory,
  without disturbing the adjoints already accumulated before the mark.

These are the raw tape primitives. An owned recording uses
`MakeCheckpoint()` and `Restore(checkpoint)` to reuse a path suffix.
`Rewind(tape)` resets a raw tape to the beginning of its recording.

This lets a repeated computation (e.g. one Monte Carlo path) record, propagate,
and then rewind, so the tape size is bounded by the work of a *single* repetition
rather than the whole simulation. Propagation can therefore be partitioned into
ranges: from the end to the mark, and from the mark to the start.

## Independent Recording Ownership

`AAD::RecordingScope_` in `dal/math/aad/recording.hpp` owns an independent
recording on the calling thread's default tape. Entry activates and rewinds the
tape; successful closure rewinds it while retaining reusable backend capacity.
The scope is neither copyable nor movable, and its lifetime, operations, and
destruction belong to the creating thread. Separate threads can own separate
recordings. A nested scope throws before changing the outer tape. The curve
`TapeGuard_` delegates to this ownership boundary.

Register inputs before `StartRecording()`, build the graph, and call
`FinishRecording()` before a reverse operation. Repeated sweeps use explicit
clearing and fresh seeds. Extract passive results before calling `Close()`:

```cpp
AAD::RecordingScope_ recording;
AAD::Number_ input;
recording.RegisterInput(input, 3.0);
recording.StartRecording();
AAD::Number_ output = input * input;
recording.FinishRecording();
recording.ClearAdjoints();
AAD::Adjoint(output) = 1.0;
recording.Reverse();
const double derivative = AAD::AdjointValue(input);
recording.Close();
```

## Cleanup and Failure Recovery

If tape capacity runs out during assignment from a `double` or an expression,
or during `RegisterIndependent`, the destination `Number_` keeps its previous
value and binding. The tape can contain a partial allocation. Close the scope
or reset the raw tape before recording again.

`Close()` reports cleanup errors and is idempotent. During exception unwinding,
the destructor performs fallback cleanup without replacing the business
exception. A backend or cleanup failure remains available through
`AAD::LastRecordingCleanupFailure()` and makes the thread's scoped context
unusable until the next entry successfully rebuilds the tape. A failed rebuild
rejects that entry. A failed reverse rejects further graph/reverse work in its
scope; closing it still releases ownership and retains the recovery requirement.
Curve Jacobian, node-risk, ordinary MC, and LSM replay callers close explicitly
after extracting passive results.

## Reversing a Prefix and Its Suffixes

`MakeCheckpoint()` captures one prefix boundary during graph recording and
returns a copyable opaque `Checkpoint_`. A replacement invalidates the previous
token. `Restore(checkpoint)` discards the suffix, retains prefix adjoints, and
returns to graph-recording state. Finish each suffix before
`ReverseSuffix(checkpoint)`. Its contributions accumulate at the prefix; one
`ReversePrefix(checkpoint)` propagates them to the registered inputs. Extract
still-needed suffix values as passive doubles before restoring or closing their
recording. Tokens from a previous recording, another
thread, a replaced checkpoint, or another mode are rejected before position use.

## Adjoint Mode and Lifetimes

Select the mode before creating a recording scope. Keep the guard alive
on the same thread until the recording closes.

```cpp
const auto mode = AAD::SetNumResultsForAAD(true, 8);
AAD::RecordingScope_ recording;
```

The function returns a `NumResultsResetterForAAD_` by value. The guard
requires no separate allocation. Moving it transfers responsibility for
restoring the previous mode and width. Destruction restores them even
during exception unwinding. To restore early, use a non-const guard and
call `mode.reset()` after closing the recording. Nested guards must restore
in reverse order.

Mode selection inside an owned scope is rejected. Clear the tape before
changing mode or width if it holds recorded nodes or reverse events.
Native `ZeroAdjoints` and scoped `ClearAdjoints` clear both scalar fields
and every vector channel, including leaves. Suffix restoration preserves
prefix adjoints. The scope checks for raw mode changes before recording
and reverse operations.

Active numbers and tape positions become invalid when their recording is
discarded. Ownership checks protect nesting between scoped callers; raw tape
operations still require the caller's existing lifetime discipline. Existing
raw registration/propagation operations remain available to compatibility
callers, but must not replace marks or discard graphs managed by scoped
checkpoint methods. The scope does not validate every expression or make raw
iterators stable checkpoints.

See [active-number diagnostics](lifetime-diagnostics.md) for optional operand
checks and [scoped passive constants](passive-constants.md) for the recording
opt-in used by prepared scalar GSR Monte Carlo.

## Recording and Gradient Clearing

For a fresh independent Jacobian, rewind, register inputs, start recording,
perform the forward pass, then seed/reverse/harvest each output row.
`NewRecording` is a native no-op; the scoped API still uses it as an explicit
phase boundary. Rewind discards activity while retaining reusable capacity;
re-register numeric inputs before the next independent graph.

Every nonzero adjoint propagates, including subnormal values; only exact zero
seeds are skipped. Vector channels follow this rule independently, so a zero
channel does not evaluate `0 * Inf` when another channel is active. NaN and
nonzero infinite seeds remain observable.

Scalar and single-channel vector sweeps each test the seed once per
intermediate node and clear it after propagation. `PropagateOne` consumes
the scalar adjoint. A vector sweep of width one consumes the vector slot
and leaves the scalar field untouched. Leaf parameter nodes retain
accumulated contributions. The curve Jacobian harvester clears each
independent leaf after extraction, costing
O(nParams) per row. General independent repeated VJPs use `ZeroAdjoints` or
the scoped `ClearAdjoints`, which clear the actual scalar/vector storage.
A suffix restore preserves the valid prefix and its accumulated adjoints;
a whole-graph gradient clear must not replace that operation.

Before closing or restoring a suffix, extract still-needed prices and gradients
as passive values. Discarded activity cannot be used in a later reverse.
Failure recovery and checkpoint validation follow the scoped lifecycle rules
above.

## Examples

The runnable [AAD Black example](../../../dal-cpp/examples/methods/aad/aad.cpp) compares passive
pricing, native AAD and analytic price/gradient references. It treats forward,
volatility, numeraire, strike and expiry as independent coordinates, so the
expiry derivative holds forward and numeraire fixed.

After registering those five inputs on a `RecordingScope_`, its repeated
evaluation uses a checkpoint to retain the inputs and their accumulated seeds:

```cpp
scope.StartRecording();
const auto checkpoint = scope.MakeCheckpoint();
for (int i = 0; i < rounds; ++i) {
    scope.Restore(checkpoint);
    AAD::Number_ price = BlackTest(fwdAad, volAad, numeraireAad, strikeAad, expiryAad, isCall);
    const double pv = AAD::Value(price);
    scope.FinishRecording();
    AAD::NativeOperations_::SetSeed(price, 1.0);
    scope.ReverseSuffix(checkpoint);
    // Use pv before the next restore discards this suffix.
}
scope.ReversePrefix(checkpoint);
const double delta = AAD::NativeOperations_::ReadAdjoint(fwdAad) / rounds;
const double vega = AAD::NativeOperations_::ReadAdjoint(volAad) / rounds;
scope.Close();
```

`BlackTest` is local to the example. The executable checks its price and all
five derivatives against independent analytic formulas. Repetition timing is
illustrative and is not a paired performance acceptance result.

This loop evaluates a deterministic formula; the production pathwise estimator
uses the same [prefix/suffix discipline](monte-carlo.md).
