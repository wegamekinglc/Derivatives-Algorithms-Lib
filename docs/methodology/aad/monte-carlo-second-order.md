# Selected Second-Order Monte Carlo Risk

Ordinary script Monte Carlo can return selected diagonal entries of the
payoff Hessian together with first-order Greeks. See the
[financial examples](examples.md#financial-risk-and-selected-second-order-monte-carlo-risk).

## Selected Second-Order Risk in Monte Carlo Pricing

`MonteCarloSettings_::secondOrderInputs_` selects diagonal second-order risks by
model or script-constant name. The empty default preserves the existing
price-only or first-order execution path. Unknown and duplicate names are
rejected before simulation. The generic forward-over-reverse scalar and its
direction matrix are internal to the pricing engine.

```cpp
Dal::Script::MonteCarloSettings_ settings;
settings.secondOrderInputs_ = {"spot", "vol"};
const auto result = Dal::Script::MCSimulation<Dal::AAD::Number_>(
    product, model, paths, valuation, settings);
const double gamma = result.SecondOrder("spot");
const double volga = result.SecondOrder("vol");
```

`SimResults_::SecondOrderNames()` reports the selected order and
`SecondOrder(name)` reads one diagonal Hessian entry. The public
`ValueByMonteCarlo` facade accepts the same settings and returns `d2_<name>` in
its ordinary string-keyed result. Selecting a second-order input implicitly
selects AAD at that facade boundary. Python exposes the field as
`second_order_inputs` and returns the same `d2_` keys.

Each selected input contributes one unit direction per batch. The engine uses
the same paths for the price, full gradient and selected curvature, aggregates
batch sums in path order and divides risks by the total path count. It does not
reprice at perturbed market points. Second-order requests require compiled
evaluation and reject passive-constant mode. The specialized market-IV local-volatility
model remains price-only; Hybrid local-volatility components do not share that
restriction.

For `MAX(a,b)` and `MIN(a,b)`, second-order evaluation uses a local quadratic
extension within `smooth_` of the kink and the ordinary extremum outside it.
The approximation is continuously differentiable, so forward-over-reverse can
estimate the curvature of the smoothed expectation. Inequality-driven fuzzy
conditions use a cubic smoothstep within their declared band for the same reason.
This is not an unbiased
Gamma estimator for the original discontinuous payoff: smoothing bias and Monte
Carlo sampling error remain separate. Analytic Black–Scholes checks in the core
suite cover both a smooth polynomial and a smoothed vanilla call. See
[frozen-policy exercise curvature](frozen-exercise-risk.md) for replay
admission and smoothing when the script contains `EXERCISE`.
