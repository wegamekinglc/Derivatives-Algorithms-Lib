# First-Order LSMC Policy Risk

This guide covers derivatives of the fuzzy pricing replay for products with
`EXERCISE`. For hard pricing, training and basis selection, see the
[LSM simulation guide](../monte-carlo/lsm.md). For selected second derivatives,
see [frozen-policy exercise curvature](frozen-exercise-risk.md).

## Early-Exercise AAD

Products containing `EXERCISE` divert to the fuzzy
[`MCLsmcAadSimulation` driver](../../../dal-cpp/dal/script/lsmc.cpp) in both tree and
compiled execution. The forward storage and backward regression phases run
exactly as the double driver, so the continuation coefficients `C_k` are the
thread-count independent hard-decision artifact. Each pricing replicate submits
at most one task per pool thread, capped by the number of 8192-path batches.
Each worker reuses its model, Sobol generator, evaluator and tape prefix across
the batches it claims, seeking each batch's absolute position in the disjoint
pricing block. It records the per-event payments and the
per-date exercise values and fuzzy condition degrees, and prices the path with
the recursive blend

$$V_k = d_k h_k + (1 - d_k)(p_k + D_{k,k+1} V_{k+1}),\qquad d_k = \mathrm{CSpr}(h_k - C_k(z_k), \varepsilon)\cdot\mathrm{CSpr}(h_k, 0, \varepsilon)\cdot c_k,$$

where $c_k$ is the fuzzy condition degree (1 when unconditional), the second
factor is the one-sided $h_k > 0$ exercise gate (degree 0 on the $h_k = 0$
atom, matching the hard rule), the discount
ratios come from the path's own numeraires, and $\varepsilon$ is the exercise
statement's smoothing width resolved against `simulation.smooth_`. The blend
is carried in event-date units, so the recursion ends with the explicit
division by the first event's numeraire. Away from decision boundaries,
the degrees approach the corresponding hard indicators as
$\varepsilon \to 0$.

By default (`lsmcPolicyRiskMode_ = "Frozen"`), the regression coefficients and
normalization enter the replay as passive tape constants. The harvested adjoint
is the exact pathwise gradient of the *frozen-policy* fuzzy price functional.
It excludes the response of the fitted continuation to market parameters.
`lsmcPolicyRiskMode_ = "RetrainedBump"` adds that response for model parameters
and script constants: for each input, it retrains the hard policy at positive and negative bumps
on the same training and optional validation paths, then reprices both policies
with the unchanged base model and identical disjoint fuzzy pricing paths. The
common-path policy secant is added to the frozen-policy adjoint. The step is
`lsmcPolicyBumpRelative_ * max(1, abs(input))` (default `1e-3`); constrained
parameters at their model-declared lower boundary use a forward policy secant.
The price itself is identical in both modes. Historical script state is replayed
when a script constant is bumped. This is a finite-step sensitivity of the fitted,
smoothed estimator, not an analytic derivative through the regression solver.
Changing path inclusion, selected degree, rank fallback, or a hard exercise
decision can make the policy response nonsmooth and bump dependent. The policy
retraining and value-only replays add roughly two training fits and two pricing
passes per unconstrained input; they do not add an AAD tape for those
passes. Bump tests that retrain the entire fuzzy valuation measure the full
finite difference, which also includes finite-step curvature of the direct
payoff response. An envelope argument at an optimal stopping rule does not
provide a general second-order error guarantee for an approximate, smoothed
policy. Adjoint accumulation and reduction follow the
thread-count-independent 8192-path batch layout and batch-index ordering.
Each batch reverses the shared worker prefix, harvests numeric risks and clears
the input adjoints before the next batch. Ordered result storage is bounded by
256 slots and a 16 MiB numeric-payload target, with one slot as the minimum;
worker model, path and tape storage is additional. Value-only policy repricing
also reuses worker state and folds batches in the same order. Thus PV and every
`d_<param>` are bitwise invariant across
thread counts in AAD mode as well, and historical fixings replay into the
seed exactly as for non-exercise products.

For native Black-Scholes and a hybrid containing one local-volatility equity
and one flat deterministic domestic rate, ordinary `RetrainedBump` valuation
reuses training and held-out Gaussian vectors across inputs. One call owns
at most 32 MiB of additional double storage, independent of the number of
local-volatility grid risks. The first bumped fit captures the existing
post-bridge vectors; later fits read the same rows. Training rows start at
zero, held-out rows at the training count. Pricing streams and their offsets
are unchanged and are never stored in this cache.

The cache belongs to the immutable prepared request and its training scramble
key, random method, normal precision, bridge setting, and full path counts.
Each bumped model must retain the same simulation dimension and factor layout;
otherwise that fit generates its own vectors. Exceeding 32 MiB or failing the
optional allocation uses the existing uncached path without reducing training.
Storage is released after the call, including failed fits after their tasks
have drained. The cache adds no tasks, tapes, or simultaneous policies.
Its numeric capacity is included in regression-array profiling. Other model
compositions and requests with an explicit LSMC training memory budget
(including checkpoint training) retain uncached training.

## LSMC Policy Sensitivity Validation

The [policy-sensitivity benchmark](../../../dal-python/benchmarks/compare_lsmc_policy_sensitivities.py) reproduces a
six-case study using compiled evaluation by default (`--no-compiled` selects
tree-walk), with disjoint training/pricing streams, two independently
digitally shifted pricing replicates per outer run, and eight independent
training/pricing seed pairs. Each full-retraining finite difference shares
its seed pair between bumps. The European case uses analytic Black-Scholes
Greeks; regular Bermudan cases use the public fully implicit PDE with exact
exercise dates and an independent CRR cross-check. The low-volatility case
retains CRR as its reference; the public PDE diagnostic uses a monotone upwind
stencil at that boundary. The script reports the hard-price error to the
oracle (fitting plus residual QMC), fuzzy-minus-hard smoothing bias, policy
contribution, empirical standard error across independent seed pairs, separate
hard-price variation when only training or only pricing seeds change, and the
change when the spot bump is halved. In the recorded CN study below, the ATM
training-only and pricing-only hard-price standard errors were `0.00022` and `0.00150`;
the latter is close to the observed `0.00180` hard-price difference from the PDE.
These quantities should be read separately: a closer Greek to the full-retraining bump is not necessarily
closer to the continuous-model stopping oracle.

The reference fixture uses an independent Crank–Nicolson PDE for regular
Bermudan reference values. The table gives representative spot sensitivities
for compiled execution with 4,096 pricing paths per replicate, 4,096 training
paths (256 in the sparse case), smoothing `0.1` and a relative bump of `0.001`.

| Case                     | Frozen   | RetrainedBump | Full-retrain bump | Independent reference | Bump SE |
|--------------------------|----------|---------------|-------------------|-----------------------|---------|
| European                 | -0.33418 | -0.33418      | -0.33416          | -0.33416 analytic     | 0.00001 |
| Bermudan ATM             | -0.36389 | -0.36404      | -0.36464          | -0.36246 PDE          | 0.00066 |
| Bermudan deep ITM        | -0.89919 | -0.90067      | -0.89927          | -0.89615 PDE          | 0.00371 |
| Bermudan deep OTM        | -0.07172 | -0.07120      | -0.06951          | -0.06965 PDE          | 0.00066 |
| Bermudan sparse training | -0.36311 | -0.36269      | -0.36236          | -0.36246 PDE          | 0.00333 |
| Bermudan low volatility  | -0.74700 | -0.74700      | -0.73789          | -0.75503 CRR          | 0.00002 |

`dal-cpp/benchmarks/script_mc_perf/script_mc_perf.cpp` accepts `retrained` on
the `--lsmc-replay` AAD profile. Measure frozen versus retrained cost on the
target machine rather than reusing a published timing: the ratio depends on
the fit cost and the number of live inputs. Both modes record the same AAD
pricing paths; retrained mode adds hard-policy fits and value-only pricing
passes without additional AAD tape recordings. Tree and compiled runs must
return matching PV and named risks to the printed precision.
