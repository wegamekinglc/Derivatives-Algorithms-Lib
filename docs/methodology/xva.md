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
  only summary exposure profiles and PFE samples; `NettingSetCube` and
  `TradeLevelCube` opt in to full pathwise storage for attribution or debugging.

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
  `ComputeCdsHazardJacobian` computes the lower-triangular implicit-function
  Jacobian $\partial \lambda / \partial q_{\mathrm{CDS}}$ for pulling hazard
  sensitivities back to market par CDS spreads.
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
  differentiates CVA / DVA with respect to hazard knots and recovery rates
  directly from cached discounted exposure profiles in sub-millisecond time and
  optionally pulls hazard deltas back to CDS par spreads via
  `CdsQuoteRiskContext_`.
- **Layer-2 market AAD (`EvaluateGsrPortfolioXvaMarketRisk` in `risk.hpp`)**:
  uses per-chunk tape mark-and-rewind reverse-mode AAD over rate curve knots
  and volatility parameters with optional smooth positive-part approximation
  (`smoothEpsilon_`), achieving $O(1)$ runtime scaling in curve-knot count.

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

## Benchmarks and Verification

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
- `dal-cpp/tests/risk/xva/test_xva_phase1.cpp` through `test_xva_phase4_multiccy_fva.cpp`
- `dal-public/tests/test_xva_facade.cpp`
- `dal-python/tests/test_xva_workflows.py`
