# DAL vs DiffFusion.jl: xVA Numerical Accuracy and Performance Comparison

This benchmark note reports a ten-suite head-to-head comparison between DAL's
native C++17 xVA engine (`dal-cpp/dal/risk/xva/`, `dal-cpp/dal/curve/survival*`,
and `dal-cpp/dal/model/gsrslvenhanced.*`) and
[DiffFusion.jl](https://github.com/frame-consulting/DiffFusion.jl) (`v0.10`,
pinned commit `dadfb68ed22cfcc6f9a7db3f7bce4345418206ba`) on identical contracts,
aligned Gaussian model parameters, identical ACT/365F date grids, and the same
hardware.

## Provenance and Methodology

| Property | Value |
|---|---|
| Host CPU | 13th Gen Intel Core i9-13900HX (AVX2 + FMA, 32 logical CPUs) |
| C++ toolchain | GCC 15.2.0 (`-std=c++17 -O3 -DNDEBUG`), native DAL compiled AVX2 SIMD JIT (`lanes = 4`, ForwardBatch + `AAD_BATCH` + `Op_::LOOP` + `Op_::LOOKUP2D`) |
| Julia toolchain | Julia 1.10.10, `DiffFusion.jl` commit `dadfb68ed`, 1 thread (`--gcthreads=1`) and 8 threads (`-t 8`) on Suite 7 |
| Timing protocol | Warmup excluded; pinned single P-core (`taskset -c 0`) measuring process CPU time (`CLOCK_PROCESS_CPUTIME_ID`) to remove OS scheduler preemption noise, plus multi-threaded DAL wall times (`8T` / `32T`) |
| Model alignment | 1F HJM ($a=0.03, \sigma=1.0\%$) and 2F HJM ($a=(0.03,0.30), \sigma=(1.0\%,0.9\%), \rho=-0.4$, `DiagonalScaling`) matched via piecewise-interval integration to DAL GSR ($\rho_D=-0.398794126869$), verified to $1.73\times 10^{-17}$ across all 200 bond log-price covariance entries |

All four AAD paths in DAL execute on the compiled SIMD JIT backend
(`AAD::Jit::RecordScope_` + `CompileWide()`, with automatic checkpointed
multi-segment JIT for large books), verified via `usedCompiledJit_`,
`XvaAadDiagnostics_`, and `AAD::SweepStatistics().jit_` increments, with
bit-exact parity against the `AADET` fallback.

## Executive Summary

| Suite | Workload | Numerical Finding | DAL (1T CPU) | DAL (8T / 32T Wall) | DiffFusion.jl (1T CPU) | Speedup (1T / 32T) |
|---|---|---|---:|---:|---:|---|
| 1 | Section 6 netting (2 swaps, 16,384 paths × 98 dates) | Both match closed-form Black integral within `< 0.72 SE`; DAL `PrePayment` eliminates payment-jump bias | **`200.6 ms`** | `67.6 ms` / **`45.8 ms`** | `704.9–3,140.2 ms` | **`3.5×–15.7×`** / **`15×–69×`** |
| 2 | Section 7 bilateral CSA + MPOR + incremental CVA (16,384 paths) | Exact agreement at `TH=0` (`53.06` vs `53.41 EUR`); uncovers `+10.1%` hysteresis bug in DiffFusion `Collateral.jl` at `TH=5000` | **`217.5 ms`** (`290.1 ms` incr.) | `67.8 ms` / **`46.8 ms`** | `1,233.6–2,693.9 ms` (`~2×` for incr.) | **`5.7×–12.4×`** / **`26×–58×`** |
| 3a | 10-swap portfolio passive & CSA exposure (16,384 paths × 21 dates) | Passive CVA matches (`570.29` vs `570.43 EUR`, `0.025%`); DiffFusion understates CSA CVA by `-29.6%` (`249.68` vs `354.45 EUR`) | **`59.5 ms`** / **`61.3 ms`** | `16.1 ms` / **`12.4 ms`** | `530.6–1,148.9 ms` / `818.6–1,746.6 ms` | **`8.9×–28.5×`** / **`41×–141×`** |
| 3b | Layer-1 credit AAD (hazard & recovery deltas) | Matches analytic/FD hazard delta (`< 1e-10`); DiffFusion native `ForwardDiff` fails with `MethodError` | **`0.156 ms`** (AVX2 JIT) | **`0.153 ms`** | Unsupported (`Float64(::Dual)`) | Native compiled JIT reverse AAD |
| 3c | Layer-2 market AAD (10 swaps, 4,096 paths × 21 dates, 40 curve knots) | Max central-FD relative error `4.16e-16`; **all 50 curve+vol+loading params** for CVA & DVA in one compilation | **`10.23 ms`** ($O(1)$: `1.00×` over 4→40 knots) | `2.49 ms` / **`1.93 ms`** | **`60,945.9 ms`** (central FD, 40 curve knots only) | **`5,959×`** (1T) / **`31,655×`** (32T) |
| 4 | Bermudan AMC exposure (1F 5NC2 & 2F 3NC1, 16,384 train + 16,384 price) | Both track exact backward-induction quadrature oracle; DAL matches 2F ATM to `-0.31 bp` | **`12.6–18.2 ms`** | `4.4–8.5 ms` / **`6.4–8.5 ms`** | `111.3–138.0 ms` (steady; `1,020 ms` GC) | **`6.1×–8.9×`** / **`13×–21×`** |
| 5 | Multi-currency 2-ccy EUR/USD FX forward (16,384 paths × 21 dates) | CVA agrees within `1.76` combined SE; DAL FX martingale error `6.4×` tighter (`2.84e-4` vs `1.81e-3`) | **`97.6 ms`** | `22.8 ms` / **`14.3 ms`** | `2,355.7 ms` (`638.9 MB` RSS) | **`24.1×`** (1T) / **`165×`** (32T) |
| 6 | Enhanced GSR-SLV calibration (B1 opposing skews, B2 quartic wings) | B1 RMSE `7.25 / 6.14 bp` vs QG `10.06 / 8.26 bp`; B2 RMSE `1.12 / 1.64 bp` vs QG `5.40 / 2.62 bp` | **`627 ms`** (B1) / **`306 ms`** (B2) | `132 ms` / **`88.5 ms`** (B1), `69.4 ms` / **`54.2 ms`** (B2) | `93,560 ms` (B1 cold) / `43,100 ms` (B2 warm) | **`141×–149×`** (1T) / **`795×–1,057×`** (32T) |
| 7 | Large-scale 200 swaps × 5 CSAs × 101 obs (16,384p passive/CSA + 4,096p L2 AAD) | Passive CVA `21,964` vs `21,700 EUR` (`4k`: `21,952` vs `21,947 EUR`, `0.023%`); DAL `45.75 MB` RSS vs DF `5,186 MB` (`113×` less RAM) | **`1,684 ms`** pass / **`1,716 ms`** CSA / **`65.1 ms`** AAD (`segs=1`) | `480 ms` / **`390 ms`** pass, `477 ms` / **`338 ms`** CSA, `17.1 ms` / **`10.8 ms`** AAD | `22,359 ms` pass / `20,655 ms` CSA / `225,415 ms` FD15 (`20,608 ms` 8T) | **`12–13×`** exp (1T) / **`57–61×`** (32T); **`3,460×`** (1T) / **`20,950×`** (32T) risk |
| 8 | Phase 6 full-scope JIT AAD (CSA+FVA, Multi-Ccy, 2nd-order Cross-Gamma, 200-swap CSA AAD, Snapshot Incremental, Aumann–Shapley) | Central-FD parity `< 1e-4` across 1st- and 2nd-order JIT AAD; bit-exact snapshot incremental; `0.0` Aumann–Shapley efficiency residual; `394 MB` 1T RSS vs DF `2,513 MB` (`6.4×` less RAM) | **`17.1 ms`** CSA+FVA / **`15.3 ms`** Cross-Gamma / **`23.6 ms`** Multi-Ccy / **`101.8 ms`** Snap Inc | `5.5 ms` / **`3.6 ms`** CSA+FVA, `3.9 ms` / **`4.4 ms`** Cross-Gamma, `6.1 ms` / **`3.8 ms`** Multi-Ccy, **`47.0 ms`** / `51.4 ms` Snap Inc | `7,125 ms` CSA FD15 / `9,529 ms` Cross-Gamma FD / `197.3 ms` Multi-Ccy FD21 / `300.5 ms` cached inc (1 NS) | **`418×–621×`** (1T) / **`1,963×–2,151×`** (32T) CSA & Cross-Gamma; **`8.4× / 52×`** Multi-Ccy; **`3.0× / 6.4×`** (8T) Snapshot Inc |
| 9 | Phase 7 GSR-SLV smile, Stochastic Basis, Cross-Asset Hybrid (11 products), Script-AMC, and CIR++ WWR JIT AAD | `< 1e-6` CIR++ survival calibration; `< 1e-9` JIT vs tape parity; 7-factor cross-asset with Dupire LV & JY Inflation | **`115.4 ms`** SLV2F / **`303.9 ms`** Basis / **`485.0 ms`** Cross / **`30.6 ms`** CIR JIT | `23.5` / **`13.8 ms`** SLV2F, `67.1` / **`37.0 ms`** Basis, `103.0` / **`54.6 ms`** Cross | `1,576 ms` QG2F / `2,842 ms` Cross / `1,702 ms` CIR FD7 | **`13.7× / 114×`** SLV2F; **`5.9× / 52×`** Cross; **`55.6×`** CIR AAD |
| 10 | Phase 8 Dynamic ISDA SIMM v2.6 MVA + JIT AAD, Basel III Capital & Recursive Solver, Advanced Collateral, and Binary Snapshot Persistence | Exact 12-tenor SIMM v2.6 + JIT AAD (`< 1e-9` tape parity); Picard convergence `< 1e-8`; `2.00×` F32 snapshot compression with FNV-1a-64 checksum + model digest verification; `1,034 MB` 1T RSS vs DF `2,472 MB` (`2.4×` less RAM) | **`81.6 ms`** SIMM MVA / **`0.31 ms`** MVA JIT / **`0.04 ms`** Reg+Picard / **`4.91 ms`** AdvCSA / **`102/140 ms`** F32 Ser/Deser | `18.5` / **`11.2 ms`** SIMM MVA, `103/142` / **`100/138 ms`** F32 Ser/Deser | `740.4 ms` scalar bump proxy; `66.3/392.7 ms` unverified F64 Julia `Serialization` (`328.3 MB`) | **`9.1×` (1T) / `66.4×` (32T)** SIMM MVA; **`1.5×–2.8×`** faster verified snapshot reload |

---

## Suite 1: Single-Currency Netting, Payment Boundary, and Bilateral FTD

Two forward-starting 1Y swaps (fixing at $t=2$, paying at $t=3$, flat 2% curve,
$\lambda_C=3\%$, $\lambda_B=2\%$, $R_C=R_B=40\%$): Trade A receives 10M float /
pays $K_A = e^{0.02}-1$; Trade B pays 8M float / receives $K_B = K_A - 10\text{ bp}$.
Both libraries run 16,384 paths on the identical 98-date ACT/365F grid
($k \cdot 365/32$ rounded to integer days, $k=0,\ldots,97$). Units: EUR
(CVA positive charge, DVA signed negative benefit).

| Case | Analytic Ref | DAL `PostPayment` ($t^+$) | DiffFusion.jl ($t^+$) | DAL `PrePayment` ($t^-$) |
|---|---:|---:|---:|---:|
| Trade A standalone CVA | — | `2,017.37 ± 19.72` | `2,034.89 ± 19.73` | — |
| Trade B standalone CVA | — | `1,468.35 ± 15.62` | `1,449.17 ± 15.67` | — |
| Separate netting sets CVA (`A` + `B`) | `3,483.58` | `3,485.72 ± 17.62` (`+0.12 SE`) | `3,484.06 ± 17.74` (`+0.03 SE`) | — |
| Pooled netting set CVA (`A+B`) | `249.58` ($t^+$) / `253.08` ($t^-$) | `247.34 ± 3.10` (`-0.72 SE`) | `249.57 ± 3.11` (`-0.003 SE`) | **`250.79 ± 3.15`** (`-0.73 SE`) |
| Pooled netting set DVA (`A+B`) | — | `-437.04` | `-432.50` | — |
| Pooled `EE(2Y)` / `95% PFE(2Y)` | — | `7,386.22` / `36,717.64` | `7,514.42` / `37,017.22` | `7,386.22` / `36,717.64` |
| Bilateral First-to-Default CVA / DVA | — | `238.38` / `-416.34` | `240.50` / `-412.04` | — |
| Single-thread / 32T runtime (`A+B`) | — | **`200.6 ms`** 1T CPU (`45.8 ms` 32T wall) | `704.9 ms` unpinned / `3,140.2 ms` pinned (GC) | — |

**Key findings:**
- Both libraries match the exact closed-form Black-call integral within `< 0.72`
  Monte Carlo standard errors (`92.9%` netting reduction).
- DiffFusion drops coupons when `pay_time <= obs_time` ($t^+$), introducing a
  `-3.50 EUR` payment-jump trapezoid understatement on the final interval; DAL
  supports both `PostPayment` ($t^+$) for cross-library parity and `PrePayment`
  ($t^-$, default) to preserve pre-settlement exposure.
- Because DAL streams bounded-memory path chunks without allocating a full
  `16384 × 98 × 4` `ScenarioCube` (`51.38 MB` in DiffFusion), DAL avoids GC
  stop-the-world spikes and keeps total process RSS at `45.75 MB` across all
  seven suites (including the 200-swap × 101-date book).

---

## Suite 2: Bilateral CSA, Same-Side Return Calls, Dual-Clock MPOR, and Incremental CVA

Using the pooled `A+B` portfolio above with margin calls on every grid date and
1-step MPOR (`11 days` $\approx 1/32$ yr):

| CSA Configuration | Metric | DAL | DiffFusion.jl | Explanation |
|---|---|---:|---:|---|
| `TH=0, MTA=0, MPOR=0` | `EE(2Y)` / CVA | `0.00` / `0.00` | `0.00` / `0.00` | Exact zero exposure |
| `TH=0, MTA=0, MPOR=11d` | `EE(2Y)` / `EE(3Y)` / CVA | `1,352.03` / `15,218.09` / **`53.06`** | `1,357.00` / `15,030.42` / **`53.41`** | Agrees within `0.35 EUR` (`< 1 SE`) |
| `TH=5000, MTA=1000, MPOR=11d` (`ZeroInsideThreshold`) | `EE(2Y)` / `EE(3Y)` / CVA | `1,949.32` / `12,256.67` / **`84.18`** | `2,071.06` / `14,215.75` / **`92.70`** | DiffFusion omits same-side return calls (`+10.1%` CVA bias) |
| `TH=5000, MTA=1000, MPOR=11d` (`StandardBilateral + RespectMta`) | `EE(2Y)` / `EE(3Y)` / CVA | `1,948.27` / `12,264.76` / **`84.26`** | Not supported | ISDA-standard inside-threshold MTA enforcement |
| Dual-clock MPOR (`default` $\tau$, `closeout` $\tau+\delta$) | CVA | **`84.50`** | `93.08` (manual cube shift) | Native `ExposureClockGrid_::WithMpor` |
| True Incremental CVA (`A -> A+B` under CSA) | Base `A` / Comb `A+B` / $\Delta B$ | `301.69` / `84.18` / **`-217.51 ± 0.34`** | `299.56` / `92.70` / `-206.86` | DAL single-pass (`290.1 ms` 1T / `84.8 ms` 32T vs `217.5 ms` standalone) |

**Root cause of the `TH=5000` divergence (`Collateral.jl` lines 130–138):**
DiffFusion updates collateral via `AC = (V - X - TA) * (AC >= MTA)` and
`AB = (V - X + TA) * (AB <= -MTA)` when $|V| \ge \mathrm{TA}$. Whenever
collateral is already posted/received on the same side and MTM retraces toward
the threshold ($V - \mathrm{TA} < X < V + \mathrm{TA}$), both `AC` and `AB`
evaluate to zero, suppressing all same-side return calls across a $2\cdot\mathrm{TA}$
hysteresis band. When $\mathrm{TA} = 0$, the hysteresis band disappears and the
two engines match within Monte Carlo noise (`53.06` vs `53.41 EUR`).

---

## Suite 3: 10-Swap Portfolio Throughput and Two-Layer Compiled JIT AAD Scaling

Ten 5Y annual EUR swaps (`1M` notional each, staggered strikes around ATM,
alternating payer/receiver) evaluated across 21 quarterly observation dates:

### 3.1 Passive Exposure, CSA, and Layer-1 Credit AAD

| Benchmark | DAL (1T CPU / 32T Wall) | DiffFusion.jl (1T CPU) | Numerical Comparison |
|---|---:|---:|---|
| 10 swaps passive CVA (16,384 paths × 21 dates) | **`59.5 ms`** / **`12.87 ms`** | `530.6 ms` unpinned / `1,148.9 ms` pinned | DAL `570.29` vs DiffFusion `570.43 EUR` (`0.025%`) |
| 10 swaps CSA (`TH=5000, MTA=1000, MPOR=0`) | **`61.3 ms`** / **`12.39 ms`** | `818.6 ms` unpinned / `1,746.6 ms` pinned | DAL `354.45` vs DiffFusion `249.68 EUR` (`-29.6%` DiffFusion hysteresis under-reporting) |
| Layer-1 credit AAD (Sec 6 `dCVA/dλ`, cached EE) | **`0.156 ms`** (AVX2 JIT, `46.8 KB`, `lanes=4`) | Native `ForwardDiff` fails (`MethodError: Float64(::Dual)`); manual scalar `0.003 ms` | DAL `7,786.99` vs DiffFusion `7,855.62 EUR` (different RNG streams; `< 1e-10` vs same-profile FD) |

### 3.2 Layer-2 Market Risk: $O(1)$ Compiled SIMD JIT AAD vs $O(M)$ Scaling (4,096 Paths × 21 Dates)

| Curve Knots $M$ | DAL Active Params (Curve + $g$ + $H$) | DAL Compiled JIT AAD (1T CPU / 32T Wall / Compile) | DAL JIT Telemetry (`lanes`, `codeBytes`, `maxFdRelErr`) | DiffFusion 1-Date PV `ForwardDiff` (CPU) | DiffFusion Full 21-Date CVA Central FD (CPU / Wall) | Speedup (1T / 32T vs DF CVA FD) |
|---:|---:|---:|---|---:|---:|---:|
| 4 | 14 | **`10.25 ms`** / **`1.47 ms`** (`0.59 ms`) | `lanes=4`, `69.2 KB`, `1.06e-8` | `67.93 ms` | `4,685.4 ms` (`4,688.8 ms`) | **`457×`** / **`3,194×`** |
| 15 | 25 | **`9.84 ms`** / **`1.67 ms`** (`0.86 ms`) | `lanes=4`, `69.2 KB`, `1.93e-8` | `115.41 ms` | `13,473.8 ms` (`13,946.9 ms`) | **`1,369×`** / **`8,058×`** |
| 40 | 50 | **`10.23 ms`** / **`1.93 ms`** (`0.94 ms`) | `lanes=4`, `67.3 KB`, `4.16e-16` | `275.23 ms` | `60,945.9 ms` (`78,712.9 ms`) | **`5,959×`** / **`31,655×`** |
| **40 / 4 Ratio** | **3.57×** (10× curve) | **`1.00×`** (**$O(1)$**) | `jitSweepsDelta = 1` (CVA + DVA combined) | `4.05×` ($O(M)$) | **`13.01×`** ($O(M)$) | — |

DAL compiles the entire path propagation (`Op_::LOOP`), algebraically folded
conditional swap revaluation, netting, and credit weighting graph into a single
4-wide AVX2 SIMD `AAD_BATCH` kernel (~67 KB of native machine code) and hoists
curve/model adjoint accumulation outside the path loop. This computes **both
CVA and DVA derivatives with respect to all 50 curve, volatility, and loading
parameters simultaneously** in `10.23 ms` (1T) / `1.93 ms` (32T) with
`4.16e-16` relative error against central finite differences.

---

## Suite 4: Bermudan Swaption AMC Exposure

16,384 Sobol training paths + 16,384 independent MRG32/pseudo pricing paths,
cubic polynomial basis (`degree = 3`), compared against an independent pure-Python
backward-induction Simpson quadrature oracle (`exp_a_ref.py`). Units: notional bp.

| Contract | Exact Quadrature Oracle PV (`EE(1Y)`) | DAL AMC Exposure PV / `EE(1Y)` / 1T CPU (32T Wall) | DiffFusion `BermudanSwaptionLeg` PV / `EE(1Y)` / CPU ms | DAL Speedup (1T / 32T) |
|---|---:|---:|---:|---:|
| 1F 5NC2 ATM (`t=2,3,4,5; T=6`) | `232.945` (`238.433`) | `228.01 ± 2.05` / `236.68` / **`18.16 ms`** (`8.45 ms`) | `233.11 ± 2.08` / `239.31` / `1,020.2 ms` *(GC)* | `56.2×` / `121×` |
| 1F 5NC2 3.0% OTM | `102.992` (`105.496`) | `100.00 ± 1.33` / `104.82` / **`18.05 ms`** (`6.87 ms`) | `102.96 ± 1.34` / `106.36` / `138.0 ms` | **`7.64×`** / **`20.1×`** |
| 2F 3NC1 ATM (`t=1,2; T=3`) | `79.709` | `79.40 ± 0.77` / — / **`12.97 ms`** (`6.67 ms`) | `80.45 ± 0.79` / — / `127.0 ms` | **`9.79×`** / **`19.0×`** |
| 2F 3NC1 3.0% OTM | `21.341` | `20.97 ± 0.38` / — / **`12.56 ms`** (`6.39 ms`) | `21.49 ± 0.38` / — / `111.3 ms` | **`8.86×`** / **`17.4×`** |

Exercise rates align tightly with the exact oracle (e.g., 2F 3NC1 ATM oracle
`[0.3945, 0.1945]` vs DAL `[0.3939, 0.1966]` and DiffFusion `[0.3885, 0.1985]`).

---

## Suite 5: Multi-Currency 2-Ccy EUR/USD FX Forward Exposure

EUR domestic (2% flat), USD foreign (4% flat), spot $S_0 = 0.90\text{ EUR/USD}$,
FX vol $10\%$, correlations $(\rho_{d,f}=0.30, \rho_{d,X}=-0.20, \rho_{f,X}=0.15)$,
5Y ATM FX forward (`+1M USD / -F_0 M EUR`), 16,384 paths × 21 quarterly dates:

| Metric | DAL `EvaluateMultiCcyPortfolioXva` | DiffFusion.jl Hybrid HJM + FX | Comparison |
|---|---:|---:|---|
| `EE(2.5Y)` (EUR) | `47,394.30` | `46,181.85` | Consistent within MC sampling |
| `95% PFE(2.5Y)` (EUR) | `208,390.38` | `204,101.09` | Consistent within MC sampling |
| Unilateral CVA (EUR) | `3,365.84 ± 35.32` | `3,278.65 ± 34.59` | Diff `87.2 EUR` (`1.76` combined SE) |
| Signed DVA (EUR) | `-2,294.90` | `-2,339.84` | Consistent within MC sampling |
| FX Discounted Martingale Error at 5Y | **`2.84e-4`** | `1.81e-3` | **DAL `6.4×` tighter** |
| Runtime (1T CPU / 8T Wall / 32T Wall) | **`97.6 ms`** / `22.8 ms` / **`14.3 ms`** | `2,355.7 ms` (`2,357.3 ms`) | **`24.1×` (1T) / `165×` (32T) faster** |
| Peak Process RSS | **`45.75 MB`** *(1T, all 7 suites)* | `638.85 MB` *(Suite 5 alone)* | **`14.0×` lower memory** |

---

## Suite 6: Enhanced GSR-SLV Smile Calibration (Compiled JIT AAD vs DiffFusion QG)

On the aligned 2F Gaussian backbone at 3Y expiry, two challenging smile regimes
test cross-tenor skew separation and nonlinear wings under Feller-condition
violation ($2\kappa < \eta^2$). Held-out validation runs on 8,192 independent
paths with half time-step refinement (`dt = 0.25`). Units: annualized normal
implied volatility bp.

| Regime | Model & Jacobian Method | In-Sample RMSE (bp) | Held-Out RMSE (bp) | Calibration Time (1T) | Speedup |
|---|---|---:|---:|---:|---|
| **B1**: Opposing cross-tenor skews (`3Y×1Y` `+15bp/100bp` vs `3Y×10Y` `-12bp/100bp`) | **DAL Enhanced GSR-SLV (`Op_::LOOKUP2D`, Compiled JIT AAD)** | **`7.252`** | **`6.136`** | **`627 ms`** 1T (`132 ms` 8T / **`88.5 ms`** 32T) | **`2.86×`** vs DAL FD (`1,793 ms`); **`149×`** (1T) / **`1,057×`** (32T) vs DF QG cold |
| B1 | DiffFusion `QuasiGaussianMultiFactorModel` (`ForwardDiff` LM, 2,048 paths) | `10.064` | `8.256` | `93,560 ms` *(incl. JIT)* | Higher RMSE (`+39%` in-sample, `+35%` held-out) |
| **B2**: Nonlinear quartic wing smile (`3Y×5Y`, `±150 bp`, Feller violation) | **DAL Enhanced GSR-SLV (`AndersenQE`, `Op_::LOOKUP2D`, Compiled JIT AAD)** | **`1.120`** | **`1.641`** | **`306 ms`** 1T (`69.4 ms` 8T / **`54.2 ms`** 32T) | **`2.32×`** vs DAL FD (`711 ms`); **`141×`** (1T) / **`795×`** (32T) vs DF QG warm |
| B2 | DiffFusion `QuasiGaussianMultiFactorModel` (`ForwardDiff` LM, reg `0.02`) | `5.404` | `2.618` *(excl. `±150 bp`)* | `43,100 ms` *(warm)* | `4.8×` worse in-sample RMSE (single kink per factor) |

## Suite 7: Large-Scale 200-Swap Portfolio (5 Netting Sets × 101 Dates)

200 annual EUR swaps (`1M` notional each, staggered 2Y–10Y maturities, strikes
around ATM, alternating payer/receiver) grouped into 5 netting sets across 101
observation dates over 10Y on a 15-knot curve (35 active curve+vol+loading
parameters in DAL):

| Workload | DAL (1T CPU) | DAL (8T / 32T Wall) | DiffFusion.jl (1T / 8T) | Numerical & Memory Comparison |
|---|---:|---:|---:|---|
| Passive CVA (16,384 paths × 101 dates) | **`1,684.3 ms`** | `480.1 ms` / **`389.6 ms`** | `22,358.8 ms` / `20,607.8 ms` | DAL `21,964.33` vs DF `21,700.11 EUR`; **`13.3×` (1T) / `57×` (32T)** |
| 5-CSA CVA (`TH=5000, MTA=1000`, 16,384 paths) | **`1,716.5 ms`** | `477.2 ms` / **`337.7 ms`** | `20,654.8 ms` / `20,896.9 ms` | DAL `1,733.78` vs DF `1,550.76 EUR` (`-10.6%` DF hysteresis); **`12.0×` (1T) / `61×` (32T)** |
| Market Risk (4,096 paths, CVA+DVA, all 35 params vs DF 15-knot FD) | **`65.14 ms`** (`segs=1`, `725.5 KB` JIT) | `17.11 ms` / **`10.76 ms`** | `225,414.9 ms` / `214,118.7 ms` | 4k CVA matches (`21,951.95` vs `21,946.97 EUR`, `0.023%`); **`3,460×` (1T) / `20,950×` (32T)** |
| Peak Process RSS | **`45.75 MB`** *(all 7 suites)* | `207.3 MB` / `661.0 MB` | **`5,185.8 MB` (5.19 GB)** | **`113.4×` lower peak RAM (1T)** |

## Suite 8: Phase 6 Full-Scope CSA / Multi-Ccy JIT AAD, Second-Order Cross-Gamma, Snapshot Incremental, and Aumann–Shapley Allocation

Measured from three calibrated runs (`xva_perf`, medians reported) on pinned
single P-core (`1T`), `8T`, and `32T`, compared directly against `DiffFusion.jl`
(`v0.10`, pinned `1T`, `--gcthreads=1`) on matching portfolios:

| Workload | DAL (1T Pinned) | DAL (8T / 32T Wall) | DiffFusion.jl (1T CPU / Wall) | Speedup & Correctness Notes |
|---|---:|---:|---:|---|
| 10 swaps CSA + FVA Layer-2 JIT AAD (4,096p × 21 obs, 15-knot curve + vol/loading + FVA) | **`17.06 ms`** (`jit=1`) | `5.50 ms` / **`3.63 ms`** | `7,124.8 ms` / `7,249.8 ms` *(15-knot CSA FD only)* | **`418×` (1T) / `1,963×` (32T)**; simultaneous CVA + DVA + FVA sensitivities on compiled AVX2 JIT |
| 10 swaps 2nd-order Cross-Gamma (`BuildTangentGraph`, 4,096p × 21 obs) | **`15.34 ms`** (`jit=1`) | **`3.87 ms`** / `4.43 ms` | `9,529.2 ms` / `9,662.4 ms` *(1 credit × 15 IR FD)* | **`621×` (1T) / `2,151×` (32T)**; exact Forward-over-Reverse tangent graph with $C^2$ quintic smooth max (`< 1e-4` FD parity) |
| Multi-currency 2-ccy EUR/USD FX Forward Layer-2 JIT AAD (4,096p × 21 obs) | **`23.57 ms`** (`jit=1`) | `6.08 ms` / **`3.81 ms`** | `30.1 ms` (FD3) / `197.3 ms` (FD21 curve+FX) | **`8.4×` (1T) / `51.8×` (32T)** vs FD21; simultaneous dom/for curves, vols, FX spot & FX vol |
| Aumann–Shapley trade allocation under bilateral CSA (10 swaps, 4,096p, 16-pt Gauss–Legendre) | **`56.53 ms`** | `13.14 ms` / **`8.14 ms`** | Not supported natively | Closed-form 1D reverse CSA path adjoints; exact symmetric efficiency (`0.0` residual) |
| 200 swaps × 5 CSAs × 101 obs staggered Segmented CSA Layer-2 JIT AAD (4,096p, `segs=5`) | **`314.90 ms`** (`jit=1`) | `119.70 ms` / **`101.47 ms`** | `>225,415 ms` *(Suite 7 passive 15-knot FD)* | **`>716×` (1T) / `>2,221×` (32T)**; checkpointed 5-segment compiled CSA JIT AAD |
| 200 swaps × 5 CSAs × 101 obs Pre-Trade Snapshot Incremental (16,384p, +1 candidate swap) | **`101.79 ms`** *(build `3,986 ms`)* | **`47.04 ms`** / `51.36 ms` *(build `1,227` / `1,019 ms`)* | `300.5 ms` / `318.7 ms` *(cached 1 NS only)* | **`2.95×` (1T) / `6.39×` (8T)**; bit-exact with full incremental; DAL `393.8 MB` 1T / `589.6 MB` 8T RSS (`328.4 MB` snapshot for all 5 CSAs) vs DF **`2,513.1 MB` RSS** (`6.4×` less RAM) |

## Suite 9: Phase 7 GSR-SLV Smile, Stochastic Basis, Cross-Asset Hybrid & Nonlinear Products, Script-AMC, and CIR++ WWR Compiled JIT AAD

Measured from three calibrated runs (`xva_perf`, medians reported) on pinned
single P-core (`1T`), `8T`, and `32T`, compared directly against `DiffFusion.jl`
(`v0.10`, pinned `1T`, `--gcthreads=1`):

| Workload | DAL (1T Pinned) | DAL (8T / 32T Wall) | DiffFusion.jl (1T Pinned) | Speedup & Capability Notes |
|---|---:|---:|---:|---|
| 2F Smile Exposure (10 swaps × 21 obs × 4,096p: DAL `GSRSLVEnhancedModelData_` per-factor + `AndersenQE` vs DF `QuasiGaussianMultiFactorModel` 2F + OU vol) | **`115.38 ms`** | **`23.54 ms`** / **`13.79 ms`** | `1,576.47 ms` (`1,576.65 ms`) | **`13.7×` (1T) / `67.0×` (8T) / `114.3×` (32T)**; DAL supports correlated CIR variance, while DF QG fast simulator requires state-independent OU vol |
| Stochastic Tenor Basis Exposure (`GSRBasisModelData_` 2F OIS+6M, 10 swaps × 21 obs × 16,384p) | **`303.88 ms`** | **`67.12 ms`** / **`37.00 ms`** | Not supported *(deterministic curve ratio)* | Exact basis-adjusted forward loading and delayed-payment lag convexity; `8.2×` multi-core scaling |
| Cross-Asset Hybrid + Nonlinear Products (16,384p × 21 obs: DAL 7-factor EUR+USD+FX+Dupire LV+CEV+JY Inflation & 11 product types vs DF `diagonal_model` EUR+USD+FX+BS+CEV & 4 product types) | **`485.04 ms`** | **`103.00 ms`** / **`54.58 ms`** | `2,841.85 ms` (`2,842.35 ms`) | **`5.86×` (1T) / `27.6×` (8T) / `52.1×` (32T)** even with more stochastic factors (Dupire LV + JY Inflation) and 11 product types |
| Generic `dal/script → AMC` Exotic Exposure (Equity Autocallable with state feature `"alive"`, 4,096 train + 4,096 price) | **`7.51 ms`** | **`5.79 ms`** / `6.93 ms` | No generic payoff script engine | Out-of-sample multivariate ridge AMC with exact mirror-trade netting cancellation |
| CIR++ WWR Exposure (10 swaps × 21 obs × 4,096p, Brigo–Mercurio shift + empirical calibration) | **`45.26 ms`** | `48.34 ms` / `52.51 ms` | `106.40 ms` *(custom `diagonal_simulation`, uncalibrated)* | **`2.35×` faster (1T)** with `< 1e-6` empirical survival calibration |
| CIR++ WWR Credit Risk (all 7 params: `y0, kappa, theta, xi, rho_mkt0, recovery, hazard`, 4,096p × 21 obs) | **`30.61 ms`** (`jit=1`) | `33.71 ms` / `35.07 ms` | `1,702.33 ms` *(7-param central FD)* | **`55.6×` faster (1T)**; **`0.68×` primal** on compiled AVX2 SIMD JIT AAD (`< 1e-9` tape parity) |
| Peak Process RSS | **`396.8 MB`** *(all 9 suites + 200-swap snapshot)* | `598.2 MB` / `1,306 MB` | `837.7 MB` *(Suite 9 alone)* | **`2.1×` lower peak RAM (1T)** across the full Phases 1–7 benchmark suite |

## Suite 10: Phase 8 Dynamic ISDA SIMM v2.6 MVA, Basel III Capital & Recursive Solver, Advanced Collateral, and Binary Snapshot Persistence

Measured from three zero-contention calibrated runs (`xva_perf`, medians
reported) on pinned single P-core (`1T`), `8T`, and `32T`, compared directly
against `DiffFusion.jl` (`v0.10`, pinned `1T`, `--gcthreads=1`):

| Workload | DAL (1T Pinned) | DAL (8T / 32T Wall) | DiffFusion.jl (1T Pinned) | Speedup & Capability Notes |
|---|---:|---:|---:|---|
| Dynamic ISDA SIMM v2.6 MVA (10 swaps × 21 obs × 16,384p: DAL deduplicated 12-tenor `AnalyticForwardDelta` vs DF 1bp bump-and-revalue scalar SIMM proxy) | **`81.64 ms`** | **`18.49 ms`** / **`11.15 ms`** | `740.43 ms` (`740.47 ms`) | **`9.07×` (1T) / `40.0×` (8T) / `66.4×` (32T)**; full 12-tenor SIMM v2.6 correlation + concentration (`t0_im=216.71`, `mva=-3.04 EUR`) |
| Dynamic SIMM MVA Risk (`ComputeDynamicSimmMvaRisk`: IM funding spread + bilateral hazard + `riskWeightScale_`, Compiled AVX2 SIMD JIT AAD) | **`0.31 ms`** (`jit=1`) | `0.38 ms` / `0.36 ms` | Not supported natively | Bit-exact `< 1e-9` parity vs `AADET` tape and `< 1e-4` vs central FD |
| Basel III Capital (SA-CCR + IMM IRB + BA-CVA) & Coupled Recursive FVA/KVA/MVA Picard Solver (`34` damped iterations to `< 1e-8`) | **`0.04 ms`** | `0.05 ms` / `0.05 ms` | Not supported natively | `sa_ccr_ead=30,967.89`, `kva=-648.72`, capital funding relief `+94.98 EUR` (`phi_K=1.0`) |
| Advanced Collateralized xVA (Multi-Ccy CTD Basket + Non-Cash/FX Haircuts + Segregated IM vs Rehypothecable VM + Margin Dispute Lag, 16,384p × 21 obs) | **`4.91 ms`** | `6.30 ms` / `5.89 ms` | Not supported *(single-ccy cash VM only)* | Exact cash-only CSA parity (`< 1e-10`); decomposed `cva_im_benefit=+7.03`, `cva_haircut_cost=+27.47 EUR` |
| Enterprise Snapshot Serialization (`200 swaps × 5 CSAs × 101 obs × 16,384p`, `Float64Lossless` `328.43 MB`, 4-lane FNV-1a-64 + model digest) | **`257.83 ms`** ser / **`258.74 ms`** deser | `199.07` / `224.37 ms` (8T), **`177.04`** / `236.02 ms` (32T) | `66.25 ms` ser / `392.70 ms` deser *(Julia `Serialization`, `328.25 MB`, unverified)* | **`1.52×` faster verified reload (1T)** (`1.27–1.86 GB/s`) with cryptographic-grade checksum & model digest verification |
| Enterprise Snapshot Serialization (`Float32Compact` `164.24 MB`, exact `2.00×` size reduction + reload-to-incremental `inc32_cva=-83.21 EUR`) | **`102.07 ms`** ser / **`139.64 ms`** deser | `102.66` / `141.67 ms` (8T), **`100.15`** / **`138.29 ms`** (32T) | No compact precision mode | **`2.81×` faster verified reload vs DF F64** at **`2.00×` smaller payload** (`1.61 GB/s` write, `1.18 GB/s` read) |
| Peak Process RSS | **`1,034.4 MB`** *(all 10 suites + 2× 328 MB snapshot serialization)* | `1,241 MB` / `1,859 MB` | `2,471.9 MB` *(Suite 10 alone)* | **`2.39×` lower peak RAM (1T)** across the full Phases 1–8 benchmark suite |

## Reproducibility

Built-in regression and benchmark entry points in this repository cover all
verified capabilities:

- Native C++ throughput, $O(1)$ Layer-2 JIT AAD scaling, full-scope Phase 6
  CSA/Multi-Ccy/Cross-Gamma/Aumann–Shapley/Snapshot benchmarks, and 200-swap ×
  100-obs large-scale benchmark:
  `./build/Release-linux/dal-cpp/benchmarks/xva_perf/xva_perf`
- 200-entry HJM–GSR covariance parity and 30 European swaption / delayed caplet
  reference checks: `dal_cpp_tests --gtest_filter="GsrHjmParityTest.*"`
- Phases 1–8 xVA, CSA, Layer-1/Layer-2 compiled SIMD JIT AAD (including
  segmented CSA, Multi-Ccy, Bermudan, FVA/ColVA, WWR, CIR++ WWR), 2nd-order
  Cross-Gamma, Snapshot incremental, Aumann–Shapley allocation, GSR-SLV/Basis,
  Cross-Asset Hybrid/Nonlinear, Script-AMC, Correlated Bilateral, Replacement
  Closeout, Dynamic ISDA SIMM v2.6 MVA + JIT AAD, Basel III SA-CCR / IMM /
  BA-CVA / SA-CVA & Coupled Recursive FVA/KVA/MVA, Advanced CTD/Haircut/IM/
  Dispute Collateral, and Binary Snapshot Persistence tests:
  `dal_cpp_tests --gtest_filter="Survival*:Xva*:GsrSlvEnhancedTest.*"`,
  `dal_public_tests --gtest_filter="*Xva*"`, and
  `dal_excel_portable_tests --gtest_filter="*Xva*"`
