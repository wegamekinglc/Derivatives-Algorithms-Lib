# Counterparty Credit Risk and xVA

DAL implements native counterparty exposure, bilateral variation margin,
incremental xVA, cached netting-set snapshots, trade-level Aumann–Shapley
allocation, full-scope two-layer reverse-mode AAD and second-order cross-Gamma
sensitivities, Bermudan AMC exposure, multi-currency GSR-FX simulation, and
funding/capital adjustments under `dal-cpp/dal/risk/xva/` (`namespace Dal::Xva`),
with public facade entry points in `<dal-public/src/xvavaluation.hpp>`, Excel
worksheet bindings in `dal-excel/src/__xva.cpp`, and Python bindings (including
zero-copy buffer-protocol portfolio construction via `XvaPortfolioBuilder_`) in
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
- **GSR-SLV smile and stochastic tenor basis (`slvbasisxva.hpp`,
  `slvbasisxva.cpp`)**:
  - `GsrSlvPathEngine_` streams `(X_t, sym Y_t, v_t, log N_t)` under
    `GSRSLVEnhancedModelData_` (per-factor or shared leverage + `AndersenQE` /
    `FullTruncationEuler` CIR variance) and revalues conditional bonds
    $P(t, T; X_t, Y_t)$ via precomputed coupon plans.
  - `GsrBasisPathEngine_` streams stochastic multiplicative tenor basis factors
    (`GSRBasisModelData_`) with basis-adjusted forward loadings
    $q = B(t, E) - B(t, S) + e_b$ and exact delayed-payment lag convexity.
- **Cross-asset hybrid engine and nonlinear product revaluation
  (`crossasset.hpp`, `crossasset.cpp`, `nonlinearxva.hpp`, `nonlinearxva.cpp`)**:
  - `CrossAssetHybridModel_` and `CrossAssetPathEngine_` unify multi-currency
    GSR rates, FX spots/vols, Equities (`BlackScholes`, `DupireLocalVol` via
    `LocalVolSurfaceData_`, and `Cev` with FX quanto drift), and Inflation
    (Jarrow–Yildirim real-rate GSR + CPI with exact CPI quanto drift and YoY
    convexity) under a single joint PSD correlation matrix in $\mathbb{Q}^d$.
  - `EvaluateCrossAssetPortfolioXva` revalues Caps/Floors (exact payment-measure
    Black with lag convexity), European Swaptions (multi-factor Bachelier
    pre-expiry + physical/cash delivery switch post-expiry), CMS coupons
    (first-order Gaussian convexity), FX Options (stochastic-rate
    Garman–Kohlhagen), Equity Forwards/Options, ZCIS/YYIS inflation swaps, and
    single-name CDS trades.
- **Generic script-exotic AMC bridge (`scriptamcxva.hpp`, `scriptamcxva.cpp`)**:
  `EvaluateScriptExoticExposure` and `EvaluatePortfolioWithScriptExoticsXva`
  bridge arbitrary `Script::ScriptProductData_` payoffs (autocallables,
  barriers, TARNs, snowballs) under any `ModelData_` into xVA netting via
  out-of-sample multivariate polynomial ridge regressions (with optional script
  state-variable features) and out-of-sample RMSE diagnostics.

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
- **Stochastic CIR++ WWR, correlated bilateral default, and ISDA replacement
  closeout (`creditadvanced.hpp`, `creditadvanced.cpp`)**:
  - `BuildCirPlusPlusWwrWeights` and `EvaluateGsrPortfolioCirWwrXva` simulate
    CIR++ hazard intensity via Andersen QE with Brigo–Mercurio analytic shift
    $\psi(t)$ and `< 1e-6` empirical survival calibration;
    `EvaluateCirPlusPlusWwrCreditRisk` computes sensitivities w.r.t.
    `(y0, kappa, theta, xi, rho, recovery, hazard knots)` on compiled wide SIMD
    JIT AAD (`~30.6 ms` 1T, `0.68×` primal) with automatic `AADET` fallback.
  - `EvaluateCorrelatedBilateralXva` models common-shock bilateral default via
    a Marshall–Olkin copula with configurable simultaneous-default convention,
    degenerating exactly to `BilateralFirstToDefault` when $\lambda_{\text{joint}} = 0$.
  - `EvaluateReplacementCloseoutXva` implements ISDA 2009 replacement-cost
    closeout incorporating surviving-party residual DVA / CVA.

## Incremental xVA, Snapshots, Allocation, and Full-Scope AAD Risk

- **True incremental xVA (`incremental.hpp`)**:
  `EvaluateIncrementalGsrPortfolioXva` evaluates base and `base + incremental`
  portfolios on the exact same streamed path chunks, re-running CSA margin
  recurrence for affected netting sets rather than approximating with
  standalone risk or fixed-sign allocations.
- **Cached pre-trade incremental snapshots (`snapshot.hpp`, `snapshot.cpp`)**:
  `BuildGsrNettingSetSnapshot` caches shared GSR path states, discount factors,
  netting-set MTMs, optional foreign CSA FX, and base exposure profiles using
  cache-bounded worker chunks. `EvaluateFastIncrementalFromSnapshot` revalues
  only candidate trades and updates only affected netting sets and their CSAs,
  preserving exact parity with full incremental evaluation while cutting
  200-swap × 5-CSA × 101-date × 16,384-path pre-trade latency to `~47 ms` (8T).
- **Trade-level xVA allocation (`snapshot.hpp`, `snapshot.cpp`)**:
  `ComputeXvaTradeAllocation` supports both `Euler` and `AumannShapley`
  allocations. Under nonlinear bilateral CSAs, `AumannShapley` integrates
  closed-form 1D reverse-mode CSA path adjoints along the scaling ray
  $s \in [0, 1]$ via 16-point Gauss–Legendre quadrature with symmetric
  efficiency reconciliation so trade allocations plus baseline collateral sum
  exactly to netting-set CVA/DVA (`0.0` residual).
- **Layer-1 credit and full-profile AAD (`ComputeCreditCurveRisk`,
  `ComputeFullXvaProfileRisk` in `risk.hpp`, `risk.cpp`)**:
  compiles the exposure-weighted survival and funding/collateral/margin/capital
  integrals once through `AAD::Jit::RecordScope_` + `CompileWide()` (AVX2/AVX-512
  SIMD) and differentiates CVA, DVA, FVA, ColVA, MVA, KVA, and
  `TotalXvaValueImpact` with respect to hazard knots, recovery rates, funding
  spreads, collateral spreads, IM funding spreads, and capital hurdle rates in
  sub-millisecond time (`~0.27 ms`), optionally pulling hazard deltas back to
  CDS par spreads via `CdsQuoteRiskContext_`. Diagnostics are exported in
  `XvaAadDiagnostics_` (`usedCompiledJit_`, `jitLanes_`, `jitCodeBytes_`,
  `jitCompileSeconds_`, `aadEngine_`, `fallbackReason_`, `jitSegments_`).
- **Layer-2 full-scope market AAD (`risk.hpp`, `riskmarket.cpp`,
  `xvariskextended.cpp`, `multiccyrisk.cpp`)**:
  compiles whole-path multi-output (CVA + DVA + optional FVA + ColVA) SIMD JIT
  kernels (`EntryProfile_::AAD_BATCH`) with algebraic netting-set cashflow
  folding, `Op_::LOOP` for contiguous GSR evolution segments, and automatic
  checkpointed multi-segment JIT (`jitSegments_`) for large books:
  - `EvaluateGsrPortfolioXvaMarketRisk` covers passive books (`~11 ms` 1T /
    `~2.2 ms` 32T, exact $O(1)$ across 4 to 40 curve knots) and full bilateral
    CSA + dual-clock MPOR + foreign cash CSA FX + FVA/ColVA + factor-coupled
    WWR (`~17 ms` 1T / `~3.6 ms` 32T on 10 swaps × 4,096 paths; `~315 ms` 1T /
    `~101 ms` 32T on 200 swaps × 5 CSAs × 101 dates across 5 JIT segments).
  - `EvaluatePortfolioWithBermudansMarketRisk` propagates frozen AMC exercise
    boundaries inside the compiled SIMD JIT kernel alongside linear trades.
  - `EvaluateMultiCcyPortfolioXvaMarketRisk` differentiates domestic and
    foreign GSR curves/vols/loadings, FX spots/vols, explicit cross-currency
    basis curves (`xccy_basis:<CCY>:log_df:<i>`), FX forwards, and multi-currency
    CSA + MPOR + FVA/ColVA on the same compiled SIMD JIT backend (`~24 ms` 1T /
    `~3.8 ms` 32T).
  - All Layer-2 paths support optional smooth max / CSA transitions
    (`smoothEpsilon_`, `csaSmoothEpsilon_`) and automatic `AADET` fallback when
    JIT is disabled or unavailable.
- **Quote-risk pullback and second-order cross-Gamma (`quoteriskxva.hpp`,
  `quoteriskxva.cpp`)**:
  - `BootstrapParSwapCurveJacobian` differentiates deposit/par-swap rates with
    respect to curve log-DF knots on compiled JIT and inverts the Jacobian for
    `PullbackXvaMarketRiskToQuotes` (par-swap DV01, FX 1% Delta / 1-vol-pt
    Vega, CDS CS01). `PullbackXvaMarketRiskWithProvenance` and
    `PullbackXvaMarketRiskWithStagedRecord` bridge directly into
    `RateQuoteRiskProvenance_` and `StagedMultiCurveCalibrationRecord_`.
  - `EvaluateGsrPortfolioXvaSecondOrderRisk` and
    `EvaluateMultiCcyPortfolioXvaSecondOrderRisk` construct exact
    Forward-over-Reverse tangent graphs via `AAD::Jit::BuildTangentGraph` with
    a $C^2$ convex quintic smooth max (`SmoothC2PosPart`) to compute IR×Credit,
    IR×IR, IR×FX, and FX×FX cross-Gamma matrices on compiled wide SIMD JIT
    (`~15 ms` 1T / `~3.9 ms` 8T on 10 swaps × 4,096 paths), with a portable
    scalar graph interpreter fallback on non-JIT hosts.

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

## Enterprise SIMM MVA, Basel III Capital, Advanced Collateral, and Snapshot Persistence

- **Dynamic ISDA SIMM v2.6 MVA and JIT AAD (`simmmva.hpp`, `simmmva.cpp`)**:
  - `ComputeStaticSimmIm` implements ISDA SIMM v2.6 delta aggregation across
    12 IR tenors (with intra-currency correlations and concentration factors),
    FX, Equity, Qualifying Credit, Inflation, and cross-class correlation.
  - `EvaluateDynamicSimmMva` computes pathwise bilateral IM trajectories and
    MVA on 1F and multi-factor GSR portfolios via either deduplicated
    `AnalyticForwardDelta` (`~81.6 ms` 1T / `~11.2 ms` 32T on 10 swaps × 21 obs
    × 16,384 paths) or `AmcRegressionForwardDelta` polynomial-derivative mode,
    with optional regulatory IM thresholds (`imThreshold_`) and retained
    `[path x obs]` IM cubes.
  - `ComputeDynamicSimmMvaRisk` differentiates MVA with respect to IM funding
    spread knots, bilateral survival hazard knots, and `riskWeightScale_` on
    compiled wide SIMD JIT AAD (`~0.31 ms`, automatic `AADET` fallback).
- **Basel III regulatory capital and coupled recursive xVA solver
  (`regulatorycapital.hpp`, `regulatorycapital.cpp`)**:
  - Exact BCBS 279 / CRE52 `ComputeSaCcrEad`, `BuildSaCcrInputsFromXvaTrades`,
    and `ComputeForwardSaCcrEadProfile` (3-bucket IR correlation, FX/Credit/EQ/
    Commodity add-ons, over-collateralization multiplier floor `0.05`).
  - Exact MAR50 `ComputeBaCvaCapital` (Reduced & Full BA-CVA with single-name
    and index CDS hedges) and `ComputeSaCvaCapital` consuming DAL Layer-1 /
    Layer-2 AAD sensitivities directly.
  - Exact CRE53 / CRE31 `ComputeImmCcrCapital` (non-decreasing Effective EE,
    EEPE, effective maturity, and Basel III Corporate IRB capital with LFI
    asset-correlation scaling).
  - `EvaluateRegulatoryKvaAndRecursiveXva` projects forward regulatory capital
    $K(t)$ across all five modes (`SaCcrIrb`, `ImmIrb`, `BaCva`, `SaCva`,
    `CombinedImmPlusBaCva`) and solves the coupled balance-sheet FVA/KVA/MVA
    Picard fixed-point system (`~0.04 ms`, `capitalFundingOffsetFraction_`
    $\phi_K \in [0, 1]$ capturing capital funding relief).
- **Multi-currency CTD baskets, haircuts, segregated IM, and margin disputes
  (`collateraladvanced.hpp`, `collateraladvanced.cpp`)**:
  `SelectCheapestToDeliverCollateral` and `EvaluateAdvancedCollateralXva`
  extend bilateral cash CSAs to multi-currency eligible collateral baskets
  (cash, sovereign/corporate bonds, equities), asset and FX-mismatch haircuts,
  segregated IM vs rehypothecable VM split (received IM reduces CVA without
  reducing FVA; posted IM is funded via MVA), margin dispute lag policies
  (`DisputePolicySpec_`), and decomposed CVA/ColVA attribution
  (`cvaImBenefit_`, `cvaHaircutCost_`, `cvaDisputeCost_`,
  `ctdColvaOptionality_`, `~4.9 ms` on 16,384 paths × 21 obs).
- **Versioned binary snapshot and cube persistence (`serialization.hpp`,
  `serialization.cpp`)**:
  `SerializeTradeExposureChunk` / `DeserializeTradeExposureChunk` and
  `SerializeNettingSetSnapshot` / `DeserializeNettingSetSnapshot` (with file
  I/O helpers) persist exposure cubes and pre-trade incremental snapshots in
  `Float64Lossless` (`~258 ms` for 328.4 MB, `1.27 GB/s`) or `Float32Compact`
  (`~102 ms` serialize / `~140 ms` deserialize for 164.2 MB, exact `2.00×`
  size reduction) protected by a 4-lane 64-bit FNV-1a checksum and strict
  `ScenarioIdentity_` / `ComputeModelDigest` provenance verification.

## Benchmarks, DiffFusion.jl Comparison, and Verification

See [DAL vs DiffFusion.jl xVA Numerical Accuracy and Performance Comparison](xva-difffusion-comparison.md)
for the complete ten-suite head-to-head comparison against `DiffFusion.jl`
(`v0.10`, commit `dadfb68ed`) covering netting, bilateral CSA return-call
semantics, $O(1)$ compiled SIMD JIT AAD scaling, Bermudan AMC exposure,
multi-currency GSR-FX, enhanced GSR-SLV smile calibration, 200-swap large-scale
portfolios, Phase 6 full-scope CSA/Multi-Ccy AAD / second-order cross-Gamma /
snapshot incremental / Aumann–Shapley allocation, Phase 7 GSR-SLV smile /
stochastic basis / cross-asset hybrid & nonlinear products / script-AMC /
CIR++ WWR compiled JIT AAD, and Phase 8 dynamic SIMM v2.6 MVA, Basel III
capital & recursive solver, advanced collateral, and binary snapshot persistence.

Enable benchmarks and run `xva_perf` to measure streaming exposure, CSA
recurrence, Layer-1 credit AAD, Layer-2 $O(1)$ market AAD knot scaling,
CSA+FVA/Multi-Ccy/2nd-order cross-Gamma JIT AAD, Aumann–Shapley allocation,
and 200-swap snapshot incremental throughput:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --build build/Release-linux --target xva_perf
./build/Release-linux/dal-cpp/benchmarks/xva_perf/xva_perf
./build/Release-linux/dal-cpp/benchmarks/xva_perf/xva_perf --focused
```

The focused mode compares snapshot construction, reuse, replay after
Float64 and Float32 decoding, and full incremental valuation for 20 swaps
and one candidate across three CSAs, 21 dates and 4,096 paths. Serialization
and decoding are outside the replay timers. Separate capital rows measure
SA-CCR, SA-CVA with precomputed market and credit sensitivities, and the
recursive IMM plus BA-CVA solver. The output identifies the JIT use of each
sensitivity calculation. Exposure, capital and convergence checks run before
the corresponding timings.

The focused SA-CVA benchmark uses a synthetic Delta mapping. It treats all
GSR market sensitivities of CVA, including those to `g` and `H`, as EUR
interest rate Delta. It assigns counterparty hazard rate sensitivities to
credit Delta for `CP1`. All Vega inputs are zero, so the timings and capital
decomposition checks do not cover nonzero Vega.

Unit and integration coverage lives in:

- `dal-cpp/tests/curve/test_survival.cpp` and `test_survival_jacobian.cpp`
- `dal-cpp/tests/risk/xva/test_xva_phase1.cpp` through `test_xva_phase8_enterprise.cpp`
- `dal-public/tests/test_xva_facade.cpp`
- `dal-excel/tests/test_excel_xva.cpp`
- `dal-python/tests/test_xva_workflows.py`
