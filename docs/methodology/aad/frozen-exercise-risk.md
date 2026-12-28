# Frozen-Policy Exercise Curvature

The compiled second-order replay differentiates a smooth exercise rule using
the policy trained at the base point. Use the
[first-order policy-risk guide](lsmc-policy-risk.md) for the ordinary Frozen
and RetrainedBump modes and the
[Bermudan examples](examples.md#frozen-policy-bermudan-risk) for a runnable
Black–Scholes and one-factor GSR comparison.

## Live exercise with a frozen policy

Compiled, unconditional `EXERCISE` supports second-order risk for single-asset
Black–Scholes and standalone one-factor GSR with positive Gaussian pivots
on advancing intervals. Use `Frozen`, a finite positive `smooth` width and
scalar smooth script operations. Use `MAX(x, 0)` or `MAX(0, x)` for active
extrema. Constant `MAX` expressions use the ordinary constant fold.
Empty selections retain the ordinary pricing
or first-order mode.

Hard LSMC trains the continuation coefficients once at the base point. Replay
keeps the coefficients, normalization and basis fixed, and differentiates the
model, live features, continuation prediction, payoffs and numeraires on the
same simulated paths. PV, first derivatives, selected diagonal risks and
optional [cross derivatives](monte-carlo-second-order.md) describe the same
C² replay price. First-order-only Frozen requests retain their own smoothing
convention.

For width $w$, the positive part joins zero to $x$ over $0<x<w$ using
$w(6t^3-8t^4+3t^5)$ with $t=x/w$. This preserves the zero-payoff branch.
The exercise weight multiplies a quintic smoothstep on the gap
$[-w/2,w/2]$ by one on the positive-payoff interval $[0,w]$. The value,
slope and curvature agree at each join. On a path, exercising replaces that
event's payments and discounted continuation. Payments at earlier events are retained.

`lsmcSecondOrderRecordingCapacityBudgetBytes_` in C++ and
`lsmc_second_order_recording_capacity_budget_bytes` in Python optionally cap
the tape capacity and cleanup reserve for each replay batch per worker.
An explicit cap, including zero, selects tape replay. Each tape batch
contains at most 64 paths, independent of thread count and direction.
With no cap, eligible policies use the whole-path JIT with the same
exercise smoothing and frozen coefficients. The training memory budget
is separate.

The prepared C++ live-exercise entry uses the preparation's execution snapshot
for admission, risk axis order and replay budget. Supply matching execution
settings when calling it. A conflict is reported before strategy training.
