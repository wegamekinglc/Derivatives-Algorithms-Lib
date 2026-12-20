# Pointwise and Shared Second-Order AAD

Core C++ provides `EvaluateSecondOrder` and `EvaluateSharedSecondOrder` for the
value, gradient and Hessian-vector products of a deterministic smooth scalar
function. Each accepts one point and a matrix with one row per direction and one
column per input. For direction $v_i$, `DirectionalDerivatives()[i]` is
$\nabla f^T v_i$ and row $i$ of `HessianProducts()` contains $H v_i$ in input
order. A basis direction exposes one Hessian column in that result row.

## Pointwise Recording

`AAD::EvaluateSecondOrder` accepts a callback over
`Vector_<AAD::SecondOrderNumber_>`. It normally evaluates and records one graph
per direction, then computes the directional result with one reverse sweep.
A direction matrix with zero rows and one column per input requests the gradient
alone and uses one recording and reverse sweep. A populated row containing all
zeros returns a zero directional derivative and Hessian product in that row.
Numerical protection may repeat a recording using a wider internal range.
`Execution()` reports actual callback evaluations, recordings, reverse sweeps
and safe-path activations. See [the pointwise API](../../../dal-cpp/dal/math/aad/secondorder.hpp).

Each active statement stores one 32-bit end index into the edge arrays.
Output slots follow the input slots in recording order. Reverse propagation
uses the input count and statement position to find the corresponding dual
adjoint. A solver can seed an extra terminal slot without shifting those
positions. The narrow and protected arithmetic paths share this layout.

## Shared Primal Recording

`AAD::EvaluateSharedSecondOrder` requires at least two direction rows and a
copyable kernel callable with both `SharedSecondOrderNumber_` and
`SecondOrderNumber_`. Both overloads must evaluate the same deterministic
$C^2$ program at the supplied point. For a supported shared execution, the
kernel records one primal graph. Each block of up to three direction rows uses
one tangent sweep and one reverse sweep. Five rows run as a block of three
followed by a block of two. Both blocks use the same gradient.

If arithmetic requires the protected pointwise path, the driver releases the
shared graph and replays the full request in a private arena. Inspect
`Execution()` for the number of shared tangent and reverse sweeps started,
replayed directions and pointwise counts.
See [the shared API](../../../dal-cpp/dal/math/aad/sharedsecondorder.hpp).

## Ownership and Budgets

Both drivers return owning numeric results. For $n$ inputs and $m$ direction
rows, `SecondOrderPayloadBytes(n, m)` accounts for the value, point, gradient,
directions, directional derivatives and Hessian products. It equals
$\mathrm{sizeof}(\mathrm{double})\,(1+2n+m+2mn)$.
`SecondOrderOptions_` also accepts a separate recording-capacity limit.
Execution metadata reports tape peak and retention separately from result
payload.

The pointwise arena grows weights before the two index arrays. Trivial
arrays can grow in place with `realloc`. The capacity check still covers
the full replacement while the previous allocation is live. Protected
values with nontrivial construction use typed array storage.

For exactly two rows, shared propagation uses ten `double` values per tape
slot. If `recordingCapacityBudgetBytes_` cannot accommodate that allocation,
the driver tries two single-row sweep pairs on the same graph, using six
`double` values per slot. If that allocation also exceeds the cap, the request
fails with `BUDGET_EXCEEDED` at the reverse stage. Requests with three or more
rows use fourteen `double` values per slot and reuse that space for the final
block. These counts describe the working space. The cap also covers retained
buffers and temporary allocations during growth. The driver can release idle
scratch before growing either buffer to stay within the cap.

The requests require an empty ordinary tape and reject independent
nesting. Their callbacks use the supported smooth arithmetic of their active
types. For the distinct mixed-mode driver, see
[forward-over-reverse](forward-over-reverse.md).

## Example

The runnable Black–Scholes example sends a volatility basis direction $(0,1)$
to the pointwise driver. Its result row contains Vanna and Volga, and its
directional derivative is Vega. The same pricing kernel sends two basis
directions and a signed mixed direction to the shared driver and checks all
products against analytic Greeks. [Run the example](examples.md#pointwise-second-order-aad-and-dupire-quote-greeks).
