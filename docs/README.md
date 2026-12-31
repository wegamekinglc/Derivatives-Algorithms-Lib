# DAL Documentation

These guides describe the current repository implementation. API and
methodology changes are recorded in [CHANGELOG.md](../CHANGELOG.md). Except in
the dedicated Python and Excel chapters, examples use C++ by default.

## Start Here

- [Installation](installation.md) — build profiles, staged installs, and package setup.
- [Architecture](architecture.md) — component boundaries and valuation flows.
- [Valuation examples (中文)](valuation-examples.zh-CN.md) reproduces pricing and risk results in C++, Python and Excel.
- [Payment benchmarks (中文)](valuation-comparisons.zh-CN.md) compares known and floating payments across DAL, QuantLib, rateslib and InFine.
- [Hyer’s *Derivatives Algorithms, Volume 1* and DAL (中文)](hyer-bones-vs-dal.zh-CN.md) compares
  the book’s design with DAL and shows how to reproduce the pricing and risk checks.
- [C++ public API](public-api.md) — facade headers, construction, pricing, and risk.
- [Credit, inflation and discrete dividends](asset-cashflows.md) — event dates, valuation and risk conventions.
- [Python interface](python/README.md) — bindings, settings, examples, and package usage.
- [Excel interface](excel/README.md) — worksheet functions, handles, and examples.
- [Automatic adjoint differentiation](methodology/aad/README.md) — core recording, numerical operators and financial risk. See the [runnable examples](methodology/aad/examples.md).
- [Counterparty credit risk and xVA](methodology/xva.md) — streaming GSR and multi-currency exposure, bilateral CSA, compiled SIMD JIT two-layer AAD risk, Bermudan AMC exposure, and funding/capital adjustments ([DiffFusion.jl comparison](methodology/xva-difffusion-comparison.md)).
- [Public C++ examples](../dal-public/README.md#examples) — script curve/GSR/XCCY calibration, phased MC and prepared baskets.
- [Contributing](../CONTRIBUTING.md) — build, test, and review workflow.

## Quantitative Methods

| Chapter                                | Contents                                                                              |
|----------------------------------------|---------------------------------------------------------------------------------------|
| [Models](models/README.md)             | Black-Scholes, GSR, Hybrid, local volatility, and Dupire calibration                  |
| [Yield curves](yield-curves/README.md) | Construction, log-discount representation, calibration Jacobians, node and quote risk |
| [CCY curves](ccy-curves/README.md)     | Cross-currency pricing, fixing snapshots, staged and joint calibration                |
| [Methodology](methodology/README.md)   | Monte Carlo, PDE, AAD, script evaluation, numerical routines, and market conventions  |

The [core script calibration contract guide](methodology/script_calibration_contract.md)
covers immutable contract data, typed bindings, quote/observation axes and persistence.
Its [stochastic XCCY section](methodology/script_calibration_contract.md#stochastic-xccy-model-and-phased-mc)
describes the typed Gaussian model, same-source staged/MC callers, phase ranges
and current numerical acceptance limits.

The [compounded OIS guide](ccy-curves/compounded-ois.md) covers explicit
`/1` and four `/2` observation modes, owning cross-language schedule audits,
same-source EXACT calibration, signed fixed-contract quote DV01 and
par-rate quote sensitivities. It links
the separate core/facade/Python examples, installed consumers and scoped
kernel/evaluation/audit measurement contracts.

The [prepared XCCY basket calling recipe](methodology/script_calibration_contract.md#calling-prepared-xccy-mc-baskets)
covers required C++/Python/Excel inputs, owning failures, JSON exports and the
public C++ example.

The [fixed-grid European PDE example](methodology/aad/european-pde-risk.md) covers complete
call/put native adjoints and separate derivative/grid-convergence acceptance.
The [Bermudan/American PDE guide](methodology/pde/early-exercise.md) covers
deterministic-carry BS vanilla prices, exact dated events, original LCP
residuals, owning exercise regions and resource limits. Its separate
[core risk request](methodology/pde/early-exercise.md#owning-core-risk-request)
adds fixed-plan full-repricing Delta, finite-scale Gamma, Vega and native carry
partials, with numerical qualification limited to fixed fixtures, bump scales
and refinement levels. Public C++, Python and Excel expose the same owning
records; the [runnable examples](methodology/pde/early-exercise.md#runnable-risk-examples)
show per-row availability and PARTIAL results.

The [market implied-volatility surface guide](models/market-iv-surface.md)
covers constrained SSVI quote fitting, global static certificates, analytic
Dupire, complete refit bumps and C++/Python/Excel use, with explicit legacy
IVS and nonflat-carry model boundaries. For paired valuations after rebuilding
the calibrated surface and local-volatility model, see
[script PV quote risk](models/market-iv-surface.md#script-pv-quote-risk-in-the-sdk-python-and-excel).

The [owning market-grid local-volatility model](models/local-volatility.md#owning-market-model-in-core-c)
covers passive MC, frozen Init requests, identity domains and resource admission.
Its [independent qualification method](methodology/monte-carlo/market-iv-local-vol-validation.md)
separates fit, grid, time-step and statistical gates, with fixed Brownian
coordinates and producer-specific evidence reuse.

The [structural Jacobian guide](methodology/aad/structural-jacobians.md) describes
conservative row supports, compressed direction recovery and numeric payload
admission. The [rate-trade guide](methodology/aad/rate-trade-jacobians.md) covers
dependency capture, structural identity and complete Jacobian execution.
The [scoped passive-constant guide](methodology/aad/passive-constants.md) covers the
core GSR Monte Carlo opt-in, recording ownership and memory limits.

## Component Guides

- [Core C++](../dal-cpp/README.md) and [public C++ facade](../dal-public/README.md).
- [Python package](../dal-python/README.md) and [Excel add-in](../dal-excel/README.md).
- [Excel FIX settings](excel/script-settings.md) — worksheet matrices, dates,
  snapshots, diagnostics, and executable workbook.

The [PTIRDS replication note](yield-curves/ptirds-replication.md) compares
supported curve behavior with an external benchmark.
The [meeting date and year-end example](yield-curves/meeting-turns.md) shows
how a temporary spread affects both discounting and term projection.
The [joint event curve fit](yield-curves/meeting-turn-fit.md) recovers
the same rates from market quotes and checks risk by refitting.
The [portfolio P&L example](yield-curves/rate-portfolio-pnl.md) separates
a change in the curve grid from published fixings and market moves.
The [CCP basis example](yield-curves/ccp-basis.md) compares the fixed rate
spread at two clearing houses with the cost of funding both margin balances.
The [quote hedge example](yield-curves/quote-hedge.md) measures DV01 on
scripted coupons, applies trading limits and checks the residual by refitting.
The [noncash collateral guide](yield-curves/asset-collateral.md) prices a delayed
script payment and checks its rate and gearing sensitivities.
The [cash collateral schedule](ccy-curves/scheduled-collateral.md) shows when
risk transfers between two agreements on a cross-currency swap.
The [dual overnight swap example](ccy-curves/compounded-rfr-xccy.md) traces
independent fixing calendars, overnight weights, FX resets and scripted curve risk.
The [RFR calibration example](ccy-curves/rfr-calibration.md) recovers foreign
discounts from par spreads and checks quote sensitivities by refitting.

## Documentation Conventions

Use relative links between guides and repo-relative paths when naming source
files. Mathematical notation uses `$...$` and `$$...$$`. Put reusable method
explanations in the corresponding chapter and update this index when adding a
chapter. Use one canonical page per topic and link to it directly; remove obsolete
redirect pages when reorganizing guides. Favor readable explanations and useful
examples over exhaustive detail. Source comments should stay brief and explain
local constraints; references run from documentation to code, not from code to
documentation.
