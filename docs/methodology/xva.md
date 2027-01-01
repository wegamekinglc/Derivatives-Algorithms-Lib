# Counterparty Credit Risk and xVA

DAL implements native counterparty exposure, bilateral variation margin,
incremental xVA, two-layer reverse-mode AAD sensitivities, Bermudan AMC
exposure, multi-currency GSR-FX simulation, and funding/capital adjustments
under `dal-cpp/dal/risk/xva/` (`namespace Dal::Xva`), with public facade entry
points in `<dal-public/src/xvavaluation.hpp>` and Python bindings in
`dal-python/src/bindings/xvaworkflows.cpp`.

## Streaming Chunk Architecture

Rather than materializing a full `paths x dates x legs` matrix in memory, the
xVA engine streams fixed-size path chunks through four stages:

```text
ScenarioIdentity_ + GsrPathEngine_ / MultiCcyPathEngine_
  -> per-chunk conditional trade revaluation (fixed, float, FRA, OIS, FX, XCCY, Bermudan AMC)
  -> NettingSetGrouping_ (signed MTM aggregation per netting set before positive part)
  -> AdvanceCollateralBalance (bilateral CSA recurrence, dual-clock MPOR, optional FX cash CSA)
  -> online EE / PFE / CVA / DVA aggregation and optional FVA / ColVA / MVA / KVA policies
```

- **Scenario provenance (`provenance.hpp`)**: `ScenarioIdentity_` hashes the
  valuation date, model/currency/factor mapping, simulation grid, RNG stream,
  and path batch range. `MergeTradeExposureChunks` and
  `AggregatePrecomputedExposures` reject mismatched scenario identities or
  reordered paths before netting.
- **Cube retention (`CubeRetentionPolicy_`)**: `OnlineOnly` (default) retains
  only summary exposure profiles and bounded Top-$K$ exact PFE heaps
  (`ExactQuantileTracker_`, bit-exact with full-sample linear quantiles at
  ~20× lower memory for 95% PFE); `NettingSetCube` and `TradeLevelCube` opt in
  to full pathwise storage for attribution or debugging.
- **SIMD & multi-threaded execution (`simdaccel.hpp`)**: path generation uses
  packed SIMD normal tiles (`TryFillNormalPacks` / `TryFillNormalPacks8`),
  unique-bond deduplication and single-pass dual-boundary (`PrePayment` +
  `PostPayment`) revaluation execute `exp` through compiled Forward-Only SIMD
  JIT (`EntryProfile_::FORWARD_BATCH`, AVX2 4-wide / AVX-512 8-wide), and all
  chunk pipelines parallelize across `ThreadPool_::ParallelFor` with
  deterministic chunk-ordered reductions.

## Conventions

| Convention | Default | Alternatives / notes |
|---|---|---|
| Payment boundary (`PaymentBoundary_`) | `PrePayment` ($t^-$) | Keeps coupons paying on $t$ in pre-payment exposure; `PostPayment` ($t^+$) excludes settled coupons for post-settlement margin calls and external comparisons |
| Sign convention (`XvaSignConvention_`) | `ValueImpact` | Additive valuation adjustments: $\mathrm{CVA} \le 0$, $\mathrm{DVA} \ge 0$, so `AdjustedValue = BaseRiskFreeValue + CVA + DVA + FVA + ColVA + MVA + KVA`; `ChargePositive` reports positive costs with `CvaCharge()` / `DvaBenefit()` helpers |
| Bilateral CSA (`csa.hpp`) | `StandardBilateral` + `RespectMta` | Supports asymmetric thresholds, MTA, independent amounts, rounding (`CollateralRoundingMode_`), same-side return calls, and `waiveMtaOnMaturityRelease_ = true` for post-maturity collateral release; `ZeroInsideThreshold` is available for contracts that waive MTA on full returns |
| Dual-clock MPOR (`ExposureClockGrid_`) | Explicit default / closeout clocks | Evaluates portfolio MTM and discounting at closeout time $t_c = \tau + \delta$ while aligning collateral freeze at $\tau$ and default probability weights on the default clock |

## Supported Products and Models

- **Single-currency GSR (`gsrpathstate.hpp`, `linearrevaluator.hpp`)**:
  one-factor and multi-factor GSR conditional bond and forward-rate valuation
  for fixed coupons, single- and multi-curve floating coupons (including
  historical fixings and payment delays), FRAs, and backward-looking compounded
  OIS legs via `MakeCompoundedOisTrade` across `Plain`, `Lookback`,
  `ObservationShift`, `Lockout`, and `RateCutoff` modes.
- **Bermudan swaption AMC exposure (`amcexposure.hpp`)**:
  trains exercise-date continuation regressions with out-of-sample split
  evaluation, tracks pathwise exercise state across observation dates, and
  switches each exercised path to its deliverable underlying swap so Bermudans
  net cleanly alongside linear trades in `EvaluateGsrPortfolioWithBermudansXva`.
- **Multi-currency GSR-FX (`multiccy.hpp`)**:
  simulates domestic and foreign GSR rate factors jointly with FX spots under
  the domestic bank-account measure $\mathbb{Q}^d$, including exact quanto
  drift terms, foreign cash CSA balances converted at closeout FX, FX forwards,
  multi-currency swaps, and mark-to-market resetting cross-currency swaps
  (`XccyResettingCouponSpec_`) verified against `EvaluateXccyGaussianMoments`.

## Credit Curves, Default Weights, and Wrong-Way Risk

- **Survival curves (`dal-cpp/dal/curve/survival.hpp`)**:
  `SurvivalCurve_` supports flat and piecewise-constant hazard rates and
  exposes `SurvivalCurve_::BootstrapFromCds` /
  `BuildSurvivalCurveFromCdsQuotes`.
- **CDS quote Jacobian (`dal-cpp/dal/curve/survivaljacobian.hpp`)**:
  `BootstrapCdsHazardJacobian` computes the lower-triangular implicit-function
  Jacobian $\partial \lambda / \partial q_{\mathrm{CDS}}$ on DAL's compiled
  wide SIMD JIT path (`AAD::Jit::RecordScope_` + `CompileWide()`, reporting
  `usedCompiledJit_`), with automatic `AADET` fallback on unsupported hosts.
  This pulls hazard sensitivities back to market par CDS spreads.
- **Default weights (`creditweights.hpp`)**:
  `DefaultWeightMode_::Unilateral` weights discounted EE / ENE by marginal
  survival differences; `BilateralFirstToDefault` multiplies counterparty and
  own default probabilities by the joint survival factor $S_C(t) S_B(t)$;
  `BuildFactorCoupledWwrIntervalProbs` constructs pathwise default weights
  coupled to market state factors while recalibrating each interval so path
  averages reproduce the target marginal survival curve.

## Incremental xVA and Two-Layer AAD Risk

- **True incremental xVA (`incremental.hpp`)**:
  `EvaluateIncrementalGsrPortfolioXva` evaluates base and `base + incremental`
  portfolios on the exact same streamed path chunks, re-running CSA margin
  recurrence for affected netting sets rather than approximating with
  standalone risk or fixed-sign allocations.
- **Layer-1 credit AAD (`ComputeCreditCurveRisk` in `risk.hpp`)**:
  compiles the exposure-weighted survival integral once through
  `AAD::Jit::RecordScope_` + `CompileWide()` (AVX2/AVX-512 SIMD) and
  differentiates CVA / DVA with respect to hazard knots and recovery rates
  directly from cached discounted exposure profiles in sub-millisecond time
  (`~0.18 ms`), optionally pulling hazard deltas back to CDS par spreads via
  `CdsQuoteRiskContext_`. Diagnostics are exported in `XvaAadDiagnostics_`
  (`usedCompiledJit_`, `jitLanes_`, `jitCodeBytes_`, `jitCompileSeconds_`,
  `aadEngine_`, `fallbackReason_`).
- **Layer-2 market AAD (`EvaluateGsrPortfolioXvaMarketRisk` in `risk.hpp`,
  `riskmarket.cpp`)**: compiles a single multi-output (CVA + DVA) whole-path
  SIMD JIT kernel (`EntryProfile_::AAD_BATCH`) using algebraic netting-set
  cashflow folding, `Op_::LOOP` for contiguous GSR evolution segments, and
  automatic checkpointed multi-segment JIT (`jitSegments_`) whenever large
  portfolios would otherwise exceed the per-kernel slot limit. This achieves
  exact $O(1)$ runtime scaling in curve-knot count (4 to 40 curve knots in
  `~10 ms` 1T / `~1.9 ms` 32T on 4,096 paths × 21 dates; 200 swaps × 101 dates
  in `~65 ms` 1T / `~10.8 ms` 32T) with optional smooth positive-part
  approximation (`smoothEpsilon_`) and automatic `AADET` fallback when JIT is
  disabled or unavailable.

## Funding, Collateral, Margin, and Capital Policies

`EvaluateFundingAndCapitalXva` (`fundingcapital.hpp`) computes optional
policy-driven adjustments on top of CVA/DVA profiles:

- **FVA (`FvaConfig_`)**: asymmetric borrow/lend funding spreads over
  uncollateralized funding exposure with selectable survival stopping rule
  (`FundingStoppingRule_`: `None`, `OwnSurvival`, `JointSurvival`).
- **ColVA (`ColvaConfig_`)**: collateral accrual spread cost over posted/held
  balances, including `BuildColvaSpreadCurve` from `AssetCollateralCurve_` and
  an explicit double-counting guard when discounting already incorporates the
  CSA rate.
- **MVA (`MvaConfig_`)** and **KVA (`KvaConfig_`)**: profile-driven initial
  margin funding (`MvaModelMode_`: `FixedSchedule`, `DynamicPfeProxy`,
  `ExternalPathwise`) and capital cost (`KvaCapitalMode_`: `FixedSchedule`,
  `SaCcrProxy`, `ExternalProfile`) with zero-spread / zero-profile degeneracy
  to zero.

## Benchmarks, DiffFusion.jl Comparison, and Verification

See [DAL vs DiffFusion.jl xVA Numerical Accuracy and Performance Comparison](xva-difffusion-comparison.md)
for the complete six-suite head-to-head comparison against `DiffFusion.jl`
(`v0.10`, commit `dadfb68ed`) covering netting, bilateral CSA return-call
semantics, $O(1)$ compiled SIMD JIT AAD scaling, Bermudan AMC exposure,
multi-currency GSR-FX, and enhanced GSR-SLV smile calibration.

Enable benchmarks and run `xva_perf` to measure streaming exposure, CSA
recurrence, Layer-1 credit AAD, Layer-2 $O(1)$ market AAD knot scaling, and
multi-currency throughput:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build build/Release-linux --target xva_perf
./build/Release-linux/dal-cpp/benchmarks/xva_perf/xva_perf
```

Unit and integration coverage lives in:

- `dal-cpp/tests/curve/test_survival.cpp` and `test_survival_jacobian.cpp`
- `dal-cpp/tests/risk/xva/test_xva_phase1.cpp` through `test_xva_phase5_perf_jit.cpp`
- `dal-public/tests/test_xva_facade.cpp`
- `dal-python/tests/test_xva_workflows.py`
