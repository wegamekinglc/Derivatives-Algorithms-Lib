# Methodology

These guides describe the algorithms and conventions used by DAL's current
C++ implementation. Model and curve-specific mathematics lives in the
[models](../models/README.md), [yield curves](../yield-curves/README.md), and
[currency curves](../ccy-curves/README.md) chapters.

## Pricing Methods

- [Monte Carlo](monte-carlo/README.md) — simulation, sampling and path
  construction, least-squares exercise pricing, randomized QMC, and performance
  choices, including [market-grid local-volatility qualification](monte-carlo/market-iv-local-vol-validation.md).
- [PDE](pde/README.md) — one-dimensional grids, finite-difference operators,
  theta rollback, European pricing/adjoints, and deterministic-carry
  Bermudan/American pricing.

## Evaluation and Differentiation

- [Automatic adjoint differentiation](aad/README.md) — reverse-mode fundamentals,
  tape and diagnostics, numerical operators, first- and second-order risk, and
  runnable workflows.
- [Script engine](script_engine.md) — syntax, preparation, FIX observations,
  evaluator passes, and diagnostics.
- [Core script calibration contracts](script_calibration_contract.md) — immutable
  contract data, typed bindings, quote/observation axes and persistence.
- [Counterparty credit risk and xVA](xva.md) — streaming single- and
  multi-currency exposure, bilateral CSA, incremental xVA, compiled SIMD JIT
  two-layer AAD risk, Bermudan AMC exposure, and FVA/ColVA/MVA/KVA policies.
  See also the [DAL vs DiffFusion.jl accuracy and performance comparison](xva-difffusion-comparison.md).

## Numerical Routines

- [Interpolation](interpolation.md).
- [Matrix and linear algebra](matrix.md).
- [Quadrature](quadrature.md).
- [Underdetermined search](underdetermined_search.md).

## Market Conventions

- [Dates, calendars, and schedules](dates.md).
- [Index names and parsing](index_parsing.md).
