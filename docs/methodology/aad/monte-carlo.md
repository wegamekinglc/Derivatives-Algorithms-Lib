# Pathwise Monte Carlo Adjoints

DAL applies a pathwise derivative to each simulated script payoff.
Eligible prepared scripts can use a [whole-path JIT kernel](engines.md#execution-and-limits).
In general tape evaluation, each worker reuses its recorded model and
historical prefix across paths. See the
[simulation implementation](../../../dal-cpp/dal/script/simulation.hpp).

## Pathwise Adjoints in Monte Carlo

A Monte Carlo price is an average over $P$ simulated paths,

$$
V = \frac{1}{P}\sum_{p=1}^{P} g\big(\omega_p; \theta\big),
$$

where $\theta$ are the model/market parameters and $g$ is the discounted payoff
on path $\omega_p$. Differentiation commutes with the (finite) average:

$$
\frac{\partial V}{\partial \theta} = \frac{1}{P}\sum_{p=1}^{P} \frac{\partial g(\omega_p; \theta)}{\partial \theta}.
$$

This is the **pathwise adjoint** estimator. The general tape algorithm
computes it in three steps.

1. At worker setup, place the parameters $\theta$ on its
   tape, record shared model initialization and any parameter-dependent
   historical state, then mark.
2. For each path: rewind to the mark, simulate the path and evaluate the payoff
   (forward pass), create or reuse a path-local payoff root, seed its adjoint
   to $1$, and run the reverse pass to the mark. Adjoints before the mark
   **accumulate** across paths automatically.
3. After each chunk's paths: propagate from the mark to the start and divide
   the parameter adjoints by the total simulation path count $P$. Clear the
   harvested input leaf adjoints before the worker's next chunk. Sum numeric
   chunk contributions in path order without a second normalization.

In [prepared script evaluation](../script_engine.md#historical-state-and-recording-lifetime),
historical fixings are sealed doubles, but script expressions using them can
depend on active parameters. Each recording replays those expressions locally
before the mark and each path restores the resulting typed seed. The native
backend reuses the payoff as the path-local root only when the post-mark range
is nonempty and the payoff is its current terminal node. Otherwise it adds a
registered zero to the payoff.
The fallback creates a path-local root even for a pre-mark seed or a passive
constant, preserving accumulated seed adjoints and providing a valid reverse
range when the post-mark recording would otherwise be empty. Historical
decisions use hard branches; fuzzy smoothing applies to future events,
including future conditions on known fixings. Tree and compiled execution share
this recording contract: compiled history is hard bytecode with settled payments
discarded, and observation loads use the same sealed plan. Parameter-dependent
historical state remains typed rather than being inlined as its current double
value. Future fuzzy weights remain live through optimization; compare AAD primal
values with fuzzy double using the same epsilon, not exact double at a future
discontinuity.

One reverse sweep computes the gradient for all registered inputs. Its cost
depends on the recorded graph, adjoint width and memory traffic; it does not
require a separate simulation for each input. Measure the complete valuation
for the intended model and path budget rather than assuming a fixed runtime
multiple. Because each thread keeps its own tape and the per-path
work is independent, the scheme parallelises with no synchronisation during the
forward or reverse passes. Ordinary scalar and weighted simulation retains the
prefix for each worker and reduces bounded numeric chunks in fixed path order,
making its PV and all Greeks exactly repeatable across thread counts for the
same inputs, build and floating-point environment. See
[simulation batching](../script_engine.md#batching-and-thread-pool).

## Smoothing Discontinuous Payoffs

The derivative of this finite-sample average covers the payoff program that
actually ran. A discontinuous trigger can contribute to the derivative of the
expectation even when each sampled payoff away from the boundary is locally
constant. DAL's fuzzy evaluator applies a smooth transition of width
$\varepsilon$ to future indicator conditions.

$$
\mathbb{1}_{S>K} \;\approx\; \Psi\!\left(\frac{S-K}{\varepsilon}\right),
$$

The adjoint differentiates that smoothed payoff. The smoothing width affects
both the proximity to the original contract's sensitivities and the
Monte Carlo sampling variability.

With [automatic smoothing](../script_engine.md#automatic-smoothing), preparation
distinguishes a digital jump from a continuous vanilla payoff written with
`IF`. A binary state derived from a smoothed trigger can pass its weight to
later decisions without a second transition.

## Related Risk Requests

- [Scalar results and provenance](scalar-risk.md)
- [Weighted gradients](weighted-risk.md) and [full Jacobians](script-jacobians.md)
- [Selected diagonal and cross derivatives](monte-carlo-second-order.md)
- [Least-squares Monte Carlo exercise risk](lsmc-policy-risk.md#early-exercise-aad)
