# Changelog

Notable, fundamentally-important changes to the DAL C++ quantitative finance library.
This file records **breaking changes, major new capabilities, new methodologies, and
significant methodology shifts only** — not every commit or minor fix. Routine refactors,
test work, formatting, and build/CI changes are deliberately omitted.

The library is documented as a single current version; the docs under `docs/` always
describe the latest state. This changelog is the only place historical context is kept.

## Entry format

Each entry is a short bullet under a dated heading, in the form:

- `<area>: <one-line description>` — link to the relevant doc or PR where useful.

Only add a heading when a qualifying change ships. Do not create empty future headings.

## 2026-12-31

- Add native [counterparty credit risk and xVA engine](docs/methodology/xva.md)
  in C++ (`dal-cpp/dal/risk/xva/`, `<dal-public/src/xvavaluation.hpp>`) and
  Python (`dal-python`), covering streaming GSR and multi-currency $\mathbb{Q}^d$
  GSR-FX exposure (swaps, FRAs, compounded OIS, FX forwards, MTM resetting XCCY,
  and Bermudan AMC swaptions), bilateral CSA with dual-clock MPOR and foreign
  cash collateral, true single-pass incremental xVA, CDS IFT quote Jacobians,
  bilateral first-to-default and factor-coupled WWR weights, two-layer
  reverse-mode AAD sensitivities, and FVA/ColVA/MVA/KVA policy adjustments.
- Add [enhanced GSR-SLV](docs/models/gaussian-short-rate.md#enhanced-gsr-slv-andersen-qe-m-and-per-factor-leverage)
  with Andersen (2008) QE-M drift-free CIR variance discretization and optional
  per-factor local leverage surfaces for Feller-violating smiles and opposing
  cross-tenor skews.

## 2026-12-27

- Run [compiled script benchmarks](dal-cpp/benchmarks/script_mc_perf/README.md)
  with whole-path JIT for IRN, randomized LSMC, frozen exercise curvature,
  larger hybrid models and market-IV local-volatility pricing.
- Request [full Monte Carlo Hessians](docs/methodology/aad/monte-carlo-second-order.md)
  for selected risk factors in C++ and Python.
- Compile [historical script state and shared portfolio outputs](docs/methodology/aad/engines.md#script-path-selection)
  with optional reverse checkpointing and cache-aware execution.
- Inspect [JIT execution by phase](docs/methodology/aad/engines.md#observing-execution)
  across Script MC, LSMC, AMC, CalibrationMC and portfolio replay, including
  forward-only kernels, fallback reasons and prepared-plan reuse.

## 2026-12-24

- Set [script payment lags](docs/methodology/script_engine.md#payment-lag)
  from event dates or schedule boundaries with calendar days, business days,
  named holiday centers and business-day adjustments.

## 2026-12-22

- [Automatic smoothing for scripted AAD](docs/methodology/script_engine.md#automatic-smoothing)
  recognizes vanilla payoffs, scales digital transitions and reuses binary state weights.

## 2026-12-20

- [Hedge a portfolio of quote sensitivities](docs/yield-curves/quote-hedge.md)
  with grouped risks, quantity bounds and AADET derivatives for stable solutions.
- [Explain CCP basis](docs/yield-curves/ccp-basis.md) with separate discount and
  projection curves, initial margin funding costs and scripted AADET sensitivities.
- Prefer the [JIT AAD engine](docs/methodology/aad/engines.md) for scripted
  valuation, calibration and general derivatives, with selectable AADET execution.
- Store up to three scalar [tape edges](docs/methodology/aad/tape-storage.md)
  inside each eligible node and use a single `edges_` stream for other edges.
  Eligible vector updates at widths 4, 8 and 16 store two weights in one slot.
  Store one 32-bit end index per pointwise second-order statement. Raw tape
  users must migrate from `ders_` and `argPtrs_`. Use `AAD::MAX_NODE_EDGES`
  for the 65,536-operand limit. `AAD::DATA_SIZE` now denotes the ordinary
  block size of 8,192 entries. The types of `Tape_::nodes_` and
  `Tape_::adjointsMulti_` have changed. Use `AAD::BLOCK_SIZE` for the
  2,048-node blocks, `AAD::ADJ_BLOCK_SIZE` for ordinary 8,192-double
  blocks and `AAD::ADJ_SIZE` for the 32,768-lane limit. Rebuild binaries using AAD
  headers, including clients of `TapeCapacityBudget_` and `TapeCapacityScope_`.
- Return the [AAD mode guard](docs/methodology/aad/recording.md#adjoint-mode-and-lifetimes)
  by value. Keep the result of `SetNumResultsForAAD` in an `auto` variable.
  Replace explicit `std::unique_ptr` declarations and recompile C++ callers.
- Specialize [segmented path replay](docs/methodology/aad/segmented-paths.md)
  for the kernel type. Code taking the address of `ExecuteSegmentedPath`
  can select the `SegmentedPathKernel_` specialization for virtual dispatch.

## 2026-12-19

- [Explain term portfolio P&L](docs/yield-curves/rate-portfolio-pnl.md) across
  two closes using synthetic forward quotes, published fixings and scripted AADET risk.
- [Fit meeting dates and year-end spreads jointly](docs/yield-curves/meeting-turn-fit.md)
  to single-period overnight and term rates and compute scripted AADET quote risk.
- Model [meeting dates and year-end turns](docs/yield-curves/meeting-turns.md)
  with named forward levels, temporary spreads and AADET risk on scripted coupons.
- Fit [foreign discount curves to overnight cross-currency par spreads](docs/ccy-curves/rfr-calibration.md)
  and propagate scripted prices back to the market quotes with AADET.
- Price [resettable and mark-to-market overnight cross-currency swaps](docs/ccy-curves/compounded-rfr-xccy.md)
  with independent lookback, observation shift and lockout rules, script replay and AADET risk.

## 2026-12-18

- Price [credit default swaps, zero-coupon inflation swaps and discrete-dividend forwards](docs/asset-cashflows.md)
  with hazard calibration, publication-aware CPI and event sensitivities.
- Simulate [FX and foreign equities](docs/models/hybrid-model.md) jointly with domestic
  rates, quanto drift, script exercise features and first-order AAD risk.
- Price [fixed-notional cross-currency swaps with two compounded overnight legs](docs/ccy-curves/compounded-rfr-xccy.md)
  using separate publication times, payment dates, script replay and AADET risk.

## 2026-12-17

- Value [unsettled historical script payments](docs/methodology/script_engine.md#retained-observations-and-payment-dates)
  through the payment date with original fixings and live discount risk.
- Price [cross-currency swaps under named cash collateral agreements](docs/ccy-curves/cash-collateral.md)
  with effective discount curves, scripted cash flows and AADET sensitivities.
- Preserve [named projection routes in GSR](docs/models/gaussian-short-rate.md#named-term-projections)
  across static term curves, simulation, stochastic basis factors and risk labels.
- Discount [payments under noncash collateral](docs/yield-curves/asset-collateral.md)
  with separate asset and direct rates, archived scripts and AADET gearing risk.
- Price [scheduled cash collateral changes](docs/ccy-curves/scheduled-collateral.md)
  in cross-currency swaps with script replay and per-agreement AADET risk.
- Simulate [stochastic tenor spreads](docs/models/gaussian-short-rate.md#stochastic-tenor-spreads)
  in standalone GSR with correlated factors, scripted term and swap rates and AADET risk.
- Require complete [historical monitoring](docs/methodology/index_parsing.md#historical-monitoring)
  and return the observed, collared extremum. Custom paths that inherit
  `IndexPath_::Extremum` now throw until they implement it.

## 2026-12-16

- Compute [Hull-White convexity for overnight futures](docs/yield-curves/overnight-futures.md#hull-white-convexity)
  in native C++ and Script Engine pricing with AADET curve and model sensitivities.
- Price [named term coupons and same-tenor basis](docs/yield-curves/term-projection-keys.md)
  by collateral agreement in C++. Script evaluation and AADET distinguish
  independent, shared and spread-based curves down to quote DV01.
- Allow [two-tenor basis quotes in joint curve calibration](docs/yield-curves/joint-quote-risk.md#three-curve-basis-example)
  with analytic and bumped derivatives. Compare native quote DV01 with a
  three-stage Script Engine refit in `joint_basis_script`.
- Correct [MTM cross-currency principal exchanges](docs/ccy-curves/pricing-calibration.md#cashflow-and-notional-modes)
  across native, script and Gaussian valuation. This changes prices, spreads
  and calibrated curves. Re-export MTM scripts that used the opposite reset sign.
- Add [arithmetic and compounded overnight futures](docs/yield-curves/overnight-futures.md)
  in core C++ with price points, variation margin, script replay and AADET risk.
- Add [strict curve routing](docs/ccy-curves/pricing-calibration.md#strict-curve-routing)
  to explicit C++, Python and Excel curve blocks. Pricing, calibration and
  native AAD can require exact collateral and projection tenor bindings.
- Compound ordinary OIS trades over business-day intervals. One fixing can
  cover multiple calendar days. [Export the same trade to the Script Engine](docs/ccy-curves/compounded-ois.md#convert-an-ois-trade)
  for pricing, calibration and AAD risk in C++.

## 2026-12-13

- Add [batch XCCY spot Delta with basis recalibration](docs/ccy-curves/pricing-calibration.md#fx-spot-delta-with-basis-recalibration)
  to C++, Python and Excel. Staged EXACT results now retain their calibration
  inputs. Rebuild C++ clients for the changed result layout.
- Share market IV refits across Bermudan and American PDE trades and report
  individual and [weighted portfolio quote risk](docs/methodology/pde/early-exercise.md#portfolio-market-quote-risk)
  in C++, Python and Excel.

## 2026-12-15

- Prepare natural-cubic and mixed log-DF curvatures for passive and tape-active
  curves with bounded storage, so active log-DF and zero-rate queries no longer
  materialize dense weight rows; XCCY verification reuses the parsed calibration
  product.
- Correct banded transpose solves and accumulator rotations, guard AAD mode changes
  while nodes are live, use accurate normal tails, adapt the Merton Poisson sum,
  reject invalid numeric/date inputs and stale calibration cache entries, and
  serialize fixing-store access. Passive zero-rate curves use the prepared
  interpolation path; fixing snapshots use ordered lookup, and benchmark smoke
  runs are bounded.

## 2026-12-12

- Reconcile fixed and floating IRS coupons in C++, Python and Excel with
  signed amounts, fixing sources and present values. IRS trades support
  optional maturity-anchored schedules for front stubs.
  [Reconciling IRS coupons](docs/public-api.md#reconciling-irs-coupons)
- Generate monthly coupon dates from the original schedule anchor. A short
  month can change subsequent dates, stub flags and valuations relative to
  schedules built by iterating from the previous coupon.
  [Schedules and day counts](docs/methodology/dates.md#schedules-and-day-counts)
- Add `Interp1NewLinearSmoothedAdjacent` for fits penalized over each adjacent
  interval, retaining the existing smoothing convention for existing callers.
  [Smoothed linear fits](docs/methodology/interpolation.md#smoothed-linear-fits)

## 2026-12-05

- Compute Bermudan and American market local-volatility PDE risk per IV or
  premium quote on a shared time grid in C++, Python and Excel.
  [Market quote risk](docs/methodology/pde/early-exercise.md#market-quote-risk)
- Physically settled European and Bermudan swaptions support two-factor GSR
  through the existing C++, Python and Excel Monte Carlo entry points, with
  hard exercise, held-out diagnostics and frozen first-order AAD on full-rank
  simulation grids. [Physical exercise](docs/models/gaussian-short-rate.md#physical-exercise-into-cash-flows)
- Price fixed-curve FX spot Delta for individual XCCY cash flow trades and
  batches in C++, Python and Excel.
  [Fixed-curve FX spot Delta](docs/ccy-curves/pricing-calibration.md#fixed-curve-fx-spot-delta)

## 2026-12-01

- Curve risk for same-currency portfolios supports multiple forecast tenors
  sharing one OIS discount curve in C++, Python and Excel.
  [Sequential multi-curve calibration](docs/yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting)
- Price Bermudan and American vanilla options from a certified market
  local-volatility grid in C++, Python and Excel, with exercise regions and
  numerical diagnostics. [Market local volatility PDE](docs/methodology/pde/early-exercise.md#market-local-volatility)
- Generate portfolio PV risk to market IV and premium quotes with one fit and
  shared paths per direction in the C++ SDK, Python and Excel.
  [Portfolio PV quote risk](docs/models/market-iv-surface.md#portfolio-pv-quote-risk)
- Single-factor GSR scripts can exercise into dated cash flows for physically
  settled European and Bermudan swaptions. The engine builds the exercise
  policy, settles the selected coupons, and provides conditional PV diagnostics
  and AAD risk with frozen and retrained policy modes. [Physical exercise](docs/models/gaussian-short-rate.md#physical-exercise-into-cash-flows)

## 2026-11-29

- Compiled Bermudan scripts with a frozen LSMC policy expose native second-order
  risks for single-asset Black–Scholes and one-factor GSR through the ordinary
  Monte Carlo value interfaces. [Live exercise risk](docs/methodology/aad/frozen-exercise-risk.md#live-exercise-with-a-frozen-policy)
- Monte Carlo pricing accepts named diagonal second-order selections and returns
  Gamma/Volga-style results through the ordinary C++ and Python value interfaces.
  The previous BumpOverAAD curvature engines and their direction/step APIs are
  removed. See [selected second-order risk](docs/methodology/aad/monte-carlo-second-order.md#selected-second-order-risk-in-monte-carlo-pricing).
- Native second-order AAD supports smooth pointwise/shared Hessian products and
  fixed-plan Dupire quote Greeks. See [Dupire quote Greeks](docs/methodology/aad/dupire-second-order.md).

## 2026-11-23

- C++, Python and Excel expose same-currency staged portfolio quote DV01,
  including the signed buckets in each trade's PV currency.
  [Sequential multi-curve calibration](docs/yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting)
- The installed C++ SDK, Python and Excel evaluate script PV risk to
  individual market IV and premium quotes. Results include paired sampling
  errors, fit branches and surviving sides of partial refits.
  [Script PV quote risk](docs/models/market-iv-surface.md#script-pv-quote-risk-in-the-sdk-python-and-excel)

## 2026-11-22

- Core C++ callers can construct certified local-vol model pairs for one
  script quote bump and inspect per-side fit branches and failures.
  [Script quote refits](docs/models/local-volatility.md#model-pairs-for-script-quote-refits)
- `curve` — Core rate portfolios can aggregate signed quote DV01 by PV
  currency from sequential discount and forward fits, including the forward
  base dependency. [Staged calibration](docs/yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting)

- `curve` — Sequential discount and forward calibration records map native
  PV gradients to input-quote derivatives using the forward curve's dependence
  on the fitted discount curve. [Staged calibration](docs/yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting)
- Core C++ quote-risk snapshots return the decimal par rate of a registered
  compounded OIS and its signed sensitivity to each selected calibration quote
  in bp/bp. The installed public SDK, Python and Excel expose the owning
  result and its diagnostics. See [compounded OIS](docs/ccy-curves/compounded-ois.md).

## 2026-11-21

- `curve` — Core C++ callers can retain the fitted components, native parameters
  and input-quote to residual-row mapping from a sequential discount and
  forward calibration. [Staged calibration](docs/yield-curves/construction.md#sequential-multi-curve-calibration-ois-discounting--tenor-forecasting)

## 2026-11-20

- `random`: Sobol uniform and normal batch getters in C++, Python, and Excel
  report `RandomSequenceExhausted` when a request exceeds the remaining
  capacity, before consuming points or changing the native output matrix.
  Callers can retry with fewer paths on the same handle. Zero-path requests
  succeed even at exhaustion, and positive zero-dimensional batches advance
  one point per row. C++ consumers must rebuild with updated DAL headers and
  link against the matching core library to pick up the inline getter changes.
  See [sampling](docs/methodology/monte-carlo/sampling.md#rng-input-domains-and-exhaustion).

## 2026-11-19

- Invalid legacy Fixings JSON timestamps now raise `ARCHIVE_DATETIME_INVALID`
  with the exact `/fixing_times/<index>` path. Migrate C++ catches for
  `std::invalid_argument` and `std::out_of_range` to `Dal::Exception_` or
  `std::runtime_error`. Migrate Python catches for `ValueError` and `IndexError`
  to `RuntimeError`. Use the error code and field path to identify this diagnostic.
  The `actual` field is an escaped single-line preview of at most 256 bytes.

## 2026-11-18

- Quote-risk state migrates from `/1` to `/3` for single-curve and both XCCY
  kinds, and from `/2` to `/4` for generic joint provenance. Exact binary64
  valuation/fixing times prevent subsecond stale-state acceptance. All new state
  hashes change; historical state is metadata only and fails live admission.
  Axis and market-IV request `/2` identities remain unchanged. See the
  [migration contract](docs/public-api.md#exact-quote-risk-state-and-historical-migration).
- JSON DateTime values now preserve exact binary64 day fractions. New readers
  accept legacy timestamps and reject duplicate fixing keys; old readers cannot
  read the new time objects. Whole-second display rounds and clamps at day end,
  while existing fingerprint domains retain their frozen legacy time bytes.
- RNG constructors validate numeric conversions before allocation. Sobol keeps
  its 32-bit address domain. Single draws report exhaustion before changing
  state or output. Valid seeds reproduce their original streams. See the
  [sampling contract](docs/methodology/monte-carlo/sampling.md#rng-input-domains-and-exhaustion).
- Market-grid local-volatility core `Init` now checks the complete request frozen
  by `Allocate` and reports structured preparation errors without changing valid
  prepared state. Independent equal copies and correct retries are accepted.
- Market-grid local-volatility request fingerprints use the `/2` domain with
  exact fixing dates and binary64 day fractions, including unused history.
  All request hashes change, including requests without fixings; `/1` hashes
  and numerical manifests retain their original producers and cannot be compared
  across versions. Source/model identities and the 23-field execution report
  remain on their existing schemas. See the [identity contract](docs/models/local-volatility.md#request-identity-and-execution-reports).

## 2026-11-17

- Add C++ facade, strict Python bindings and typed Excel factories for the
  owning market-grid local-volatility MC model, with detached source/carry/
  execution diagnostics and passive pricing through the existing engine.
  Date, horizon and unsupported-risk checks apply across all three interfaces.
  See the [model guide](docs/models/local-volatility.md#owning-market-model-in-core-c).

- **Market-IV short-time Dupire** — retain representable local variance and
  volatility when Black prices or density underflow. Prices and absolute
  derivatives retain separate availability and range diagnostics.

## 2026-11-16

- Add owning core C++ market-grid local-volatility Monte Carlo with same-source
  nonflat forward/discount carry, dated horizon admission, passive script
  pricing and detached resource diagnostics. AAD, risk and EXERCISE are
  unavailable. Independent numerical qualification, facade/language factories,
  dedicated examples, formal performance acceptance and live Windows worksheet
  validation remain incomplete. See the
  [core model guide](docs/models/local-volatility.md#owning-market-model-in-core-c).

- Add native compounded OIS execution and same-source calibration for None,
  Lookback, ObservationShift and Lockout on one frozen `/2` date/weight mapping.
  Public C++, strict Python factories and Excel handles expose owning 22/26-column
  schedule audits, while `/1` defaults, archives, source and identities remain
  compatible. Rebuild core, facade and bindings together; this is not an
  old-binary ABI guarantee. See the [OIS contract](docs/ccy-curves/compounded-ois.md).
- Admit verified `/1` and `/2` OIS to owning full/PV-only fixed-contract Price
  quote risk for single-target, square full-rank EXACT calibrations. Registered
  contracts retain fixed K/N, complete context identity and checked implicit
  response; signed DV01 is raw currency sensitivity times `1e-4`. See the
  [public API](docs/public-api.md#explicit-compounded-ois) and
  [snapshot contract](docs/methodology/script_calibration_contract.md#script-curve-quote-risk-snapshots).

## 2026-11-15

- Add core C++ versioned OIS observation preparation for None, Lookback,
  ObservationShift and Lockout, with frozen audited date/weight mappings and
  verified `/2` archives. New-mode execution remains explicitly unavailable;
  existing `/1` defaults, archives, source and identities remain compatible.
  See [observation preparation](docs/ccy-curves/compounded-ois.md#core-observation-schedule-preparation).

## 2026-11-08

- **Early-exercise PDE diffusion tails** — retain binary64 significands with
  separate integer exponents during private triangular solves and measure
  physical componentwise residuals per row. Short-expiry and wide-domain
  tails avoid loss of significant digits and residual underflow while keeping
  the original linear/LCP limits and resource contracts. See the
  [solver method](docs/methodology/pde/early-exercise.md#original-lcp-residuals).

- Add owning core C++ early-exercise PDE risk on a shared fixed numerical plan:
  Delta, finite-scale Gamma, Vega and native carry partials, with per-risk
  unavailability, passive caller-tape preservation and cumulative work/storage
  budgets. Public C++ aliases, strict owning Python bindings and Excel
  risk handles/tables project the same records, with detached getters and
  cumulative resource diagnostics. See the
  [risk contract](docs/methodology/pde/early-exercise.md#owning-core-risk-request).
  Runnable core/public/Python examples and an Excel worksheet recipe show
  full-risk tables, per-row availability and PARTIAL handling; see the
  [example entry points](docs/methodology/pde/early-exercise.md#runnable-risk-examples).

## 2026-11-07

- Add a runnable public compounded OIS example with mixed history/projection,
  holiday weights, delayed payment, raw native partials and owning errors;
  publish complete interface recipes and scoped product/resource benchmarks.
  See the [calling guide](docs/ccy-curves/compounded-ois.md).

- Expose the same explicit compounded OIS preparation, source construction and
  direct native evaluation through public C++, read-only Python and strict typed
  Excel tables, with owning diagnostics and absent-value getters. See the
  [interface contract](docs/public-api.md#explicit-compounded-ois).

- Add core compounded OIS Price/ParRate evaluation, owning cashflow/source
  reports, native FD/AAD partials and calibration through explicit ON routes.
  Stable checked log-products retain small accrued interest; historical,
  future and mixed coupons share one source. P1 quote risk remains excluded.
  See [direct native evaluation](docs/methodology/script_calibration_contract.md#direct-native-evaluation-and-calibration).

- Add ON literals and internal table-bound compounded OIS source execution,
  with checked chronological products, historical fixing keys, source locations
  and explicit rejection of future projection, general MC and P1 quote risk.
  See the [controlled kernel](docs/methodology/script_calibration_contract.md#controlled-source-execution).

- Add core structural preparation for explicit compounded OIS tables, with
  frozen calendar provenance, strict date/accrual rules, payment statuses,
  owning diagnostics and a separate JSON identity. This does not enable
  compounded OIS pricing or calibration. See the
  [contract](docs/methodology/script_calibration_contract.md#explicit-compounded-ois-table-preparation).

## 2026-11-06

- Add the independent `DAL::public` script curve quote-risk example and align
  C++/Python/Excel guides with explicit snapshot accuracy, fixed-contract
  signed PV/raw/DV01, ordered quote axes and owning rejection diagnostics.
  See the [example](dal-public/examples/script_curve_quote_risk/script_curve_quote_risk.cpp)
  and [contract](docs/methodology/script_calibration_contract.md#script-curve-quote-risk-snapshots).

- Script curve risk interfaces: expose owning snapshots and deterministic PV/raw/DV01
  through public C++, Python and typed Excel handles with numerical rejection diagnostics.

- Script curve risk: add deterministic PV quote risk from admitted EXACT snapshots,
  with native AAD gradients, cached checked transpose solves and decimal raw/DV01 outputs.

- **Script curve quote mapping** — added passive core native-parameter responses
  with raw-root, pivot, condition and backward-error admission, one cached
  factorization and owning unavailable results. Full-rank admission rejects
  unobserved forward coordinates; PV quote risk and language projections remain
  unavailable. See the
  [snapshot contract](docs/methodology/script_calibration_contract.md#script-curve-quote-risk-snapshots).

- **Script curve risk snapshots** — added owned core snapshots with explicit
  accuracy, native/quote axes, structural admission and context identity checks.
  Numerical quote risk remains unavailable; structural success does not certify
  rank or root accuracy. See the
  [snapshot contract](docs/methodology/script_calibration_contract.md#script-curve-quote-risk-snapshots).

## 2026-10-27

- **Typed calibration preparation** — added raw-only residual evaluation and
  optional caller-owned preparation caches for core curve and XCCY calibration.
  Compatible repeated calibrations avoid report assembly and repeated script
  lowering without changing instrument settings or preparation defaults.
  Default-bound products are parsed once and reused for read-only deterministic
  preparation. Deterministic curve evaluation uses compact forward lowering,
  bound curves and small scratch storage, with diagnostics built on failure
  rather than success. No evaluation state is shared. See the
  [calibration contract](docs/methodology/script_calibration_contract.md#native-curve-instrument-calibration).

- **Unified curve calibration drivers** — typed curve and XCCY calibration now
  shares the native `RunCurveCalibration` and its `Find`/`Approximate` paths,
  with optional explicit approximate fit weight, preserved parameter scaling,
  inclusive initial-fit acceptance and owning failure state. Scripted
  instruments no longer use a separate solver for these paths. See the
  [calibration contract](docs/methodology/script_calibration_contract.md#native-curve-instrument-calibration).

- **Excel curve construction and script examples** — added `DISCOUNTPWC.NEW`
  and explicit discount/projection `CURVEBLOCK.NEW`, with script-first public
  and worksheet yield/XCCY calibration examples that construct dated script
  definitions directly. See the
  [Excel examples](dal-excel/README.md#direct-script-curve-calibration-examples).

## 2026-10-24

- **Core mixed-mapping XCCY MC baskets** — added immutable prepared member
  allocations with absolute scalar seeking, complete estimator covariance and
  owning partial failures. Members retain their dated grids and fixed phase
  reservations; covariance describes marginal estimation error. Frozen numerical
  acceptance remains unmet. See the
  [core basket guide](docs/methodology/script_calibration_contract.md#prepared-core-xccy-mc-baskets).

- **Public mixed-mapping XCCY baskets** — added C++, Python and Excel
  Prepare/Evaluate calls with required phase, sampling and fixing snapshot,
  owning partial failures and separate complete/partial/outcome JSON exports.
  A public C++ example demonstrates member estimates and full estimator
  covariance. No product basket validator or calibrated quote risk is provided;
  frozen numerical acceptance remains unmet. See the
  [basket calling recipe](docs/methodology/script_calibration_contract.md#calling-prepared-xccy-mc-baskets).

- **Public stochastic XCCY** — added typed C++, Python and Excel access to
  the domestic-collateral Gaussian model, explicit stochastic staged fitting,
  same-source GaussianFast and phased script MC with native partials and owning
  diagnostics. Separate result extensions retain mapping and phase ranges;
  existing report tables and legacy defaults are unchanged. Frozen MC precision
  acceptance remains unmet; this does not deliver calibrated quote risk. See the
  [stochastic XCCY guide](docs/methodology/script_calibration_contract.md#stochastic-xccy-model-and-phased-mc).

## 2026-10-23

- **Staged XCCY instrument calibration** — added shared Price/BasisSpread
  observations over frozen domestic/foreign backgrounds, native basis parameters,
  scaled EXACT/APPROXIMATE fitting and owning failure reports in C++, Python
  and Excel. Existing native staged/joint behavior is preserved; XCCY MC and
  calibrated quote risk remain unavailable. See the
  [staged XCCY guide](docs/methodology/script_calibration_contract.md#staged-xccy-instrument-calibration).

## 2026-10-22

- **Deterministic XCCY script cashflows** — added one-time native import,
  complete source/AST and event-date admission, Price/signed BasisSpread and
  native raw FD/AAD for supported dual-leg principal/reset/MTM mappings.
  Future FX preserves the basis direction; NativeXccyTimestamp freezes exact
  history and same-time policy. Stochastic XCCY and quote risk remain unavailable.
  See the [XCCY guide](docs/methodology/script_calibration_contract.md#deterministic-xccy-script-cashflows).

- **Public GSR script calibration** — added required frozen-valuation settings,
  selected-g fitting through existing Gaussian fast/MC drivers in C++, Python
  and Excel, owning model/report failures and separate fit, numerical and held-out
  outcomes. The same bound instrument supports subsequent MC repricing; calibrated
  quote risk remains unavailable. See the [GSR interface guide](docs/methodology/script_calibration_contract.md#gsr-instrument-calibration-settings-and-results).

- **Public script calibration interfaces** — added owning typed reports,
  immutable contract/binding and native-import facades, curve calibration and
  explicit same-instrument MC repricing in C++, Python and Excel. Reports
  retain actual methods, native axes and failures; calibrated quote risk
  remains unavailable. See the [interface guide](docs/methodology/script_calibration_contract.md#public-c-python-and-excel-interfaces).

- **Gaussian script Price MC calibration** — added an explicitly enabled core
  selected-g driver for admitted scalar Price programs, including running
  arithmetic averages, with raw native Jacobians, bounded fitting and separate
  fit, numerical-validation and held-out outcomes. Fit and held-out rows require
  a common normal-draw dimension. Existing vanilla fast paths
  retain their checks. See the
  [MC calibration guide](docs/methodology/script_calibration_contract.md#gaussian-script-price-mc-calibration).

- **Deterministic curve script families** — added one-time FRA, IRS,
  period-forward OIS and Basis imports plus weighted/amortizing source
  cashflows, with source-derived Price/par, explicit projection binding and
  raw native FD/AAD. New families remain deterministic and preserve explicit
  settlement, fixing, units and annuity limits. See the
  [curve-family guide](docs/methodology/script_calibration_contract.md#deterministic-fra-swap-basis-and-custom-cashflows).

- **Gaussian Caplet/Swaption script Price** — added bounded core one-time
  exporters, source-derived native Gaussian Price fast paths and signed
  RateStrike bindings, with same-contract MC/AAD validation and explicit
  payment-measure, effective-rank and derivative admission limits. See the
  [rate-option guide](docs/methodology/script_calibration_contract.md#gaussian-caplet-and-swaption-price).

- **Native-coordinate script curve calibration** — added prepared Deposit
  observations, explicit candidate curve routing, FD/AAD raw measure Jacobians
  and ordered curve stages. New EXACT/APPROXIMATE acceptance separates row
  scales from fit weight and L2 tolerance; legacy native calls retain their
  existing behavior. See the [curve instrument guide](docs/methodology/script_calibration_contract.md#native-curve-instrument-calibration).

- **Compiled Monte Carlo default** — core and public C++, Python, and Excel
  Monte Carlo APIs use compiled evaluation by default, including AAD and LSMC.
  Unset C++ flags, Python `None`, and blank Excel settings select compiled
  execution; explicit `compiled=false` retains tree-walk execution. See
  [script evaluation](docs/methodology/script_engine.md#tree-walk-and-compiled-evaluation).

## 2026-10-21

- **Gaussian BondOption script calibration** — added core one-time import,
  descriptor-derived fast Price and selected-g bounded calibration, with
  same-contract MC/AAD validation and explicit derivative/model/settlement
  admission boundaries. See the
  [BondOption guide](docs/methodology/script_calibration_contract.md#gaussian-bondoption-import-and-selected-g-fitting).

- **Same-source Deposit curve fitting** — added a one-time native Deposit
  exporter, fixed-layout log-linear candidate values/derivatives and a bounded
  one-node Brent adapter. Fixed contract coupons remain independent of market
  quotes, and the fitted curve reprices the original script through the shared
  MC bridge. See the [Deposit guide](docs/methodology/script_calibration_contract.md#native-deposit-import-and-candidate-curves).

- **Same-instrument script Monte Carlo** — added a core Deposit/Gaussian
  BondOption repricing bridge with reproducible disjoint pseudorandom batches,
  hard tree/compiled AAD, raw native Jacobians, pooled affine estimates and
  explicit value/gradient precision budgets. See the
  [contract guide](docs/methodology/script_calibration_contract.md#same-instrument-monte-carlo).

- **Script calibration preparation** — added complete AST admission for Deposit
  and Gaussian BondOption contracts, strict historical/branch receiver guards,
  shared cashflow and affine coefficient views with quotient partials, and
  context-bound method capabilities. See the
  [contract guide](docs/methodology/script_calibration_contract.md#structural-preparation).

- **Core script calibration contracts** — added immutable versioned script
  definitions and typed N/K bindings, quote/observation axes and structured
  failures, plus strict portable JSON and DAL archive round trips. Raw Product
  archives and legacy calibration APIs retain their behavior. See the
  [contract guide](docs/methodology/script_calibration_contract.md).

## 2026-10-19

- **Constrained market IV surfaces** — added owning C++/Python/Excel fitting
  of European PRICE/decimal-IV quotes under positive forward and deterministic
  proportional carry. Constrained SSVI with certified monotone theta provides
  continuous global static-arbitrage conditions, analytic fixed-k/K derivatives
  and explicit Dupire grids. Complete raw-quote refit bumps report finite-step
  responses and discrete regime changes. Quality, work or numerical failures
  provide diagnostics without a calibration snapshot; existing IVS, fixed-base
  spread risk and local-vol archive contracts remain unchanged. See the
  [market-IV surface guide](docs/models/market-iv-surface.md).

## 2026-10-18

- **Bermudan and American PDE pricing** — added owning core/public C++, Python
  and Excel interfaces for BS vanilla calls/puts with deterministic piecewise
  carry and exact ACT/365 events. Bermudan projection and American penalty
  rollback expose exercise regions, original LCP/linear-solve diagnostics and
  separate storage/work limits; failed solves publish no price. Fully implicit
  first-order time stepping is the default, with CN opt-in. This interface
  provides double prices without Greeks or local volatility. See the
  [early-exercise PDE guide](docs/methodology/pde/early-exercise.md).

## 2026-10-17

- **Script variadic extrema** — scalar `MIN(...)`/`MAX(...)` calls with more
  than two arguments now evaluate every operand: the parser folds extra
  arguments into nested binary extrema, applying the source-left selection
  rule at each level. Previously only the first two operands were read, so
  later operands were silently dropped in tree, compiled and constant-folded
  evaluation alike.
  See [script extrema](docs/methodology/script_engine.md).

- **Scoped GSR passive constants** — core C++ prepared compiled scalar AAD
  Monte Carlo can opt into shared constant leaves for native three-factor GSR,
  preserving default input registration and constructor semantics. See
  [scoped passive constants](docs/methodology/aad/passive-constants.md).

## 2026-10-16

- **Explicit compiled double SoA** — C++ ordinary Monte Carlo can batch exact
  single-worker Black–Scholes requests in 8–64 path lanes, preserving prepared
  observations, history and masked branch semantics. See
  [simulation](docs/methodology/monte-carlo/simulation.md#explicit-compiled-double-batching).

- **Bounded LSMC training opt-in** — compiled, single-worker exact Black–Scholes
  training can restore complete passive state in time blocks, preserving the
  native policy and named risks. Explicit memory admission includes historical
  compiled programs, QR, temporary capacities and retained AAD tape, with budgeted
  full-storage fallback.
  See [training checkpoints](docs/methodology/monte-carlo/lsm.md#opt-in-training-checkpoints).

- **Fast normal blocks** — Sobol and pseudo-random normal fills use runtime-selected
  AVX2 central-region conversion on x86-64, with SSE2/scalar fallbacks and unchanged
  uniform streams. Scalar and vector inverse-normal arithmetic share the build's
  fused or non-fused rounding policy for bitwise agreement within a build.
  See [normal precision](docs/methodology/monte-carlo/sampling.md#monte-carlo-normal-precision).

## 2026-10-14

- **Deterministic ordinary Monte Carlo** — scalar and weighted double/AAD
  valuation uses thread-independent chunks, ordered bounded numeric reduction
  and persistent worker state. PVs, all Greeks and weighted components repeat
  exactly across worker counts on the same build and floating-point environment;
  changed summation grouping can alter the last bits from earlier versions.
  Hard LSMC prices share this numeric grouping, retaining the same training
  and regression policy.
  See [simulation batching](docs/methodology/script_engine.md#batching-and-thread-pool).

## 2026-10-11

- **Excel LSMC policy curvature** — sealed native EXERCISE plans and owning
  results expose Frozen/RetrainedBump finite-step products, complete simulation
  settings and detached baseline-policy arrays and metadata. See
  the worksheet interface.

- **Excel segmented Monte Carlo risk** — immutable native settings and sealed
  script plans expose owning means, complete raw gradients and common-path
  finite-step Hessian products, exact uint64 scramble keys and separate path
  resource limits. See the worksheet interface.

- **Excel rate quote curvature** — owning native calibration snapshots,
  portfolio settings and results expose full recalibrated rate quote gradients,
  signed finite-step Hessian products and separate numeric/recording limits.
  See the worksheet interface.

- **Excel Dupire quote curvature** — immutable worksheet requests, plans and
  results expose full recalibrated quote gradients, signed finite-step Hessian
  products, complete quote metadata and separate native numeric budgets. See
  the worksheet interface.

- **Excel European PDE risk** — immutable worksheet settings, requests and
  results expose native fixed-grid call/put prices, all six first derivatives,
  chronological solve diagnostics and separate native memory budgets. See
  [the worksheet interface](docs/excel/README.md#european-pde-risk).

## 2026-10-10

- **European PDE financial interfaces** — public C++ and Python expose owning
  fixed-grid call/put prices and rate/volatility/strike adjoints, sharing the
  full terminal/coefficient/boundary chain with the native example and reporting
  actual per-step solve accuracy and separate payload/recording budgets. See
  [the financial interface](docs/methodology/aad/european-pde-risk.md#owning-financial-request).

- **LSMC financial interfaces** — public C++ and Python own closed Black–Scholes
  EXERCISE preparation and expose frozen/retrained policy curvature with complete
  passive policy metadata and separate inner/outer steps. See
  the Python interface.
- **Segmented Monte Carlo financial interfaces** — public C++ and Python own
  frozen Black–Scholes script preparation and expose segmented mean gradients
  and common-path finite-step Hessian products with explicit sampling and memory
  budgets. See the Python interface.
- **Python rate quote curvature** — immutable four-family calibration snapshots
  and weighted native rate portfolios expose recalibrated raw quote gradients,
  Gamma/cross-Gamma and Hessian products with explicit steps and budgets. See
  the Python interface.
- **Python Dupire quote curvature** — typed owning requests, plans and results
  expose recalibrated common-path Gamma, cross-Gamma and Hessian-vector estimates,
  with raw quote axes, explicit steps and numeric budgets. See
  the Python interface.
- **Smooth native second derivatives** — an opt-in C++ forward-over-reverse
  number and request driver compute smooth directional Hessian products without
  an outer finite-difference step, with scoped recording budgets and explicit
  capability limits. See
  [the forward-over-reverse contract](docs/methodology/aad/forward-over-reverse.md).
- **Native LSMC policy curvature** — Black–Scholes C++ requests distinguish
  curvature conditional on one frozen policy from differences of retrained
  policy-secanted gradients, with common paths, active historical constants
  and explicit inner/outer steps. Model provenance rejects Hybrid and custom
  preparations before training. See
  LSMC policy curvature.
- **Native rate-trade quote curvature** — weighted native rate and XCCY
  portfolios expose full recalibrated quote gradients and Hessian products,
  with an owning market, fixed historical observations and explicit PV currency.
  See rate-trade quote curvature.
- **Cross-currency quote curvature** — staged basis and joint cross-currency
  snapshots support full recalibration for native Gamma, cross-Gamma and HVP
  estimates, with sealed fixed curve blocks and historical rate/FX fixings.
  Fresh square inverse refinement retains the strict numerical admission check.
  See rate quote curvature.
- **Recalibrated rate quote curvature** — owning single-curve and same-currency
  joint snapshots rebuild exact square calibrations and their native analytic
  quote mappings for Gamma, cross-Gamma and HVP estimates, including direct
  objective quote dependence. See
  rate quote curvature.
- **Monte Carlo Dupire quote curvature** — C++ financial requests estimate
  Gamma, cross-Gamma and HVPs through full quote recalibration and rebuilt
  model/direct dependencies on common paths, with frozen historical fixings
  and owning raw-coordinate results. See
  MC quote curvature.
- **Recalibrated Dupire quote curvature** — explicit native scalar objectives
  produce quote Gamma, cross-Gamma and HVP estimates with a complete calibration,
  objective gradient and native calibration pullback at every quote point.
  Sealed base samples and fixed grids preserve the numerical calibration boundary.
  See Dupire quote curvature.

## 2026-10-09

- **Common-path Monte Carlo curvature** — selected Gamma, cross-Gamma and HVP
  estimates difference segmented native mean gradients over sealed common paths,
  with complete bump-domain admission, owning preparation/smoothing provenance
  and intersected per-path recording budgets. See
  Monte Carlo curvature.
- **Native directional curvature** — explicit bump-over-AAD requests return
  owning base gradients and Gamma/cross-Gamma/Hessian-vector estimates from
  fresh native recordings, with complete bump admission and separate numeric
  and tape budgets. See directional curvature.
- **Monte Carlo normal precision** — C++, Python and Excel settings explicitly
  select fast or precise inverse-normal conversion across valuation and risk
  replay. MRG32 and IRN now default to fast conversion, changing normal draws,
  prices and Greeks; select `Precise` to retain their previous conversion.
  MRG32 uses exact 64-bit recurrence arithmetic and direct batch filling with
  the same uniform stream. See [sampling](docs/methodology/monte-carlo/sampling.md#monte-carlo-normal-precision).
- **Segmented Black–Scholes Monte Carlo** — explicit native mean prices and
  gradients use common-path RNG/bridge integration, bounded exclusive lanes,
  ordered fixed-batch reduction and drained failure recovery. See
  [segmented Monte Carlo](docs/methodology/aad/segmented-black-scholes.md#segmented-blackscholes-monte-carlo).
- **Compiled Black–Scholes segmentation** — explicit native fixed-path gradients
  retain complete script/vector/fixing state, rebuild historical constant risks
  and check exact replay decisions while recording one segment at a time. See
  [compiled Black–Scholes paths](docs/methodology/aad/segmented-black-scholes.md#compiled-blackscholes-paths).
- **Segmented native path gradients** — an opt-in fixed-state C++ kernel driver
  recomputes fresh local recordings, checks branch/state replay and accumulates
  initialization, terminal and along-path parameter contributions with capacity
  budgets. See [segmented path recomputation](docs/methodology/aad/segmented-paths.md#segmented-path-recomputation).
- **Rate-trade Jacobian strategies** — direct dense planning avoids conflict
  construction; an explicit cached-plan request verifies current structure and
  falls back to the current dense matrix when reuse is unavailable. See
  [strategy selection](docs/methodology/aad/rate-trade-jacobians.md#choosing-a-strategy).
- **Rate-trade parameter Jacobians** — dense and verified compressed native AAD
  execution return complete owning price/parameter matrices across layered curves
  and the closed pricing families. See
  [complete rate-trade Jacobians](docs/methodology/aad/rate-trade-jacobians.md#complete-rate-trade-jacobians).
- **Rate-trade structural dependencies** — owning curve-coordinate supports and
  complete structural identity cover the closed pricing families and layered
  bases, admitting fresh numerical points while rejecting unavailable proof.
  See [rate-trade dependency capture](docs/methodology/aad/rate-trade-jacobians.md#rate-trade-dependency-provider).
- **Native structural Jacobians** — scope-bound input identity and fixed-width
  compressed reverse blocks reconstruct complete owning matrices from proven
  supports, including aliases and recorded solver composition. See
  [native execution](docs/methodology/aad/structural-jacobians.md#native-aad-execution).
- **Structural Jacobian plans** — owning conservative row supports and
  deterministic greedy colors recover complete matrices from supplied compressed
  gradients, with exact numeric payload admission. Supports require caller proof.
  See [structural plans](docs/methodology/aad/structural-jacobians.md).

## 2026-10-08

- **Recorded sampled PDE steps** — native AAD composes sampled theta steps with
  ordinary expressions and serial rollback, accumulating declared state,
  coefficient, boundary and time/theta risks with owning accuracy reports and
  capacity budgets. See
  [recorded PDE steps](docs/methodology/aad/pde-theta-steps.md#recorded-sampled-pde-theta-steps).
- **Sampled PDE theta-step pullback** — an owning numeric operator returns
  discrete state, boundary, rate, drift, variance, time-step and theta risks
  using a cached adjacent-pivot tridiagonal solve with physical forward/transpose
  accuracy checks and linear buffer capacity. See
  [sampled PDE steps](docs/methodology/aad/pde-theta-steps.md#owning-sampled-pde-theta-steps).
- **Recorded implicit roots** — native AAD composes owning equation
  linearizations with ordinary expressions and serial root events, preserving
  declared residual/transpose limits, shared invocation reports and capacity
  budgets. See [recorded implicit roots](docs/methodology/aad/implicit-roots.md#recorded-implicit-roots).
- **Implicit-root linearization** — an owning numeric operator maps supplied
  root-candidate adjoints through complete equation Jacobians, enforcing
  per-equation residual and transpose accuracy limits with independent seed
  columns and tracked buffers. See
  [implicit roots](docs/methodology/aad/implicit-roots.md#owning-implicit-root-linearization).
- **Recorded coordinate accuracy** — native AAD checks packed symmetric/banded
  solves under explicit forward/transpose limits, shares owning invocation
  reports with dense solves and contracts risk into packed inputs. See
  [recorded coordinate accuracy](docs/methodology/aad/linear-solves.md#recorded-coordinate-accuracy).
- **Checked coordinate accuracy** — an optional owning numeric solver enforces
  physical forward/transpose accuracy for packed symmetric and banded inputs,
  returning parameter risks directly without a dense matrix gradient or a
  second factorization. See
  [checked coordinate accuracy](docs/methodology/matrix.md#checked-coordinate-accuracy).
- **Recorded solve accuracy** — native dense solve events enforce explicit
  forward/transpose limits and return owning reports from successful full,
  suffix or prefix reverse invocations. Reports identify actual event/channel
  execution and survive checkpoint restoration and recording close. See
  [recorded accuracy](docs/methodology/aad/linear-solves.md#recorded-solve-accuracy).
- **Explicit solve accuracy** — an optional owning numeric solver checks declared
  forward and transpose backward-error limits, returns independent reverse
  reports and preserves large finite equation risks. Physical transpose
  snapshots and report buffers obey capacity budgets. See
  [accuracy policies](docs/methodology/matrix.md#explicit-forward-and-transpose-accuracy).
- **Recorded solve coordinates** — native AAD composes packed symmetric and
  banded parameters with ordinary expressions, aliases and scalar/vector
  reverse sweeps. One owning event retains packed bindings without a dense
  active expansion, with the existing checkpoint and capacity contracts. See
  [recorded coordinates](docs/methodology/aad/linear-solves.md#recorded-solve-coordinates).
- **Explicit solve coordinates** — numeric linear-solve pullbacks accept packed
  symmetric and variable-row band parameters, sum coupled symmetric gradients
  and compute parameter contributions directly without a dense matrix adjoint.
  Owning caches retain the existing pivoted LU and numerical checks. See
  [coordinate pullbacks](docs/methodology/matrix.md#symmetric-and-banded-solve-coordinates).
- **Native solve diagnostic results** — `LinearSolveWithDiagnostics` returns
  differentiable outputs and an owning passive diagnostic report, reusing one
  LU across forward, diagnostics and reverse. Cached and returned reports obey
  tape and caller budgets respectively; the report survives restore and close.
  See [recorded solves](docs/methodology/aad/linear-solves.md#recorded-dense-linear-solves).
- **Opt-in linear-solve diagnostics** — numeric solves reuse their LU to report
  infinity-norm reciprocal conditioning and per-RHS componentwise backward
  errors, with scaled compensated residuals and tracked scratch. Ordinary
  numeric and native recorded solves retain their existing caches and work.
  See [solve diagnostics](docs/methodology/matrix.md#optional-solve-diagnostics).

## 2026-10-07

- **Native recorded dense solves** — dense solves compose with scalar/vector
  native recordings, aliases, repeated reverse and checkpoint reuse, with
  owned caches and preallocation tape-budget admission. Tape copying/moving
  is uniformly disabled to preserve graph ownership. See
  [recorded solves](docs/methodology/aad/linear-solves.md#recorded-dense-linear-solves).
- **Independent dense linear-solve pullback** — a core C++ numeric operator owns
  normalized pivoted LU factors, supports multiple RHS and repeated concurrent
  reverse calls with adaptive RHS scaling, and returns dense matrix/RHS contributions with explicit pivot
  and non-finite arithmetic rejection. See
  [linear-solve methodology](docs/methodology/matrix.md#dense-linear-solve-pullback).
- **Compatible C++/Python/Excel script portfolio risk** — sealed trade and model
  ownership preserves shared model and private constant coordinates. Compatible
  trades share scenarios; incompatible meshes and distinct owners retain separate
  execution. Weighted objectives and blocked Jacobians return owning risk,
  capacity and provenance results, with native-empty and passive zero-column
  execution. See [portfolio APIs](docs/public-api.md#c-weighted-script-portfolios)
  and [portfolio methodology](docs/methodology/aad/portfolio-risk.md#sealed-script-portfolio-coordinates).

## 2026-10-06

- **Budgeted C++/Python/Excel script Jacobians** — ordered output blocks replay a
  single frozen preparation and return owning raw/report matrices, axes and
  execution diagnostics. Result payload, aggregate native tape and numeric
  scratch budgets admit known startup capacity before history and guard growth
  during execution. Python adds read-only requests/results; Excel adds immutable
  handles and spill tables. See [script Jacobians](docs/public-api.md#budgeted-script-jacobians).
- **Tracked DAL numeric allocation** — native scratch budgets use a stateless
  allocator across shared-library boundaries. This changes underlying standard
  iterator types; C++ consumers must rebuild and use DAL iterator aliases. See
  [capacity semantics](docs/methodology/aad/script-jacobians.md#budgeted-script-jacobians).
- **C++/Python/Excel weighted script risk** — ordered scalar output choices and passive
  weights produce one native AAD objective, with owning component means,
  weighted mean/gradient, reporting and preparation provenance. Exact numeric
  payload preflight precedes history and workers; price-only execution is
  explicit. Python supplies strict keyword requests, an output-axis query and
  detached read-only results while releasing the GIL for native work. Excel
  supplies immutable handles and component/gradient/snapshot tables. See
  [weighted script risk](docs/public-api.md#weighted-script-risk) and the
  [Python entry](docs/python/README.md#weighted-script-risk) and
  [Excel entry](docs/excel/README.md#weighted-script-risk).
- **Excel calibration and automatic Dupire requests** — immutable worksheet
  requests and sealed plans expose quote selections, exact retained payload
  budgets, explicit constant/direct dependencies and native AAD results. Passive
  getters retain native source metadata and raw/report projections. See
  [worksheet quote requests](docs/excel/script-settings.md#calibration-quote-requests).

## 2026-10-05

- **Python automatic Dupire script requests** — owning read-only requests and
  sealed plans expose mandatory surface/direct inputs, complete payload budgets
  and native Monte Carlo quote results. Typed direct bindings and callback-free
  GIL release reuse the accepted C++ planner and execution. See
  [automatic Python requests](docs/python/README.md#automatic-dupire-script-risk-requests).
- **Python calibration-coordinate requests** — owning read-only requests,
  plans and results expose native quote metadata, full/subset/empty selections,
  complete retained payload budgets and detached raw/report projections. Strict
  input parsing and callback-free GIL release reuse the native planner and VJP.
  See [Python quote requests](docs/python/README.md#common-calibration-quote-requests).
- **Automatic C++ Dupire script risk** — an owning request plan seals a native
  flat-rate Hybrid, exposes mandatory surface/direct input coordinates and checks
  the combined valuation/quote payload before execution. Explicit constant
  dependencies add fixed-surface quote partials once; immutable results preserve
  native estimator, provenance and report projections. See
  [automatic requests](docs/methodology/aad/dupire-quote-risk.md#automatic-c-dupire-risk-requests).
- **C++ calibration-coordinate requests** — passive owning plans select source-scoped
  quote coordinates, expose native axes and preflight the complete retained
  contribution payload. Immutable results preserve raw native derivatives and
  provide detached report projections with finite scaling checks. See
  [quote-coordinate requests](docs/yield-curves/jacobian-risk.md#c-quote-coordinate-requests).
- **Common C++, Python and Excel calibration pullback** — an owning boundary maps passive
  parameter adjoints from frozen Dupire or captured native curve provenance
  into one immutable result with separate calibration, direct and total quote
  contributions. Complete source checks preserve canonical coordinates and
  existing inverse scaling. Python adds strict optional curve-record capture,
  owning readonly values, detached matrices and callback-free GIL release.
  Excel adds optional native record capture, immutable common handles and
  detached contribution/source getters. See the
  [common calibration interface](docs/yield-curves/jacobian-risk.md#common-passive-c-calibration-pullback).

- **Frozen Dupire calibration quote pullback** — C++ snapshots retain numeric
  base IVS samples and complete calibration identity; native scalar reverse maps
  local-volatility node adjoints to spread quotes, with additive boundary seeds,
  separate direct contributions and explicit domain validation. The public
  Hybrid adapter checks retained model coordinates and typed component layout,
  requires every surface seed and returns quote risk alongside the passive
  valuation without rerunning Monte Carlo. See
  [AAD methodology](docs/methodology/aad/dupire-quote-risk.md#discrete-dupire-calibration-pullback).
  Python exposes the full chain with keyword configuration, custom/Merton IVS,
  detached surfaces and readonly passive results; the public C++ flat-BS
  convenience preserves deterministic carry. Excel exposes immutable calibration,
  seed and result handles with detached getters and complete model/valuation
  quote pullback; a shared model factory preserves frozen carry in both bindings.

- **Structured script risk across C++, Python and Excel** —
  `ValueByMonteCarloWithRisk` / `MonteCarlo_ValueWithRisk` return passive scalar
  results with ordered model/script IDs, mean derivatives, report factors and
  retained execution/model/history snapshots. Requests validate numeric payload
  budgets before preparation; getters extract existing data and diagnose legacy
  display collisions. See [AAD methodology](docs/methodology/aad/scalar-risk.md#structured-scalar-risk-results).

## 2026-10-04

- **Explicit native AAD production profiling** — opt-in request and task
  collectors expose phase wall time, actual thread CPU time, sampled tape
  storage, successful block allocations, and selected array payloads. The
  default-OFF build removes hot-loop instrumentation. `script_mc_perf` adds
  explicit cold, warm, and phase modes with fixed-path price/risk validation.
  See [AAD methodology](docs/methodology/aad/profiling.md#native-production-profiling).

- **Native AAD only** — remove XAD, CoDiPack and Adept implementations,
  submodule dependencies, build selections and installation exports. Enabled
  legacy backend options fail explicitly; rebuild libraries and consumers with
  native AAD. See [installation](docs/installation.md#native-aad-configuration).

- **Optional native AAD lifetime diagnostics** — the default-OFF
  `DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS` build checks active operands and adjoints
  for foreign tapes, discarded recordings/suffixes and reused slots before node
  access. Its ABI definition propagates to installed consumers and bindings.
  See [AAD methodology](docs/methodology/aad/lifetime-diagnostics.md#native-active-number-lifetime-diagnostics).

- **Scoped AAD recordings and checkpoints** — recording phases, opaque checkpoint
  handles, and owner/mode boundaries diagnose invalid use before tape mutation.
  Independent curve, MC, and LSM replay recordings reject nesting and recover
  after backend/cleanup failures. Native full clearing includes every vector
  channel and leaf. See [AAD methodology](docs/methodology/aad/recording.md#independent-recording-ownership).

- **Native AAD propagation precision** — nonzero adjoints are no longer truncated
  by an absolute threshold, preserving derivatives under intermediate rescaling.
  Multi-result zero seeds are isolated from non-finite local derivatives, and
  public Monte Carlo valuation diagnoses non-finite risk results. See
  [AAD methodology](docs/methodology/aad/README.md).

## 2026-10-03

- **perf: shared SIMD kernels and Eigen-backed dense product** —
  double-precision reductions (dot/sum/axpy) now run through AVX2/SSE2 kernels
  in `dal/math/simdkernels.cpp`, `Matrix::Multiply` dispatches to a pinned
  Eigen 3.4.0 submodule behind `DAL_USE_EIGEN`, and `Matrix_` drops per-row
  hook indirection for offset arithmetic. Kernel benchmarks: 3–5x on matrix
  products and inner products, ~2x on Cholesky factorization. See
  [Installation](docs/installation.md).

- **Gaussian hybrid bank-account integration** — plain GSR hybrid components
  sample the full rate integral with an independent internal bridge driver and
  insert rate-parameter knots into the shared grid. Constant-volatility equity
  option prices now retain the continuous-model Gaussian variance across event
  grids. `NumFactors()` and `SimDim()` include the internal driver; the named
  correlation matrix retains only its registered factors. Dated rate hybrids
  reject maximum steps below one day. See [Hybrid](docs/models/hybrid-model.md).

- **Low-rank Gaussian swaption pricing** — the analytic pricer reduces cashflow
  loadings to their independent Gaussian directions before applying its
  three-direction integration limit, allowing higher-factor models with a
  low-rank payoff. See [GSR](docs/models/gaussian-short-rate.md).

- **Delayed script payments (`PAYS expr ON date`)** — script payments may settle
  on a later literal date. Preparation binds each live delayed payment to a
  discount-factor slot on its event sample (`SampleDef_::discountMats_` /
  `Sample_::discounts_`, previously unwired plumbing), the model provides
  `P(t_event, t_payment)` (BS, correlated BS, GSR including hybrid rate
  components; GSR-SLV rate components fail preparation with
  `UnsupportedDelayedPayment`), and tree, compiled, fuzzy-AAD, and LSMC
  recording evaluators discount the payment through that slot, keeping AAD
  rate sensitivity through the discount factor. Same-date and settled payments
  behave like plain `PAYS`; a past event with a payment still outstanding on
  the evaluation date fails with `UnsettledDelayedPayment` (settlement follows
  the payment date, never silently dropped). `ON` became a reserved script
  keyword. See [Script engine](docs/methodology/script_engine.md).

- **Standard rate instruments and quotes** — bond options, caplets/floorlets,
  physically settled swaptions and dated coupons are model-agnostic protocol
  types (`BondOption_`, `Caplet_`, `Swaption_`, `EuropeanRateOption_`), and
  calibration/market quotes moved to standard `CalibrationQuote_` and `VolQuote_`
  with a `VolConvention_` enum (NORMAL, BLACK, SHIFTED_BLACK). GSR pricing and
  calibration consume the standard types; the previously GSR-prefixed Python and
  Excel bindings were renamed accordingly (for example `Caplet_New`,
  `CalibrationQuote_New`, `VolQuote_New`, `VolQuotes_Get_Prices`). See
  [GSR](docs/models/gaussian-short-rate.md).

- **Hybrid stochastic rate components** — the hybrid model accepts multi-factor
  GSR rate components and the GSR stochastic-local-volatility model as a single
  component. Standalone GSR and GSR-SLV models are unchanged; the hybrid adapter
  adds co-evolution with named-factor correlations (validated against the kernel)
  and the SLV Euler breakpoints on the shared timeline. See
  [Hybrid](docs/models/hybrid-model.md#stochastic-rate-components).

- **Shared bounded Gauss-Newton solver** — the bounded, damped Gauss-Newton fit
  used by GSR calibrations moved to `dal-cpp/dal/math/optimization/boundedgn.hpp`
  as a reusable component for any bounded least-squares problem.

## 2026-10-02

- **GSR-SLV market calibration** — physical swaptions support conditional valuation
  of future floating lags and retained fixings since evaluation. Normal, Black and
  shifted-Black market quotes, volatility/curve recalibration risk and selectable
  AAD calibration Jacobians are available through dal-public, Python and Excel.
  Excel SLV option prices now return three columns: price, pair standard error and
  conditional refinement difference. See [GSR](docs/models/gaussian-short-rate.md#market-volatility-quotes).

- **GSR-SLV calibration and quote risk** — bounded stochastic-volatility/leverage
  fitting, independent-path and finer-grid validation, held-out diagnostics and
  recalibrated price/curve quote sensitivities are available through dal-public,
  Python and Excel. See [GSR](docs/models/gaussian-short-rate.md#european-pricing-and-calibration).

- **GSR stochastic local volatility** — multi-factor Markovian HJM with normalized
  CIR variance, rate-shift leverage, bank-account discounting and model-input AAD
  is available through dal-public, Python and Excel. See [GSR](docs/models/gaussian-short-rate.md#stochastic-local-volatility).
- **European GSR calibration** — analytic bond options and caplets, multi-factor
  physically settled European swaptions, and bounded regularized g-bucket
  calibration with fit, numerical-error and rank diagnostics are available
  through dal-public, Python and Excel. See [GSR](docs/models/gaussian-short-rate.md).
- **Multi-factor Gaussian short rates** — named factors with dated g/H matrices,
  PSD correlations, exact Gaussian event transitions and conditional discounting,
  factor-qualified AAD risks, and archives are available through dal-public,
  Python, and Excel. One-factor factories and risk labels remain compatible.
  See [GSR](docs/models/gaussian-short-rate.md).

## 2026-10-01

- **Pseudo-random stream positioning** — `Random_::SkipNormalTo` positions
  normal paths independently of antithetic uniform paths. Ordinary IRN and
  MRG32 Monte Carlo batches reproduce the sequential stream; multi-batch
  estimates and risks can therefore change. `SkipTo` reconstructs odd and even
  uniform offsets on reused generators, and pseudo-random clones preserve the
  current state and precision. See [sampling](docs/methodology/monte-carlo/sampling.md).

## 2026-09-30

- **Composable local volatility** — serializable spot/time local-vol surfaces
  and equity components now run inside the Hybrid model with deterministic
  or stochastic GSR domestic rates, shared factor correlation, internal
  time stepping, and AAD grid risks. Dupire now calibrates surfaces only;
  its standalone model and C++, Python, and Excel construction APIs are removed.
  See [local volatility in hybrid models](docs/models/local-volatility.md).

## 2026-09-29

- **Gaussian Short Rate model naming** — the one-factor rate model and its
  curve and volatility data are now named GSR across C++, Python, Excel, and
  serialized type identifiers. Existing code using VHW names must use the GSR
  names; archives with VHW type identifiers require migration before loading. See
  [Gaussian Short Rate model](docs/models/gaussian-short-rate.md).
- **GSR benchmark comparison** — the standard swap is priced through DAL,
  QuantLib, and rateslib with reused and fresh cashflows. The GSR European
  swaption retains both QuantLib Sobol Monte Carlo and Gaussian1d integration
  comparisons. Independent curve and Gaussian option oracles check results. See the
  [comparison benchmark](dal-python/benchmarks/README.md#gsr-swap-and-swaption).

## 2026-09-28

- **One-factor Vasicek–Hull–White interest-rate Monte Carlo** — dated OIS and
  optional projection snapshots, piecewise `g/H`, exact event-grid conditional
  bond and discount calculations, and curve/volatility AAD risks are available
  through C++, Python, and Excel. Script `FIX` accepts rate indices, and the
  existing LSM engine now discounts each stochastic-rate path for Bermudan
  bond options and cash-settled swaptions. See
  [Gaussian Short Rate model](docs/models/gaussian-short-rate.md).

## 2026-09-27

- **Hybrid Monte Carlo accepts deterministic rate term structures** — a
  serializable logDF rate component drives multi-asset equity carry and the
  domestic numeraire, with node-level AAD risk, dated-curve snapshot factories,
  and C++, Python, and Excel interfaces. See [hybrid model](docs/models/hybrid-model.md).
- **Fuzzy AAD supports vector mutation inside `IF`** — tree and compiled
  script valuation now blend branch writes and `APPEND` results entry by entry,
  padding the shorter branch with zeros. See [script engine](docs/methodology/script_engine.md).
- **Multi-state Monte Carlo exercise policies** — script products can select
  up to three named equity outputs or scalar script variables for Bermudan
  continuation regression. Standardized cross-term bases, pivoted QR, held-out
  degree selection, frozen hard pricing, and fuzzy AAD work across C++, Python,
  and Excel; the product archive now preserves selected states in v3. See
  [LSM](docs/methodology/monte-carlo/lsm.md).
- **Named multi-asset scripts and deterministic-rate LSM** — correlated BS and
  hybrid models now value separate `FIX(EQ[...])` observations through public
  C++, Python, and Excel interfaces. Multi-asset `SPOT()` requires an explicit
  default index, which selects the single LSM regressor. LSM accepts models
  declaring a deterministic numeraire and uses model-declared parameter bounds
  for retrained-policy bumps. See [hybrid model](docs/models/hybrid-model.md)
  and [LSM](docs/methodology/monte-carlo/lsm.md).
- **Core Monte Carlo composes named factors in a hybrid model** — typed,
  serializable BS equity and deterministic-rate components share a named
  correlation provider and one numeraire; factor-aware Brownian bridging
  now supports multiple factors. Script and LSM multi-index integration
  remains a later stage. See [hybrid model](docs/models/hybrid-model.md).
- **Core Monte Carlo supports correlated equity Black-Scholes paths** — a
  serializable multi-asset model with named sample outputs, ordered factors,
  deterministic domestic numeraire, and AAD spot/vol/div/rate risks. Multi-factor
  Brownian bridge support was added in the subsequent hybrid-model stage;
  script/public multi-index valuation is not yet wired. See
  [correlated equity Black-Scholes](docs/models/correlated-bs.md).

## 2026-09-26

- **LSMC training is fused and parallel** — the backward phase takes one
  branch-free sweep per event and one sum-of-squares and one moment pass per
  regression, over fixed 8192-path chunks shared by idle pool workers. Training
  rows are no longer zero-filled on the calling thread. The weekly Bermudan put
  with 100k training and 100k pricing paths values in about 56-65 ms instead
  of 170-185 ms. Results stay independent of the thread count; regression sums
  over more than 8192 training paths now combine per chunk, so fitted
  coefficients can differ from earlier releases in the last bits (hard-mode
  PVs and exercise rates were unchanged on every configuration checked). See
  [LSM](docs/methodology/monte-carlo/lsm.md#c-example-and-path-counts).
- **Script construction skips regex compilation for identifier macros** —
  macro and `PeriodBegin`/`PeriodEnd` substitution with identifier names uses a
  case-insensitive literal replace, which cuts preprocessing of a weekly
  three-year schedule from about 450 us to 40 us with byte-identical output.
- **Day counts and dates are corrected at their edges** — `BOND`/`30_360` is
  now the 30/360 Bond Basis (ISDA 30/360), so accruals from or to the 31st
  change (for example 31 March to 30 June is 90 days, not 89). The new
  `THIRTY_360_US` basis, which now owns the `30_360_US` name, adds the 30/360
  US end-of-February rules. Annual `ACT_365L` periods no longer hang and use
  366 only when a 29 February falls in the period, and reversed `ACT_ACT`
  periods return the negated forward value. The bases match QuantLib's
  `Thirty360` BondBasis and USA conventions and `ActualActual` ISDA, and
  OpenGamma Strata's Act/365L. `Date_` construction and `AddDays`/`++`/`--`
  now throw outside 1970-01-01 to 2149-06-05 instead of returning invalid or
  wrapped dates, and `Date::Maximum()` is 2149-06-05. `String::FromDouble` and
  `Cell::ToString` use the shortest round-trip form (`1.5e-07`, not
  `0.000000`). See
  [dates and day counts](docs/methodology/dates.md#schedules-and-day-counts).
- **Date differences are inlined** — `Date::ToExcel` and `Date_` subtraction
  are now header-inline. In `ycinstrument_perf`, `curve_calibration_perf`,
  and `xccy_perf`, instrument pricing and discount-factor queries run about
  20-35% faster and curve calibrations about 5-30% faster.
- **Script adds numeric vectors and bounded loops** — mutable path-local vectors
  support indexed entries, `APPEND`, and reductions; product tables can define
  immutable numeric vectors. `FOR(index, start, end) ... END` expands bounded,
  half-open ranges during parsing. Tree and compiled valuation support double
  and AAD execution, historical replay, and LSMC. See
  [vectors and bounded loops](docs/methodology/script_engine.md#vectors-and-bounded-loops).

## 2026-09-25

- **LSMC exposes policy-sensitive AAD model risks** — the opt-in
  `RetrainedBump` mode adds a common-path policy-retraining secant to the
  frozen-policy adjoint for model parameters and script constants while preserving
  the default. See [early-exercise AAD](docs/methodology/script_engine.md#early-exercise-aad).
- **LSMC adds conditional randomized-QMC error estimates** — opt-in,
  independently digitally shifted Sobol pricing replicates use configurable
  seeds and report a standard error across replicate means. Deterministic
  Sobol remains the default. See
  [early-exercise valuation](docs/methodology/script_engine.md#early-exercise-valuation-lsmc).
- **LSMC gains an opt-in held-out degree selector and rank-revealing fallback** —
  `lsmc_validation_paths` selects a separate Sobol block for bounded degree
  selection before final pricing. Ill-conditioned moment fits use pivoted QR
  and retain the supported polynomial degree where possible. Diagnostics report
  the solver, effective rank, fallback reason, and validation loss. See
  [early-exercise valuation](docs/methodology/script_engine.md#early-exercise-valuation-lsmc).
- **Python binary releases add CPython 3.14 and macOS** — `dal-python` now
  supports CPython 3.9-3.14 (`Requires-Python: >=3.9,<3.15`) and publishes
  24 CPython-specific wheels across Linux x86-64, Windows AMD64, macOS Intel,
  and macOS Apple Silicon. See `dal-python/README.md`.

## 2026-09-23


- **LSMC trains and prices on disjoint path blocks** — hard and fuzzy/AAD
  valuation fit on the first M Sobol paths and value the frozen policy on the
  next N. `lsmc_training_paths` configures M independently of the pricing
  count N and defaults to N. Hard pricing reuses buffers per active batch after
  releasing training storage. A dedicated liveness visitor removes irrelevant script statements;
  continuation cashflows now follow the selected payoff receiver. Regression
  uses shared polynomial moments and checks rank before regularization. See
  [early-exercise valuation](docs/methodology/script_engine.md#early-exercise-valuation-lsmc)
  for the QMC, state-basis, and frozen-policy Greek limitations.

## 2026-09-20

- **Early-exercise (Bermudan/American) valuation is live end to end** — the
  `EXERCISE` statement reserved on 2026-09-19 now values: products divert to
  the LSMC driver (`dal-cpp/dal/script/lsmc.cpp`) in both tree-walk and
  compiled execution, with hard-decision double valuation (forward storage,
  backward induction with z-normalized monomial regression, explicit ridge,
  and degenerate guards, then frozen-policy valuation from the recorded
  paths)
  and fuzzy AAD valuation (recursive blend over frozen coefficients; the
  adjoint is the exact frozen-policy gradient, with the envelope remainder
  quantified in bump tests). Same-seed PV, coefficients, exercise rates, and
  AAD risks are bitwise invariant across thread counts. Exercise products
  accept only `rsg = "sobol"` (`UnsupportedRsgForExercise`). A simulation
  diagnostic joins the two existing entry points on all three ends:
  C++ `ExplainScriptSimulation`, Python `ScriptSimulation_Explain`, and Excel
  `SCRIPTSIMULATION.EXPLAIN`, all emitting the `dal.script-simulation/1`
  schema with per-exercise-event regression coefficients and exercise rates.
  Python gains the keyword-only `lsmc_basis_degree` setting; Excel gains the
  `MONTECARLOSETTINGS.NEW` `lsmc_basis_degree` key. Runnable examples:
  [`american_put_mc`](dal-cpp/examples/methods/american_put_mc/) and
  `dal-python/examples/013.exercise_bermudan.py`. See
  [early-exercise valuation](docs/methodology/script_engine.md#early-exercise-valuation-lsmc)
  and the
  [simulation diagnostic](docs/methodology/script_engine.md#product-archive-and-diagnostics).
- **Script: LSMC exercise correctness fixes** — the continuation regression and
  the exercise decision (hard and fuzzy) now use in-the-money paths only
  ($h_k > 0$), so a regression undershoot can no longer "exercise" worthless
  options; `num_cond_true_paths` in the simulation diagnostic accordingly
  reports the ITM condition-true count. The `;eps`/`:eps` smoothing suffix
  rejects non-positive widths at parse time (`InvalidSmoothing`), and the
  probe path behind the backward discount ratios is validated like every
  worker path. The Bermudan PDE test oracle's s=0 boundary anchors at the
  next exercise date (zero measured delta on the suite benchmarks).
- **Script: reuse recorded LSMC paths instead of replaying simulation** — the
  double driver's frozen-policy pass no longer regenerates paths: Phase A
  closes each path's rows with the terminal payoff value, and Phase C values
  the policy from storage (exercise-date numeraires come from the probe grid
  the backward induction already trusts). Black-Scholes products generate the
  forward pass through the fused checked-path fast path shared with the plain
  driver. PVs, exercise rates, diagnostics, and thread-count invariance are
  bitwise unchanged; the fuzzy/AAD driver still regenerates on tape.
- **Curve calibration hardening** — every calibration driver now rejects a
  finite-but-wrong solver effective inverse: the joint driver's
  J/T x eff ~ I mapping guard is shared, and single-curve, staged XCCY basis,
  and joint XCCY results publish an empty inverse
  (`not_available_for_mapping`, or `QUOTE_RISK_EFFECTIVE_INVERSE_UNAVAILABLE`
  downstream) instead of silent garbage DV01s. The staged XCCY basis driver
  enforces the same post-solve convergence bar as its siblings
  (`ConvergenceError_` above ten times tolerance), and the joint batch node
  sweep answers an unknown component key with
  `CURVE_COMPONENT_UNAVAILABLE` instead of throwing `std::out_of_range`
  out of the batch. Quote-risk aggregation converts a non-finite running
  gradient to a `QUOTE_RISK_NON_FINITE_GRADIENT` provenance failure rather
  than throwing mid-batch.
- **Script settings validation single-sourced in dal-cpp** — the smoothing and
  LSMC basis-degree field checks (`ValidateSmoothing`,
  `ValidateLsmcBasisDegree`) join `ValidateRNG` as shared dal-cpp validators
  called from the Python and Excel bindings, the bindings' deliberately
  case-sensitive `today_fixing` parse moves to
  `Script::TryParseTodayFixingPolicy` (the Machinist enum parse stays
  case-insensitive), and the `smooth` / `lsmc_basis_degree` defaults are
  exported constants; error tokens and messages are unchanged on every layer.
  Both diagnostic schemas now emit the same six-field simulation echo:
  `dal.script-valuation/1` gains `lsmc_basis_degree`.
- **Python test coverage for early exercise and examples** — the bindings now
  value an `EXERCISE` product in-tree: a two-date Bermudan put pins the
  European/Bermudan ordering against the Black oracle and checks the fuzzy-AAD
  `d_spot` against a central finite difference in both engines, the simulation
  diagnostic's `num_cond_true_paths` is pinned to the exact Sobol counts
  (1926/1891 on the ATM put), and the numbered examples 010-013 run as
  subprocess smoke tests (`013` accepts `DAL_EXAMPLE_NPATHS` to shrink its
  path count, default unchanged). The single-curve benchmark fixture is
  repaired to the canonical well-posed shape (knot anchored at today, one more
  knot than instruments) so its provenance clears the calibration driver's
  effective-inverse guard.
- **C++ examples run in CI as CTest smoke tests; Excel suite values an
  EXERCISE product** — 22 self-contained `dal-cpp/examples/` binaries are
  registered under the `examples` CTest label and exercised at runtime on the
  gcc-14/AADet build leg (`european_mc` sits behind the off-CI
  `examples_slow` label), closing the compile-only gap behind commit
  05cd72c0's runtime abort; the `quote_risk` example's rank-deficient
  calibration fixture is repaired to the canonical anchored-knot shape so it
  joins the label. The Excel tests value a two-date Bermudan put against its
  European leg (European ≤ Bermudan PV) and pin the fuzzy-AAD result table's
  finite `d_spot`/`d_vol`/`d_rate`/`d_div` keys.
- **Review sweep: diagnostic cost, dead metadata, and benchmark hygiene** — the
  simulation diagnostic no longer burns a Monte Carlo run for products without
  `EXERCISE` (the LSMC driver is the only source of exercise statistics, so the
  discarded double simulation is skipped; the JSON contract is byte-identical).
  `NodeExercise_` drops its never-written discrete metadata and the debugger's
  unreachable discrete branch, model `Allocate` parses each distinct observed
  index once per timeline instead of once per sample date, and the LSMC
  recording seam is shared between the tree-walk and compiled engines through
  one set of sink kernels per mode (numerics bitwise unchanged). The Python
  comparison suite single-sources its valuation-date/day-count constants,
  labels third-party `prepared_pv` rows "passive (no prepared API)", and
  carries each backend's solver tolerances on calibration rows.

## 2026-09-19

- **BREAKING: `EXERCISE` is a reserved script keyword** — the statement grammar
  gains `EXERCISE <value> [IF <condition>]` for early-exercise (Bermudan,
  American) products, parsed and validated end to end: one top-level statement
  per event (`DuplicateExercise`, `UnsupportedExerciseNesting`), a dedicated
  dangling-IF error (`InvalidExerciseCondition`), exercise dates strictly after
  the evaluation date (`UnsupportedExerciseDate`), and sobol-only replay
  (`UnsupportedRsgForExercise`), all with input row/line context. Scripts and
  archived products that used `exercise` as a variable, macro, or
  constant-variable name now fail to parse with a `ReservedIdentifier` error
  carrying the source location and a rename hint; products that do not use the
  reserved word are unaffected. EXERCISE valuation (LSMC driver) is not enabled
  yet: evaluation reports `UnsupportedExecutionMode` until it lands. (The
  driver landed the next day; see the 2026-09-20 early-exercise entry.) See
  [the script engine grammar](docs/methodology/script_engine.md#reserved-keywords-and-variables).

- **Script settings gain `lsmcBasisDegree_`** — `MonteCarloSettings_` carries
  the LSMC regression basis degree (default 3), validated by
  `ValidateSimulationSettings` as an integer between 1 and 8
  (`InvalidSetting: InvalidLsmcBasisDegree`). The Python and Excel projections
  of the field land with the EXERCISE valuation driver.

- **BREAKING: model bindings removed; FIX is managed by index name** — deleted
  `ScriptValuationSettings_::modelBindings_` and `Dal::ModelIndexBinding_` along
  with the `UnknownModelAsset`/`DuplicateModelBinding`/`ConflictingModelBinding`/
  `MissingModelBinding`/`AmbiguousModelBinding` errors. Every model-sourced
  `FIX` now binds the model's `spot` output to the script's own future FIX
  index; several distinct future indices fail with `MultipleModelIndices`.
  The Python `model_bindings` settings argument is removed (passing it raises
  `TypeError`), and Excel `SCRIPTVALUATIONSETTINGS.NEW` loses its third
  argument, becoming `name, [settings], [fixings]`. Explain diagnostics keep
  the `model_bindings` field as the effective model index. See
  [the script model index](docs/methodology/script_engine.md#the-script-model-index-and-legacy-spot).

## 2026-09-15

- **Excel FIX settings and diagnostics** — added immutable product, valuation,
  and simulation settings handles, `PRODUCT.NEWWITHSETTINGS`, and
  `MONTECARLO.VALUEWITHSETTINGS` for explicit dates, today policy, model
  bindings, snapshots, and compiled/AAD execution. Strict two-column ranges
  retain row/column errors; `MARKETFIXINGSNAPSHOT.NEW(,,)` creates an
  authoritative empty snapshot. `PRODUCT.DESCRIBE` and `SCRIPTVALUATION.EXPLAIN`
  return complete native JSON in text-column chunks. Existing product and
  seven-input Value formulas keep their signatures and two-column PV/risk
  output. See the [Excel FIX guide](docs/excel/script-settings.md).

- **Python FIX settings and diagnostics** — added keyword-only product settings,
  `MonteCarlo_ValueWithSettings`, and three native settings classes with validated
  properties and copy/deepcopy support. Explicit dates, exact today policies,
  model-binding dictionaries and immutable snapshots feed common C++ preparation.
  High-level `Product_Describe` / `ScriptValuation_Explain` return dictionaries;
  low-level bindings return the corresponding JSON strings. Explain performs
  independent default price preparation without workers or a subsequent Value
  cache. Valid legacy product and three-to-eight-argument valuation calls remain
  compatible. **Input validation:** both Python valuation entries require an
  integer path count in `1..2147483647`, excluding bool/enums, and finite positive
  smoothing; invalid inputs retain field/constraint errors. See the
  [Python FIX reference](dal-python/README.md#historical-and-future-fix).

- **Public C++ script settings and diagnostics** — exposed named FIX valuation
  with typed contract/valuation/simulation settings, explicit dates and immutable
  snapshots, while preserving valid product-three and valuation-three-to-eight
  argument calls. Both valuation overloads use fresh common preparation;
  `smooth` must be finite and strictly positive. Archive v2 preserves original
  contract text and optional default-index identity, retains the v1 reader, and
  excludes runtime market state. Describe /2 inspects syntax without history,
  model, or valuation-date access; Explain /1 performs default price preparation
  without workers or a cache for subsequent Value. Legacy debug /1 rejects FIX
  and nonempty defaults with a Describe migration hint. Rebuild consumers and
  bindings against matching core/public libraries; old binaries are not promised
  v2 compatibility. Python and Excel project these settings and diagnostics as
  described in the two binding entries above. See the
  [public settings](docs/methodology/script_engine.md#public-c-settings) and
  [archive/diagnostic contracts](docs/methodology/script_engine.md#product-archive-and-diagnostics).

- **Script compiled observations** — added named compiled double and fuzzy AAD
  valuation using the same sealed observation plan as tree execution. Hard
  historical bytecode preserves typed parameter-dependent state and discards
  settled payments; future optimization retains live parameters and fractional
  fuzzy weights. Exact and fuzzy model-aware preparation retain future branches
  and valid tiny-divisor arithmetic without tolerance-domain processing;
  literal/history constant arithmetic can still fold. Preparation
  fixes execution mode and smoothing, prefetches history before optimization,
  and builds requested bytecode before workers start.
  Named valuation settings remain core-only; public C++ facade, Python, Excel,
  archive, and JSON debug projections are not extended. See the
  [compiled evaluation contract](docs/methodology/script_engine.md#tree-walk-and-compiled-evaluation).

## 2026-09-14

- **Script historical AAD state** — added model-aware prepared AAD tree
  valuation that preserves script-parameter risk through historical fixing
  expressions. Each worker recording rebuilds a typed historical seed from
  sealed doubles, with hard historical decisions and fuzzy future conditions.
  Fresh path-local payoff roots preserve accumulated risk for direct seed and
  constant payoffs; batch contributions are normalized once by total paths.
  At introduction, named compiled and prepared AAD compiled valuation remain
  unsupported, as do named valuation settings in the public C++ facade,
  Python, and Excel.
  See the [AAD tree contract](docs/methodology/script_engine.md#core-aadtree-fixing-valuation).

- **Script core FIX valuation** — added model-aware double/tree valuation with
  an explicit `spot` to one ordinary EQ binding in Black-Scholes or Dupire.
  Fixings are retained across events, payments use their own numeraires, and
  sealed historical values seed past state without adding settled payments.
  Today-only zero-dimensional paths and wholly expired zero returns are
  supported. At introduction, named AAD, compiled, fuzzy, and
  public-facade/Python/Excel valuation remain unavailable.
  **Compatibility:** unbound historical
  `SPOT()` now raises `UnboundHistoricalSpot` instead of using the placeholder
  value 30; model-aware preparation accepts an explicit default index, shared
  by matching SPOT/FIX requests. Legacy AAD rejects nonexpired products with
  past events because historical AAD state reconstruction is unavailable.
  Future-only legacy SPOT modes and defaults are preserved. See the
  [core valuation contract](docs/methodology/script_engine.md#core-doubletree-fixing-valuation).

## 2026-09-13

- **Script historical preparation** — added core `PrepareScript` with a
  captured evaluation date, exact-midnight observation keys, and deduplicated
  EQ/FX history resolved through virtual index fixings into immutable values.
  Explicit snapshots are authoritative; sequential global capture is not
  atomic and does not support concurrent fixing writes. Today defaults to
  model, with an explicit historical policy. At introduction, prepared
  simulation supported only the wholly expired zero path; nonexpired execution
  raised `UnsupportedExecutionMode`. The public C++ facade, Python, and Excel
  valuation entries rejected FIX. **Compatibility:** event partitioning
  now occurs at preparation rather than core parsing. Public debug wrappers
  explicitly partition fresh copies at one captured date, preserving JSON/tree
  phases and live-only legacy text. See the
  [preparation contract](docs/methodology/script_engine.md#historical-fixing-preparation).

- **Fixing-history C++ identities** — renamed the map wrapper in
  `dal-cpp/dal/indice/fixings.hpp` from `Dal::FixHistory_` to
  `Dal::IndexFixHistory_`, removing a conflicting definition that could cause
  cross-translation-unit destructor corruption. **Breaking source/ABI change
  for direct core C++ consumers:** migrate map-wrapper type names and nested
  `vals_t` references to `IndexFixHistory_`, including explicitly typed results
  of `FixHistory::Empty()`; callers using `auto` for that result need no source
  edit. The vector aggregate `Dal::FixHistory_` in
  `dal-cpp/dal/storage/globals.hpp` retains its name and layout; there is no
  compatibility alias for the map wrapper. Cleanly rebuild DAL and all
  dependent C++ objects and binaries, including bindings and executables.
  Do not mix objects built against the old conflicting definitions with
  repaired objects. Lookup behavior, public-facade/Python/Excel signatures,
  and serialized fixing records are unchanged. See the
  [current container contract](docs/methodology/index_parsing.md#fixing-history-containers).

## 2026-09-12

- **Script FIX syntax** — added parsing for unquoted `FIX(index[,date])`,
  preserving complete EQ/FX names, delivery suffixes, and source context through
  macro and schedule expansion. **Breaking:** `FIX` is reserved; existing
  variables or definitions with that name must be renamed. At introduction,
  named execution raised `PreparationRequired` and no fixing-preparation API
  was available. See the [syntax and execution limit](docs/methodology/script_engine.md#named-fixing-syntax).

- **Prepared rate-trade pricing** — C++ and Python can retain immutable IRS/OIS/basis
  coupon geometry across PV and AAD node-risk calls while evaluating current
  markets and fixings on every call. Third-party performance comparisons include
  prepared, market-update and cold-construction PV cases. See the
  [prepared pricing contract](docs/yield-curves/node-risk.md#repeated-pricing-with-prepared-trades).

## 2026-09-11

- **Joint quote-risk base graphs and eligibility** — joint risk follows actual
  consumed base paths, including unregistered XCCY forecast curves, with
  historical native coordinates preserved. Necessary nodes must be exact
  builtin curve types. This intentionally makes opaque unit-discount leaves
  and builtin subclasses ineligible even when their previous numerical results
  were correct; standalone node risk and v1 quote-risk semantics are unchanged.
  See the [graph contract](docs/yield-curves/joint-quote-risk.md#aggregation-and-failures).

## 2026-09-08

- **Generic joint quote-space DV01** — exact same-currency joint calibration can
  retain a full coupled effective inverse and expose immutable v2 quote-risk
  provenance through C++, Python, and Excel. Explicit inverse requests define
  a fixed initial-Jacobian subspace for underdetermined systems; default solves
  and existing v1 domains retain their behavior. See the
  [mapping and units contract](docs/yield-curves/joint-quote-risk.md).

## Existing methodology and capabilities

These are documented today and represent the current documented surface; they are listed
here as the baseline rather than dated releases:

- **Automatic Adjoint Differentiation (AAD)** — built-in native reverse-mode AD
  for risk sensitivities. See the [AAD chapter](docs/methodology/aad/README.md).
- **Yield Curve Construction** — discount-factor / forward-rate parameterised curves
  calibrated to market instruments. See `docs/yield-curves/construction.md`.
- **Underdetermined Search** — constrained least-change solver for over-parameterised
  nonlinear calibration. See `docs/methodology/underdetermined_search.md`.
- **Cross-Currency Pricing and Calibration** — fixed, resettable, and mark-to-market
  swap pricing with immutable timestamped rate/FX fixing snapshots, staged basis
  fitting, simultaneous domestic/foreign/basis calibration, and named joint
  parameter/residual ranges. See `docs/ccy-curves/pricing-calibration.md`.
- **Interpolation** — linear, log-linear, cubic-spline, and mixed 1D interpolators plus
  bilinear 2D interpolation. See `docs/methodology/interpolation.md`.
- **Log-Discount Curve** — node log-discount-factor parameterisation with `LogDfScheme_`
  interpolation schemes and scalar-generic passive/AAD evaluation. See
  `docs/yield-curves/log-discount.md`.
- **Yield-Curve Jacobian and Inverse-Jacobian Risk** — AAD forward Jacobians for every
  implemented curve representation subject to the normal eligibility gates, plus the
  inverse-Jacobian IR-risk transform and its `effJacobianInverse_` unit convention. See
  `docs/yield-curves/jacobian-risk.md`.
- **Script Engine** — events-table to AST pipeline, visitor passes (domain analysis,
  constant-condition folding), and the fuzzy evaluator for pathwise AAD through
  discontinuous payoffs. See `docs/methodology/script_engine.md`.

## 2026-09

- `curve`: Added production quote-space portfolio DV01 for exact single-curve,
  simultaneous XCCY, and staged XCCY basis calibrations. Immutable provenance
  publishes ordered axes and SHA-256 state fingerprints; aggregation produces
  price-per-decimal sensitivities and DV01 by actual PV currency without quote
  bumps, FX conversion, or recalibration. C++, Python, and Excel expose the same
  supported domains, units, and explicit unavailable/failure states. Independent
  full-recalibration oracles gate every quote for 5/10/16-width ANALYTIC and
  BUMPED fixtures, and `rate_risk_perf` gates single, joint-XCCY, and staged-basis
  steady-state aggregation. See `docs/public-api.md` and
  `docs/yield-curves/jacobian-risk.md`.

## 2026-08

- `curve`: XCCY node-risk failure token corrected for unresolvable markets: when the
  cross-currency market cannot be resolved (no `xccyMarket_`, or a block the config cannot
  route), `RateTradeNodeSensitivities` now reports the passive-pricing failure as
  `TRADE_VALIDATION_FAILED` instead of `TRADE_DOES_NOT_DEPEND_ON_COMPONENT`. Expired XCCY
  trades are unaffected (they keep the dependency token). The `rate_risk_perf` benchmark
  gains the contract-8 XCCY case (24 XCCY x 5 consumed components).

- `curve`: batch and portfolio-aggregation node-risk APIs close out the seven-family AAD node
  risk feature. `RateTradeNodeSensitivitiesBatch(trades, market, componentKeys)` sweeps the
  Cartesian product of a trade list and one shared component key list serially and
  deterministically, returning exactly the single-trade result shape per (trade, component) cell
  with per-entry failure isolation and nothing thrown; passive pricing is hoisted to one passive
  PV per trade and classification/preparation to one per curve. `AggregateRatePortfolioNodeRisk`
  sums the successful entries into one dense `Report_` per component (node count and order from
  `BuildCurveParameterLayout`, header rows from `DescribeCurveFreeParameters`), groups PV totals
  by each trade's actual PV currency under the `UnconvertedByActualPvCcy` policy (no FX
  conversion), and carries failures and currencies in a parallel meta table. The Python bindings
  expose both keyword-only with read-only results and one GIL release per batch; the Excel add-in
  gains the rate trade/market builders and long-form spills
  (`trade, component, reason, pv, node, value`, plus currency on aggregate rows). A
  `rate_risk_perf` benchmark joins the paired regression-gate subset.

- `curve`: `RateTradeNodeSensitivities` success domain widened to XCCY trades (any consumed curve
  registered under a component key — the collateral/tenor-selected domestic/foreign discount and
  forecast curves plus the basis curve), completing the seven-family P0 success domain. XCCY
  addressing locates block slots by pointer identity against `curveComponents_`; the active stage
  rebuilds every consumed curve as `AAD::Number_` and registers only the addressed component's
  parameters (the FX spot stays a constant, so XCCY node risk ships rate axes only). A market-aware
  `BuildRateCashflowPlan(trade, market)` overload emits the XCCY dependency keys, and `PriceXccy`
  now carries the fixing accounting so a missing fixing returns `TRADE_VALIDATION_FAILED`. The
  six-token failure set and its priority are unchanged.

- `curve`: `RateTradeNodeSensitivities` success domain widened to basis swap trades (any of the three
  dependencies: spread forecast, reference forecast, or discount), on top of Deposit/FRA/Future/OIS/IRS;
  the generalized multi-component stage prices them unchanged, holding the two non-target dependencies
  as passive `double` curves. XCCY remains gated by `TRADE_FAMILY_NOT_AAD_ENABLED`; the six-token
  failure set and its priority are unchanged.

- `curve`: `RateTradeNodeSensitivities` success domain widened to OIS and IRS trades (either
  dependency, forecast or discount), on top of Deposit/FRA/Future; the stage-1 generalized
  multi-component machinery prices them unchanged. OIS overnight compounding runs on the
  active tape only through the forecast curve's parameters. Basis/XCCY remain gated by
  `TRADE_FAMILY_NOT_AAD_ENABLED`; the six-token failure set and its priority are unchanged.

- `curve`: `RateTradeNodeSensitivities` success domain widened from Deposit-only to FRA and
  Future trades (per requested dependency: FRA forecast/discount, Future forecast), via a
  multi-component AAD stage that registers only the target component's parameters and holds
  every other dependency as a passive `double` curve. OIS/IRS/Basis/XCCY remain gated by
  `TRADE_FAMILY_NOT_AAD_ENABLED`; the six-token failure set and its priority are unchanged.

- `script`: Added two script-product debug dumps alongside the legacy
  s-expression one: `DebugScriptProductJson` / `Product_DebugJson` emit a
  versioned JSON AST (schema `dal.script-product/1`) for machine consumers
  such as web front ends, and `DebugScriptProductTree` / `Product_DebugTree`
  render a width-aware Unicode (or ASCII) tree for humans. Both include past
  events and resolved variable/constant tables. See
  `docs/methodology/script_engine.md` § Product Debug Outputs.

- `script`: Added runnable demos for the tree debug dump:
  [`script_tree`](dal-cpp/examples/products/script_tree/) (C++, via `ScriptProduct_::DebugTree`) and
  `dal-python/examples/008.script_tree.py` (via `Product_DebugTree`). Each
  renders a UOC script product at the default and a narrow width -- showing
  inline statements expanding into box-drawing branches -- plus the ASCII
  fallback for constrained consoles. See
  `docs/methodology/script_engine.md` § Product Debug Outputs.

- `web`: Removed `dal-web/` from this repository. The portfolio management web
  UI now lives at [wegamekinglc/dal-web](https://github.com/wegamekinglc/dal-web)
  and depends on the published `dal-python` PyPI package. The
  `web-calibration-performance` workflow and the web CI jobs were removed with it.

- `python`: Expanded the public `dal-python` compatibility contract to
  CPython 3.9-3.13 (`Requires-Python: >=3.9,<3.14`) and the complete Linux x86-64/Windows
  AMD64 release from eight to ten CPython-specific wheels. See
  `dal-python/README.md` and `docs/installation.md`.

- `matrix`: Hardened the BCG Krylov solver internals. The exact scaled-`alpha`
  limb arithmetic moved into shared helpers under
  `dal-cpp/dal/math/matrix/bcg_scaled_alpha.inc`, scaled-norm square sums now
  share a single reliability check with a slow exact fallback, and solver
  workspace construction is validated against boundary allocation sizes. JSON
  archive string validation (NUL and UTF-8 checks) is unified across raw and
  decoded strings, and the Excel joint-XCCY result getter validates attribute
  names through one view table instead of a per-branch if-chain. Public
  signatures and bindings are unchanged. See `docs/methodology/matrix.md`.

- `script`: The script parser now rejects extra `DCF` arguments. The parser
  previously skipped every token after the third `DCF` argument, so malformed
  calls passed validation; the argument list must now be consumed completely,
  and excess arguments throw `ScriptError_`. Correct usage is unaffected.

## 2026-07

- `curve`: Added immutable native rate-cashflow planning and pricing for
  `DEPOSIT`, `FRA`, `FUTURE`, `OIS`, `IRS`, `BASIS_SWAP`, and `XCCY`,
  including explicit historical rate/FX fixing demand, snapshot admission,
  passive and AAD valuation, and first-order node sensitivities. The same
  typed batch surface is additive in public C++ and Python. See
  `docs/public-api.md` and `docs/curve-lab.md` (moved to
  https://github.com/wegamekinglc/dal-web).

- `web`: Added the Curve Lab DAL-WEB workflow for visual seven-family
  authoring with latest-request-wins canonical quote application and
  server-authoritative Decimal/round-half-even display rendering, immutable
  asynchronous build/import/risk runs, native `Storable_` JSON and `Bag_`
  version persistence, dependency/fixing provenance, exact quote axes,
  PV/DV01/KRD results, and replayable sensitivity matrices. See
  `docs/curve-lab.md` (moved to https://github.com/wegamekinglc/dal-web) and
  `dal-web/README.md` (now at https://github.com/wegamekinglc/dal-web).

- `matrix`: Added exact scaled-`alpha` candidate combination for `Sparse::CGSolve`
  and `Sparse::BCGSolve`. When the standalone binary64 coefficient is unsafe, the
  stored quotient remains exact until each complete solution, residual, or BCG
  shadow-residual expression is rounded once; finite cancellation and subnormal
  candidates are accepted, while genuinely non-finite candidates still fail before
  the atomic commit. The existing `beta/betaPrev` direction-ratio path is unchanged,
  and solver-level FTZ validation is limited to the S3/S5 first-iteration cases.
  Public signatures and bindings are unchanged. See `docs/methodology/matrix.md`.

- `matrix`: Made `Sparse::CGSolve` and `Sparse::BCGSolve` scale-safe across the
  finite binary64 range. Norm and convergence classification no longer relies
  on overflowed or underflowed intermediates, and ambiguous signed dot products
  use exact accumulation. Candidate updates are committed only after callback
  validation; candidates that appear converged additionally require direct
  residual confirmation. Public signatures and bindings are unchanged; extreme
  finite systems that previously reported false convergence or avoidable
  breakdown now solve or fail closed. See `docs/methodology/matrix.md`.

- `curve`: Added staged XCCY sensitivity diagnostics across public C++, Python,
  and Excel. The additive options overload selects analytic or bumped
  Jacobians and independently controls the forward and effective-inverse
  matrices while preserving the one-argument defaults. Diagnostics retain the
  instrument and basis-knot axes plus explicit availability, tolerance, and
  scaling metadata; the effective inverse is `solver_scaled`, so raw decimal
  quote bumps map as `dx = E * dq / tolerance`. Public C++ and Excel also expose
  the retained joint XCCY effective inverse. See
  `docs/ccy-curves/pricing-calibration.md`,
  `docs/yield-curves/jacobian-risk.md`, and `docs/public-api.md`.

- `curve`: Made calibration settings dictionaries strict on the Python and Excel
  surfaces. `dal.calibrate_curve` raises `ValueError` on an unknown settings key,
  and the Excel single-curve, staged-XCCY, and joint-XCCY settings parsers throw
  via `RequireKnownSettingsKey`; both name the offending key and the accepted set.
  Unknown keys were previously ignored silently, so a misspelled key now fails
  loudly instead of calibrating with defaults. Correct usage is unaffected.

- `core`: Migrated owning factory returns from raw pointers to `std::unique_ptr`
  across the `dal-cpp` core headers: the interpolation factories
  (`Interp::NewLinear`/`NewLinear2`/`NewLogLinear`/`NewCubic`, `NewMixedLogDF`),
  the PDE coordinate-map, coefficient, and derivative-operator factories, the
  random generators (`Random_::Clone`, `PseudoRandom_::Branch`/`New`,
  `SequenceSet_::TakeAway`, `NewSobol`), the direct curve factories
  (`NewDiscountPWC`/`ZeroRate`/`PWLF`/`LogDF`, `YCComponent_::Clone`,
  `BuildCurveCalibrationWeights`), the sparse decompositions, the matrix-writer
  helpers, the index parsers, `Underdetermined::Function_::Gradient`,
  `ModelData_::MutantModel`, and `Environment_`/`Composite_` iteration and
  cloning. `Handle_` gained a converting constructor from `std::unique_ptr`.
  **Breaking** for direct consumers of the `dal-cpp` core headers — code holding
  raw results or calling `.reset()`/`.release()` must now take the `unique_ptr`;
  `dal-public`, Python, and Excel signatures are unchanged. The
  Machinist-generated `Archive::Reader_::Build()` interface keeps its raw return
  and migrates in a follow-up.
- `matrix`: Fixed the `Matrix_` move constructor to value-initialize `cols_` —
  a moved-from matrix previously carried an indeterminate column count (latent
  UB present since 2022) and now has defined zero dimensions.
- `model`: Fixed Black-Scholes clone construction to initialize its
  pre-allocation timeline state; cloning before `Allocate()` no longer copies
  indeterminate state. Public constructor and binding signatures are unchanged.

- `aad`: Fixed multi-result adjoint propagation on the native backend. Reverse
  sweeps now dispatch to the vector-adjoint path (`TapNode_::PropagateAll`)
  whenever `SetNumResultsForAAD(true, m)` is active; previously every sweep took
  the scalar `PropagateOne` path, so all $m$ result adjoints silently stayed
  zero. Consumed multi-mode adjoints are zeroed after propagation — the same
  discipline `PropagateOne` already applied to scalar adjoints — so repeated
  sweeps no longer re-propagate stale slots, and the multi-mode state
  (`Tape_::multi_`, `Tape_::numAdj_`) moved from process-global statics to
  per-tape members so tapes configured with different result arities no longer
  interfere. The `SetNumResultsForAAD` scope guard now restores the enclosing
  mode on destruction instead of forcing scalar defaults. The Adept, XAD, and
  CoDiPack backends are unaffected. See the [AAD chapter](docs/methodology/aad/README.md).

- `time`: Made `Date_` construction strict. The year must lie in [1900, 2199],
  the month in [1, 12], and the day within the actual length of the given month
  (leap years included). Invalid triples such as `Date_(2023, 2, 30)` previously
  normalized silently through serial-date arithmetic; they now throw
  `Exception_` via `REQUIRE`. **Breaking behavior change** visible identically
  through C++, the Python `dal.Date_` binding, and all date-taking Excel
  functions.

- `curve`: Added reset-aware cross-currency pricing and simultaneous domestic,
  foreign, and basis calibration. Fixed, resettable, and mark-to-market notional
  modes replace the prior boolean configuration; explicit rate/FX fixing identities
  and one immutable timestamped snapshot support already-started swaps; and the
  joint solver exposes named parameter/residual ranges plus analytic or bumped
  Jacobians. Public C++ and joint Python expose both retained joint matrices. Excel
  exposes the joint forward Jacobian and ranges, but has no worksheet getter for the
  effective inverse. **Breaking:** the two
  `CrossCurrencyConvention_` booleans `resettableNotional_` and
  `markToMarketNotional_` are replaced by the enum in
  `CrossCurrencySwapConfig_`. The legacy fixed-notional convenience constructor
  and builder remain compatible. See `docs/ccy-curves/pricing-calibration.md`,
  `docs/yield-curves/jacobian-risk.md`, and `docs/public-api.md`.

- `curve`: Added persistent continuously compounded `ZERO_RATE` curves. Future-node
  rates map to `logDF = -z * YearFrac(anchor,node)` and reuse all shared log-DF
  interpolation/extrapolation schemes; the anchor has no free zero-rate parameter.
  Single, staged, and joint calibration support ZERO_RATE with passive or active base
  layering and AAD analytical Jacobians in future-node zero-rate order. The additive
  `DiscountZeroRate_v1` archive preserves representation and bump coordinates, and direct
  factories are available in core C++, public C++, Python (`DiscountZeroRate_New`), and
  Excel (`DISCOUNTZERORATE.NEW`). See `docs/yield-curves/construction.md`,
  `docs/yield-curves/jacobian-risk.md`, and `docs/public-api.md`.

- `curve`: Unified passive and AAD curve construction across piecewise-constant forwards,
  piecewise-linear forwards, and log-discount curves. Linear and natural-cubic interpolation
  now separate passive geometry from typed ordinates, all log-DF schemes share one boundary
  and extrapolation implementation, and both single and joint calibration can use AAD-derived
  analytic Jacobians for every implemented representation. Joint declarations may mix methods
  and base-layer any implemented forward representation over an actively calibrated discount
  curve while preserving declaration-order solver columns. Newly analytic PWC/PWL
  `APPROXIMATE` solves can select a different tolerance-satisfying curve than the historical
  bumped path because the underdetermined solver stops at `fitTolerance_`; callers requiring
  historical curve-level reproduction must select `BUMPED`. At that point, `ZERO_RATE` was
  deliberately outside the unified factory; the later entry above adds it without changing
  the other representation contracts.
  See `docs/methodology/interpolation.md`, `docs/yield-curves/log-discount.md`, and
  `docs/yield-curves/jacobian-risk.md`.

- `numerics`: Corrected three output-affecting quantitative contracts: rate-aware
  Dupire now prices a discounted spot call and includes the strike in
  $(r-q)K C_K$; the exact underdetermined solver uses the quadratic model's
  $k=(c-b)/(a-2b+c)$ backtrack fraction; and Bachelier pricing/implied volatility
  now supports all real forward/strike pairs with a finite, nonnegative
  price-unit bracket and translation-invariant tolerances.
  See `docs/models/dupire.md`, `docs/methodology/underdetermined_search.md`,
  and `docs/models/black-scholes.md`.
- `runtime`: Made Monte Carlo reject non-positive path counts at the public boundary,
  made the DAL thread pool lazy and configurable with `DAL_NUM_THREADS`, and added
  size-safe batching with thread-local active AAD models and propagated task failures.
  Stopping the pool waits for work already claimed by a worker or caller and cancels
  work still queued. Native valuation now excludes concurrent evaluation-date mutation
  while allowing date getters to progress; the Python valuation and date bindings
  release the GIL around synchronized native work. Python `DoubleMatrix_` now supports
  rectangular nested-list construction and mutable indexing, enabling non-flat Dupire
  surfaces through Python and the web gateway.
- `build`: Added relocatable `DAL::cpp` / `DAL::public` CMake packages and an
  installed-consumer check, including exported MSVC runtime metadata and a helper for
  matching consumer targets; added `core-dev`, `full-dev`, and portable `distribution`
  profiles; moved the automated Linux install into `build/stage`; and made native-CPU
  tuning opt-in through `DAL_ENABLE_NATIVE_ARCH`.
- `web`: Added persistent single-curve, staged-XCCY, and joint-XCCY calibration
  APIs and the Curve Lab workbench. Versioned run and instrument records plus
  reconstructible curve rows preserve inputs, execution evidence, fit and matrix
  diagnostics, FX forwards, and the effective inverse without persisting native
  handles. Base curves are referenced by ID and recursively expanded on read;
  quote-bump previews are calculated per GET request from the persisted effective
  inverse and are not stored. Completed results survive a database-backed restart;
  orphaned running calibrations become failed on startup. See `dal-web/README.md`
  (now at https://github.com/wegamekinglc/dal-web).
- `web`: Defined the backend as native-only and added startup preflight checks that
  preserve and validate the locally installed `dal` package before Uvicorn starts.

- `curve`: Added opt-out controls for exact-calibration diagnostic matrix construction:
  `CurveCalibrationOptions_::computeEffJacobianInverse_`,
  `CurveCalibrationOptions_::computeForwardJacobian_`, and
  `JointMultiCurveCalibrationOptions_::computeJacobianAtSolution_`. Defaults preserve the existing
  diagnostics surface, while performance-sensitive callers can run solve-only calibrations. See
  `docs/yield-curves/construction.md` and `docs/yield-curves/jacobian-risk.md`.

- `pde`: Implemented the `Rollback_`-based PDE framework: coefficient factories and callable
  adapters, endpoint-exact concentrating coordinate maps, grid materialization, node-location
  derivative operators, and `ThetaScheme_` with explicit `Prepare`/decomposition reuse. The old
  mesher/`FD1D_` stack was removed, and `european_fd` plus `pde_perf` now use the new framework.
  See `docs/methodology/pde/framework.md`. Breaking for direct `dal-cpp` PDE internals only; no
  `dal-public`/Python/Excel surface changed.

- `script`: The compiled (flat-stream) evaluator is now at strict capability
  parity with the tree-walk evaluators while `MCSimulation` keeps tree-walk as
  the default (`compiled=false`) in both specializations (`<double>` and
  `<AAD::Number_>`; `dal-cpp/dal/script/simulation.hpp`): fuzzy smoothing
  (call-spread/butterfly
  kernels shared via `dal-cpp/dal/script/visitor/smoothing.hpp`, dt-blend `FuzzyIf`,
  per-condition `eps` overrides, `maxNestedIfs`), const variables (live `ConstVar`
  opcode preserving const-var greeks), past events, and `NodeCollect_` all produce
  the same numbers (tol 1e-8) through either path. `ScriptProduct_::Compile(fuzzy)`
  is now `const` and returns a `ScriptCompiled_` artifact; `MCSimulation` compiles
  internally when requested, and `compiled` is `std::optional<bool>` (unset =
  tree-walk / `false`).
  Exposed through `ValueByMonteCarlo` (`dal-public/src/value.hpp`) and the Python
  `MonteCarlo_Value` binding as a backward-compatible `compiled` keyword. **Breaking
  API behavior**: (1) `AND`/`OR` are now eager in ALL evaluators — both
  operands always evaluate; scripts must not rely on short-circuit (condition
  expressions in this grammar are side-effect-free, so parseable scripts are
  unaffected); (2) the
  compiled evaluator remains opt-in with the same numbers and ~20-25% faster
  runtime in the benchmarked path; (3) `Compile()` signature/semantics changed
  from mutating member streams to a const artifact factory. See
  `docs/methodology/script_engine.md`.

- `random`: Sobol normal draws default to the fast Acklam inverse-CDF path;
  precise-CDF Newton correction is explicitly opt-in through `precise=true,
  polish=true` on the core, public C++, Python, and Excel constructors. Fast-CDF
  Newton polish (`precise=false, polish=true`) remains separately opt-in, and
  Sobol clones preserve sequence state and both policy flags. Pseudo-random
  normal draws retain their precise default. See `docs/methodology/monte-carlo/sampling.md`.

## 2026-06

- `curve`: Added a yield-curve Jacobian example demonstrating AAD-vs-bump agreement and the
  inverse-Jacobian IR-risk transform; documented the corrected units of
  `CurveCalibrationDiagnostics_::effJacobianInverse_` as
  `d(params)·tolerance_ / d(decimal-rate perturbation)` (the underdetermined solver scales
  residuals by `1/tolerance_` before forming the pseudoinverse, so consumers must divide by
  `tolerance_` when transforming a sensitivity vector: `r = gᵀ · effJacobianInverse_ / tolerance_`).
  See `docs/yield-curves/jacobian-risk.md` and the example at
  [`yield_curve_jacobian`](dal-cpp/examples/curves/yield_curve_jacobian/). Non-breaking (new example + diagnostics-only test).
- `curve`: Exposed the calibration forward Jacobian on the public diagnostics struct as
  `CurveCalibrationDiagnostics_::jacobian_` (and the `CrossCurrencyCalibrationDiagnostics_` mirror,
  empty on the xccy path for now) — the unscaled analytic `d(modelRate)/d(logDF_free)` at the solved
  point, populated iff `jacobianMode_ = ANALYTIC && solveMode_ = EXACT` and eligible. The
  `yield_curve_jacobian` example now reads the AAD Jacobian from `result.diagnostics_.jacobian_`
  instead of the `TestOnly::AnalyticJacobianAt` helper, and a new test
  (`dal-cpp/tests/curve/test_forward_jacobian_diagnostics.cpp`) gates population and AAD-vs-bump
  agreement. Non-breaking (additive public field).
- `curve`: Added a joint multi-curve AAD analytic Jacobian for `CalibrateJointMultiCurve`
  (`dal-cpp/dal/curve/jointcalibration.cpp`). The `JointResidualFunction_::Gradient` override
  produces a backend-neutral dense Jacobian via a single-result reverse sweep over the joint
  stacked parameter vector, using three new tape primitives: `Tape::DiscountPWLF_<T_,B_>`
  (PWL-forward curve with templated base handle, `dal-cpp/dal/curve/ycpwlf.hpp`),
  `Tape::JointCurveBlock_<T_>` (multi-curve routing context, `dal-cpp/dal/curve/jointycctx.hpp`),
  and `Tape::JointRate_<T_>` (projection-capable rate base, `dal-cpp/dal/curve/jointrate.hpp`).
  Eligible for specs whose declarations are all `PIECEWISE_LINEAR_FWD` with vanilla instruments
  (`Deposit_`, `FRA_`, `Future_`, `Swap_` -- `OISSwap_` included) and `liborBasis_ == ACT_365F`;
  base-layered forward curves propagate OIS adjoints through a templated `Number_`-typed base
  handle. The `JointMultiCurveCalibrationOptions_` struct carries a `jacobianMode_` field defaulting
  to `ANALYTIC` (matching single-curve), and `JointMultiCurveCalibrationResult_` now carries
  `jacobianAtSolution_` (populated under `ANALYTIC && EXACT && eligible`). The shared
  `XCurveJacobian_` (`dal-cpp/dal/curve/curvejacobian.hpp`) serves both the single-curve and joint
  paths. All four AAD backends (native, Adept, XAD, CoDiPack) verified with 750/750 tests passing,
  including 4 new oracle tests at `dal-cpp/tests/curve/test_joint_analytic_jacobian.cpp`.
  See `docs/yield-curves/construction.md` and the [AAD chapter](docs/methodology/aad/README.md). Non-breaking (additive
  public surface; existing single-arg callers exercise the AAD path by default on eligible specs).

<!-- Add new qualifying changes below as dated sections, e.g. -->
<!-- ## 2026-06 -->
<!-- - `curve`: Added log-linear interpolation to the interpolation module (non-breaking). -->
