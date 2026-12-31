# DAL vs DiffFusion.jl: xVA Numerical Accuracy and Performance Comparison

This benchmark note reports a six-suite head-to-head comparison between DAL's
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
| C++ toolchain | GCC 15.2.0 (`-std=c++17 -O3 -DNDEBUG`), native DAL compiled AVX2 SIMD JIT (`lanes = 4`) |
| Julia toolchain | Julia 1.10.10, `DiffFusion.jl` commit `dadfb68ed`, 1 thread (`--gcthreads=1`) |
| Timing protocol | Warmup excluded; pinned single P-core (`taskset -c 0`) measuring process CPU time (`CLOCK_PROCESS_CPUTIME_ID`) to remove OS scheduler preemption noise, plus unpinned reference timings where noted |
| Model alignment | 1F HJM ($a=0.03, \sigma=1.0\%$) and 2F HJM ($a=(0.03,0.30), \sigma=(1.0\%,0.9\%), \rho=-0.4$, `DiagonalScaling`) matched via piecewise-interval integration to DAL GSR ($\rho_D=-0.398794126869$), verified to $1.73\times 10^{-17}$ across all 200 bond log-price covariance entries |

All four AAD paths in DAL execute on the compiled SIMD JIT backend
(`AAD::Jit::RecordScope_` + `CompileWide()`), verified via `usedCompiledJit_`,
`XvaAadDiagnostics_`, and `AAD::SweepStatistics().jit_` increments, with
bit-exact parity against the `AADET` fallback.

## Executive Summary

| Suite | Workload | Numerical Finding | DAL (1T CPU) | DiffFusion.jl (1T CPU) | Speedup / Advantage |
|---|---|---|---:|---:|---|
| 1 | Section 6 netting (2 swaps, 16,384 paths × 98 dates) | Both match closed-form Black integral within `< 0.72 SE`; DAL `PrePayment` eliminates payment-jump bias | `457.0 ms` | `704.9–3,140.2 ms` | **`1.5×–6.9×` faster**; `71.7 MB` total RSS vs `51.4 MB` single-cube alloc |
| 2 | Section 7 bilateral CSA + MPOR + incremental CVA (16,384 paths) | Exact agreement at `TH=0` (`53.06` vs `53.41 EUR`); uncovers `+10.1%` hysteresis bug in DiffFusion `Collateral.jl` at `TH=5000` | `602.9 ms` (`610.6 ms` incr.) | `1,233.6–2,693.9 ms` (`~2×` for incr.) | **`2.0×–4.5×` faster** standalone; **`4.0×–8.8×` faster** incremental (`1.013×` single-pass) |
| 3a | 10-swap portfolio passive & CSA exposure (16,384 paths × 21 dates) | Passive CVA matches (`570.29` vs `570.43 EUR`, `0.025%`); DiffFusion understates CSA CVA by `-29.6%` (`249.68` vs `354.45 EUR`) | `427.5 ms` / `492.4 ms` | `530.6–1,148.9 ms` / `818.6–1,746.6 ms` | **`1.2×–3.5×` faster** |
| 3b | Layer-1 credit AAD (hazard & recovery deltas) | Matches analytic/FD hazard delta (`< 1e-10`); DiffFusion native `ForwardDiff` fails with `MethodError` | **`0.177 ms`** (AVX2 JIT) | Unsupported (`Float64(::Dual)`) | Native compiled JIT reverse AAD |
| 3c | Layer-2 market AAD (10 swaps, 4,096 paths × 21 dates, 40 curve knots) | Max central-FD relative error `5.68e-7`; **all 50 curve+vol+loading params** for CVA & DVA in one pass | **`52.45 ms`** ($O(1)$: `1.16×` over 4→40 knots) | **`60,945.9 ms`** (central FD, 40 curve knots only; `275.2 ms` for 1-date PV `ForwardDiff`) | **`1,162×` faster** than DiffFusion full CVA risk |
| 4 | Bermudan AMC exposure (1F 5NC2 & 2F 3NC1, 16,384 train + 16,384 price) | Both track exact backward-induction quadrature oracle; DAL matches 2F ATM to `-0.31 bp` | `52.0–113.9 ms` | `111.3–138.0 ms` (steady; `1,020 ms` GC spike) | **`1.25×–2.44×` faster** steady-state |
| 5 | Multi-currency 2-ccy EUR/USD FX forward (16,384 paths × 21 dates) | CVA agrees within `1.76` combined SE; DAL FX martingale error `6.4×` tighter (`2.84e-4` vs `1.81e-3`) | **`225.8 ms`** (`71.7 MB` RSS) | `2,355.7 ms` (`638.9 MB` RSS) | **`10.43×` faster**, **`8.9×` less peak RAM** |
| 6 | Enhanced GSR-SLV calibration (B1 opposing skews, B2 quartic wings) | B1 RMSE `7.25 / 6.14 bp` vs QG `10.06 / 8.26 bp`; B2 RMSE `1.12 / 1.64 bp` vs QG `5.40 / 2.62 bp` | **`1,352 ms`** (B1) / **`873 ms`** (B2) | `93,560 ms` (B1 cold) / `43,100 ms` (B2 warm) | **`2.5×–3.2×`** vs DAL FD; **`49×–69×` faster** & lower RMSE than DiffFusion QG |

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
| Single-thread runtime (`A+B`) | — | **`457.0 ms`** CPU (`457.1 ms` wall) | `704.9 ms` unpinned / `3,140.2 ms` pinned (GC) | — |

**Key findings:**
- Both libraries match the exact closed-form Black-call integral within `< 0.72`
  Monte Carlo standard errors (`92.9%` netting reduction).
- DiffFusion drops coupons when `pay_time <= obs_time` ($t^+$), introducing a
  `-3.50 EUR` payment-jump trapezoid understatement on the final interval; DAL
  supports both `PostPayment` ($t^+$) for cross-library parity and `PrePayment`
  ($t^-$, default) to preserve pre-settlement exposure.
- Because DAL streams 2,048-path chunks without allocating a full
  `16384 × 98 × 4` `ScenarioCube` (`51.38 MB` in DiffFusion), DAL avoids GC
  stop-the-world spikes and keeps total process RSS at `71.71 MB` across all
  six suites.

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
| True Incremental CVA (`A -> A+B` under CSA) | Base `A` / Comb `A+B` / $\Delta B$ | `301.69` / `84.18` / **`-217.51 ± 0.34`** | `299.56` / `92.70` / `-206.86` | DAL runs single-pass (`610.6 ms` vs `602.9 ms` standalone = `1.013×`) |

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

| Benchmark | DAL (1T CPU) | DiffFusion.jl (1T CPU) | Numerical Comparison |
|---|---:|---:|---|
| 10 swaps passive CVA (16,384 paths × 21 dates) | **`427.5 ms`** | `530.6 ms` unpinned / `1,148.9 ms` pinned | DAL `570.29` vs DiffFusion `570.43 EUR` (`0.025%`) |
| 10 swaps CSA (`TH=5000, MTA=1000, MPOR=0`) | **`492.4 ms`** | `818.6 ms` unpinned / `1,746.6 ms` pinned | DAL `354.45` vs DiffFusion `249.68 EUR` (`-29.6%` DiffFusion hysteresis under-reporting) |
| Layer-1 credit AAD (Sec 6 `dCVA/dλ`, cached EE) | **`0.177 ms`** (AVX2 JIT, `46.8 KB`, `lanes=4`) | Native `ForwardDiff` fails (`MethodError: Float64(::Dual)`); manual scalar `0.003 ms` | DAL `7,786.99` vs DiffFusion `7,855.62 EUR` (different RNG streams; `< 1e-10` vs same-profile FD) |

### 3.2 Layer-2 Market Risk: $O(1)$ Compiled SIMD JIT AAD vs $O(M)$ Scaling (4,096 Paths × 21 Dates)

| Curve Knots $M$ | DAL Active Params (Curve + $g$ + $H$) | DAL Compiled JIT AAD (Warm CPU / Compile) | DAL JIT Telemetry (`lanes`, `codeBytes`, `maxFdRelErr`) | DiffFusion 1-Date PV `ForwardDiff` (CPU) | DiffFusion Full 21-Date CVA Central FD (CPU / Wall) | Speedup (DAL JIT vs DF CVA FD) |
|---:|---:|---:|---|---:|---:|---:|
| 4 | 14 | **`45.25 ms`** (`4.75 ms`) | `lanes=4`, `131.9 KB`, `1.06e-8` | `67.93 ms` | `4,685.4 ms` (`4,688.8 ms`) | **`103.5×`** |
| 15 | 25 | **`61.38 ms`** (`5.87 ms`) | `lanes=4`, `131.8 KB`, `5.68e-7` | `115.41 ms` | `13,473.8 ms` (`13,946.9 ms`) | **`219.5×`** |
| 40 | 50 | **`52.45 ms`** (`7.48 ms`) | `lanes=4`, `129.9 KB`, `5.68e-7` | `275.23 ms` | `60,945.9 ms` (`78,712.9 ms`) | **`1,162.0×`** |
| **40 / 4 Ratio** | **3.57×** (10× curve) | **`1.16×`** (**$O(1)$**) | `jitSweepsDelta = 2` (CVA + DVA) | `4.05×` ($O(M)$) | **`13.01×`** ($O(M)$) | — |

DAL compiles the entire path propagation, conditional swap revaluation, netting,
and credit weighting graph into a single 4-wide AVX2 SIMD kernel (~130 KB of
native machine code) and hoists curve/model adjoint accumulation outside the
path loop. This computes **both CVA and DVA derivatives with respect to all 50
curve, volatility, and loading parameters simultaneously** in `52.45 ms` with
`5.68e-7` relative error against central finite differences.

---

## Suite 4: Bermudan Swaption AMC Exposure

16,384 Sobol training paths + 16,384 independent MRG32/pseudo pricing paths,
cubic polynomial basis (`degree = 3`), compared against an independent pure-Python
backward-induction Simpson quadrature oracle (`exp_a_ref.py`). Units: notional bp.

| Contract | Exact Quadrature Oracle PV (`EE(1Y)`) | DAL AMC Exposure PV / `EE(1Y)` / CPU ms | DiffFusion `BermudanSwaptionLeg` PV / `EE(1Y)` / CPU ms | DAL Speedup |
|---|---:|---:|---:|---:|
| 1F 5NC2 ATM (`t=2,3,4,5; T=6`) | `232.945` (`238.433`) | `228.01 ± 2.05` / `236.68` / **`113.9 ms`** | `233.11 ± 2.08` / `239.31` / `1,020.2 ms` *(GC)* | `8.96×` |
| 1F 5NC2 3.0% OTM | `102.992` (`105.496`) | `100.00 ± 1.33` / `104.82` / **`110.5 ms`** | `102.96 ± 1.34` / `106.36` / `138.0 ms` | **`1.25×`** |
| 2F 3NC1 ATM (`t=1,2; T=3`) | `79.709` | `79.40 ± 0.77` / — / **`52.0 ms`** | `80.45 ± 0.79` / — / `127.0 ms` | **`2.44×`** |
| 2F 3NC1 3.0% OTM | `21.341` | `20.97 ± 0.38` / — / **`55.6 ms`** | `21.49 ± 0.38` / — / `111.3 ms` | **`2.00×`** |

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
| Single-thread runtime (CPU / Wall) | **`225.8 ms`** (`248.2 ms`) | `2,355.7 ms` (`2,357.3 ms`) | **`10.43×` faster** |
| Peak Process RSS | **`71.71 MB`** *(all 6 suites)* | `638.85 MB` *(Suite 5 alone)* | **`8.9×` lower memory** |

---

## Suite 6: Enhanced GSR-SLV Smile Calibration (Compiled JIT AAD vs DiffFusion QG)

On the aligned 2F Gaussian backbone at 3Y expiry, two challenging smile regimes
test cross-tenor skew separation and nonlinear wings under Feller-condition
violation ($2\kappa < \eta^2$). Held-out validation runs on 8,192 independent
paths with half time-step refinement (`dt = 0.25`). Units: annualized normal
implied volatility bp.

| Regime | Model & Jacobian Method | In-Sample RMSE (bp) | Held-Out RMSE (bp) | Calibration Time (1T) | Speedup |
|---|---|---:|---:|---:|---|
| **B1**: Opposing cross-tenor skews (`3Y×1Y` `+15bp/100bp` vs `3Y×10Y` `-12bp/100bp`) | **DAL Enhanced GSR-SLV (Per-Factor Leverage, Compiled JIT AAD)** | **`7.252`** | **`6.136`** | **`1,352 ms`** CPU (`1,395 ms` wall) | **`3.17×`** vs DAL FD (`4,289 ms`); **`69×`** vs DF QG cold |
| B1 | DiffFusion `QuasiGaussianMultiFactorModel` (`ForwardDiff` LM, 2,048 paths) | `10.064` | `8.256` | `93,560 ms` *(incl. JIT)* | Higher RMSE (`+39%` in-sample, `+35%` held-out) |
| **B2**: Nonlinear quartic wing smile (`3Y×5Y`, `±150 bp`, Feller violation) | **DAL Enhanced GSR-SLV (`AndersenQE`, Compiled JIT AAD)** | **`1.120`** | **`1.641`** | **`873 ms`** CPU (`875 ms` wall) | **`2.55×`** vs DAL FD (`2,222 ms`); **`49.4×`** vs DF QG warm |
| B2 | DiffFusion `QuasiGaussianMultiFactorModel` (`ForwardDiff` LM, reg `0.02`) | `5.404` | `2.618` *(excl. `±150 bp`)* | `43,100 ms` *(warm)* | `4.8×` worse in-sample RMSE (single kink per factor) |

## Reproducibility

Built-in regression and benchmark entry points in this repository cover all
verified capabilities:

- Native C++ throughput and $O(1)$ Layer-2 JIT AAD benchmark:
  `./build/Release-linux/dal-cpp/benchmarks/xva_perf/xva_perf`
- 200-entry HJM–GSR covariance parity and 30 European swaption / delayed caplet
  reference checks: `dal_cpp_tests --gtest_filter="GsrHjmParityTest.*"`
- Phases 1–4 xVA, CSA, Layer-1/Layer-2 compiled JIT AAD, Bermudan AMC,
  multi-currency, and FVA/ColVA/MVA/KVA tests:
  `dal_cpp_tests --gtest_filter="Survival*:Xva*:GsrSlvEnhancedTest.*"`
