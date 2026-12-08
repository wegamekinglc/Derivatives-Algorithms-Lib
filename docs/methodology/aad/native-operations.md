# Native Numbers and Adjoint Operations

DAL uses its built-in scalar/vector tape exclusively. `Number_` and `Tape_`
in `dal-cpp/dal/math/aad/` have no external-backend aliases or selection paths.
Each operating system thread owns its default tape, which is destroyed at thread
exit. Active values and tape positions remain thread-affine, independently of
the Python GIL. See [configuration and migration](../../installation.md#native-aad-configuration).

## Native Operations

`AAD::NativeOperations_` in `dal-cpp/dal/math/aad/native.hpp` provides checked
seed/channel access and a passive capability description. Recording services
call the established native tape functions directly; there is no backend
inheritance, selector, virtual dispatch or per-node capability lookup.

| Contract                                 | Native support                                                                             |
|------------------------------------------|--------------------------------------------------------------------------------------------|
| Scalar and repeated fixed-graph reverse  | Yes, while the graph remains valid                                                         |
| Interval reverse and prefix accumulation | Yes                                                                                        |
| Scoped lifecycle validation              | Yes                                                                                        |
| Vector adjoint channels                  | Up to `ADJ_SIZE`                                                                           |
| Active-number lifetime diagnostics       | [Available, default OFF](lifetime-diagnostics.md)                                          |
| Recorded reverse events                  | Dense and coordinate solves, implicit roots and sampled theta steps                        |
| Independent nesting                      | Unsupported                                                                                |
| Higher-order active mode                 | Separate [mixed-mode](forward-over-reverse.md) and [second-order](second-order.md) drivers |

`SetSeed(number, seed, channel)` replaces a seed; `AddSeed` accumulates it,
including multiple weights for the same output reference. `ReadAdjoint`
returns a passive double. The optional channel defaults to zero. In vector
mode these operations access the vector array, including channel zero;
the legacy `Adjoint` scalar field is separate.

`ClearSeeds(number)` clears all channels of that number under the current mode.
It validates the number once and preserves other nodes' adjoints. Blocked output
seeding uses this operation to clear reused or aliased roots before setting the
diagonal seeds.

For example, $u=xy$, $v=x^2+y$ at $(x,y)=(2,3)$ has Jacobian rows $(3,2)$
and $(4,1)$. Seeds $(2,-1)$ compute the weighted gradient $(2,3)$:

```cpp
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>

AAD::RecordingScope_ recording;
AAD::Number_ x, y;
recording.RegisterInput(x, 2.0);
recording.RegisterInput(y, 3.0);
recording.StartRecording();
AAD::Number_ u = x * y;
AAD::Number_ v = x * x + y;
recording.FinishRecording();
recording.ClearAdjoints();
AAD::NativeOperations_::SetSeed(u, 2.0);
AAD::NativeOperations_::SetSeed(v, -1.0);
recording.Reverse();
const double dx = AAD::NativeOperations_::ReadAdjoint(x); // 2
const double dy = AAD::NativeOperations_::ReadAdjoint(y); // 3
recording.Close();
```

Clear gradients before an independent seed vector. `ActiveRoot(payoff,
activeZero)` applies the existing payoff-root convention when an output is a
constant, direct input or prefix alias; its second argument must be an active
zero on the same recording. It does not silently register a new parameter.

For several outputs on one live recording, include
`<dal/math/aad/weightedroot.hpp>` and call
`WeightedPayoffRoot(outputs, weights)`. This materializes one scalar weighted
objective; seed its root once, then reverse the suffix and prefix normally.
Ordinary expression edges accumulate distinct slots that alias the same node.
The root remains path-local when components are constants, direct inputs or
prefix outputs. Weights are passive, finite and ordered like the components.
Both sequences must be nonempty and equally sized. Nonfinite components are
rejected even at weight zero, and a nonfinite weighted sum raises an error.
This is a native recording helper; structured scalar valuation requests still
select the single default payoff.

For script outputs, see [weighted request planning](weighted-risk.md#native-request-planning).

`ValidateAdjointMode(multi, width)` checks a proposed mode without changing
the tape. Scalar width must be one; vector width must be positive and at most
`ADJ_SIZE`. Select actual mode with `SetNumResultsForAAD` before scope entry.
Invalid modes/channels fail before seed mutation. Diagnostic ON also validates
ownership and lifetime before node access. OFF rejects missing nodes/vector
storage, but cannot generally detect stale or wrongly rebound numbers.

## Value-Only Evaluation

Native active arithmetic records its operations. Use plain `double` for a
value-only pricing pass. The scoped
[passive-constant option](passive-constants.md) can share constant leaves
within an admitted active recording.

## Vector-Valued Outputs

For a function with $m$ outputs $y_1,\dots,y_m$, the same machinery yields the
full Jacobian. With $m$ adjoint channels each node carries a vector of length
$m$, and the reverse-pass update becomes

$$
\bar{v}_i^{(j)} \mathrel{{+}{=}} \frac{\partial v_k}{\partial v_i} \, \bar{v}_k^{(j)}, \qquad j = 1,\dots,m.
$$

Seeding the $j$-th output adjoint to $1$ (others $0$) and propagating recovers the
$j$-th row of the Jacobian; doing all $m$ together in one sweep recovers the whole
Jacobian at the cost of one reverse pass with vector arithmetic.

Curve calibrators use [fixed-width Jacobian harvesting](curve-calibration.md#vector-jacobian-harvesting)
to recover larger matrices in blocks.

An owning [structural Jacobian plan](structural-jacobians.md) colors caller-proven
conservative row supports and recovers the full matrix from supplied compressed
directions. Numerical zeros do not establish structural independence.

## Propagation Across Units and Scales

DAL's native reverse sweep preserves every exactly nonzero adjoint instead of
applying an absolute sensitivity cutoff. A small intermediate sensitivity can
be multiplied by a large local derivative later in the reverse pass. For
$u = 10^{16}x$ and $y = u / 10^{16}$, seeding $\bar{y} = 1$ gives
$\bar{u} = 10^{-16}$ and $\bar{x} = 10^{-16} \times 10^{16} = 1$.
Materializing the intermediate as a separate active number retains that chain:

```cpp
#include <iomanip>
#include <iostream>

#include <dal/platform/platform.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/recording.hpp>

int main() {
    using namespace Dal::AAD;
    RecordingScope_ recording;
    Number_ x;
    recording.RegisterInput(x, 3.0);
    recording.StartRecording();
    Number_ u = x * 1e16;
    Number_ y = u / 1e16;
    recording.FinishRecording();
    recording.ClearAdjoints();
    Adjoint(y) = 1.0;
    recording.Reverse();
    std::cout << std::setprecision(17) << "value=" << Value(y)
              << " derivative=" << AdjointValue(x) << '\n';
    recording.Close();
}
```

The result is `value=3 derivative=1`, matching the fused expression
`(x * 1e16) / 1e16`. Native scalar and vector sweeps share the same nonzero
propagation rule. Floating-point overflow, underflow and rounding still bound
the representable values and derivatives; this example keeps its intermediates
within those bounds.

## Fixed-Size Expression Accumulation

`AAD::Accumulate<N>(initial, term)` in `dal/math/aad/accumulate.hpp` composes a
fixed-size sum with the native expression templates. It calls `term(i)` once
per index in ascending order and preserves left-to-right addition. For example:

```cpp
Number_ value = exp(AAD::Accumulate<3>(intercept, [&](size_t i) {
    return coefficients[i] * variables[i];
}));
```

The expression snapshots its operands and records one result node when assigned
to a native active number, provided the term factory does not materialize its
own active intermediates. Active coefficients retain their derivatives even
when their values are zero. Composed expressions use the existing lifetime
checks at materialization. An empty sum copies `initial`, calls no term factory
and adds no node; ordinary active-number copy semantics apply. Plain double
arguments use ordinary arithmetic without tape storage.
