# Automatic Adjoint Differentiation (AAD)

DAL uses reverse-mode differentiation to compute sensitivities of a recorded
pricing or calibration program. For a first C++ gradient, follow the
[recording scope walkthrough](recording.md#independent-recording-ownership).
For a complete build and run, start with the
[C++, Python and Excel examples](examples.md).

## Core Concepts and Runtime

- [JIT and AADET engines](engines.md) covers selection, native kernels,
  execution diagnostics and paired performance measurements.
- [Reverse-mode differentiation](reverse-mode.md) explains the computational
  graph, adjoint seeds and the chain rule.
- [Native numbers and adjoint operations](native-operations.md) covers
  expression templates, scalar/vector channels and weighted seeds.
- [Recording scopes and checkpoints](recording.md) covers thread ownership,
  repeated sweeps, prefix reuse and cleanup.
- [Tape storage and capacity](tape-storage.md) defines live, occupied and
  allocated storage, event scratch and snapshot measurement.
- [Active-number lifetime diagnostics](lifetime-diagnostics.md) covers binding
  validation, failure recovery constraints and build compatibility.
- [Scoped passive constants](passive-constants.md) describes the core GSR
  Monte Carlo opt-in for sharing constant leaves.
- [Production profiling](profiling.md) covers request and worker timing, tape
  scans, memory measurements and benchmark commands.

## Numerical Operators

- [Recorded linear solves](linear-solves.md) covers dense and packed coordinates,
  transpose pullbacks and forward/reverse accuracy reports.
- [Implicit-root adjoints](implicit-roots.md) covers owning linearizations and
  native recording at a supplied root candidate.
- [Sampled PDE theta-step adjoints](pde-theta-steps.md) covers discrete rollback
  and derivatives of old states, boundaries and sampled coefficients.
- [Structural Jacobian plans](structural-jacobians.md) explains conservative
  row supports, graph coloring and compressed reverse execution.
- [Smooth forward-over-reverse](forward-over-reverse.md) covers the native
  mixed-mode driver and its Hessian-vector products.
- [Pointwise and shared second-order AAD](second-order.md) covers the
  independent second-order drivers and their direction and capacity contracts.

## Monte Carlo and Script Risk

- [Pathwise Monte Carlo adjoints](monte-carlo.md) explains the estimator,
  worker recordings, historical state and payoff smoothing.
- [Structured scalar script risk](scalar-risk.md) covers one payoff, input
  coordinates, raw/reported risk and result provenance.
- [Weighted script risk](weighted-risk.md) covers one weighted gradient over
  selected scalar outputs.
- [Budgeted script Jacobians](script-jacobians.md) covers separate output rows,
  block replay and capacity admission.
- [Script portfolio risk](portfolio-risk.md) covers sealed trade/model axes,
  shared scenarios, weighted objectives and full Jacobians.
- [Segmented path recomputation](segmented-paths.md) explains the generic C++
  kernel and its tape/checkpoint tradeoff.
- [Segmented Black–Scholes](segmented-black-scholes.md) covers the compiled
  fixed-path and Monte Carlo adapters.
- [Selected second-order Monte Carlo risk](monte-carlo-second-order.md) covers
  diagonal risks such as Gamma and Volga, and the optional full Hessian
  with cross derivatives such as Vanna.
- [First-order LSMC policy risk](lsmc-policy-risk.md) explains Frozen adjoints,
  RetrainedBump secants and common-path validation.
- [Frozen-policy exercise curvature](frozen-exercise-risk.md) covers smooth
  second-order replay for supported Bermudan products.

## Calibration and PDE Risk

- [Yield-curve calibration adjoints](curve-calibration.md) covers typed curve
  primitives, joint routing and Jacobian harvesting.
- [Rate-trade Jacobians](rate-trade-jacobians.md) covers financial dependency
  capture and dense/compressed execution over market coordinates.
- [Dupire calibration quote adjoints](dupire-quote-risk.md) covers discrete
  first-order quote pullbacks and composition with Hybrid valuation.
- [Fixed-plan Dupire quote Greeks](dupire-second-order.md) covers quote Vega
  and Hessian products through calibration and a fixed PDE rollback.
- [Fixed-grid European PDE risk](european-pde-risk.md) covers call/put rollback,
  rho, vega and strike risk, diagnostics and grid refinement.

## Language Interfaces

The [installation guide](../../installation.md#native-aad-configuration)
covers build settings. Native active numbers, recording scopes, dense and
coordinate solves, implicit-root callbacks and sampled theta-step recording
are core C++ APIs. Python and Excel expose owning financial requests and
passive results. For example, the European PDE request returns native
rho, vega and strike adjoints on a passive mesh and evaluation spot.
Calibration pullbacks retain their declared method, such as a native
Dupire VJP or a retained effective inverse for curve calibration.

- [C++ public API](../../public-api.md)
- [Python interface](../../python/README.md)
- [Excel interface](../../excel/README.md)
