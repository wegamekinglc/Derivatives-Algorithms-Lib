# Smooth Forward-over-Reverse AAD

## Smooth native forward-over-reverse

`AAD::EvaluateForwardOverReverse` in `dal/math/aad/forwardoverreverse.hpp`
computes a smooth scalar function's gradient, directional derivatives and
Hessian-vector products without an outer difference step. Its callback uses
the distinct `ForwardOverReverseNumber_`: each value contains a native active
primal and a native active directional derivative. Reversing the latter gives
the Hessian product. Returned values own numeric storage and survive tape cleanup.

```cpp
AAD::ForwardOverReverseRequest_ request;
request.directions_ = Matrix_<>(1, 1, 1.0);
const auto result = AAD::EvaluateForwardOverReverse(
    [](AAD::RecordingScope_*, const Vector_<AAD::ForwardOverReverseNumber_>& x) {
        return x[0] * x[0] * x[0] * x[0];
    },
    {2.0}, request);
// Value 16, gradient 32, directional derivative 32, Hessian product 48.
```

Direction rows preserve their order and signs. Product columns follow input
coordinates. Zero and tiny directions are valid. With $M>0$ direction rows,
the driver records M graphs and performs M+1 scalar reverse sweeps; an empty
direction matrix performs one evaluation and one gradient sweep. Execution
metadata reports these counts, the `NativeForwardOverReverse` method,
actual peak tape capacity and cleanup reserve. The optional numeric-output
budget covers `(1 + 2N + 2MN + M) * sizeof(double)`; metadata, callback captures
and temporary recording storage are excluded. A separate recording-capacity
budget bounds native tape allocation, including cleanup reserve, across graph
reuse. These are capacity measurements, not RSS or total process memory.

Supported primitives are arithmetic, `exp`, `log`, `sqrt`, `pow`, `erfc`, `NCDF`
and `NPDF`. Constants require explicit construction when returned directly.
Log/sqrt arguments and active-exponent bases must be positive. Passive integer
powers admit negative bases and smooth zero-base powers; powers zero and one
have constant and identity semantics. All values, directional derivatives and
reverse outputs must be finite within floating-point range.

Callbacks must represent the same deterministic C2 function for every direction.
The driver checks repeated scalar values; this does not certify purity. Extracting
`Value()` or `DirectionalDerivative()` to bypass active arithmetic, or branching
on a direction, violates this contract. Regression, opaque reverse events, checkpoints and independent nesting are
unsupported. Monte Carlo pricing supplies its own local extremum smoothing.
The caller's scalar/vector mode is restored after success or failure.

`ForwardOverReverseCapabilities()` describes this smooth driver. The ordinary
native tape reports `higherOrder_ = false`. See the
[pointwise and shared second-order drivers](second-order.md) for independent
requests with their dedicated active types and the
[Monte Carlo integration](monte-carlo-second-order.md) for named diagonal risk.
