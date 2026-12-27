# Core C++ Examples

Examples are grouped by their primary purpose. Every program uses core DAL APIs
and links `DAL::cpp` (or its legacy `dal_library` alias). Public-facade examples
have their own [catalog](../../dal-public/README.md#examples) and build option.

AAD examples use the [native engine selection](../../docs/methodology/aad/engines.md).
Native JIT requires Linux or Windows x86-64, AVX2 and executable memory.
The `aad` program prints the engine that ran its reverse sweeps.

## Comparing first-order Monte Carlo

Run `european_mc` to see the difference between script compilation and AAD
engine selection. Its first table keeps the raw tree and compiled scripts
with the same five first derivatives at each path count. The raw API preserves
collector order, which precludes whole-path compilation. The second table
uses `ScriptProductData_` so that both engines prepare the same compiled
contract on every call.

[The comparison helper](mccomparison.hpp) explicitly requests AADET and JIT,
warms each once, alternates which runs first for four rounds and reports
median wall time. Timing includes preparation, simulation, differentiation
and any policy training. It checks PV and every first derivative against
AADET. A speed ratio appears only for a JIT path kernel with nonzero code
size and no fallback. Small cases can favor AADET. Curvature and other
risk requests retain separate results. Run `lsmc_second_order both --first-order`
and read the `Execution` column for the Black–Scholes put and GSR swaption.
It shows the generated kernel size or the reason for fallback when available.

`DAL_AAD_ENGINE` controls requests that use the process default. The explicit
pairs always run both requests. These commands exercise both defaults
after building the example targets.

```bash
DAL_AAD_ENGINE=JIT ctest --test-dir build/Release-linux -L examples --output-on-failure
DAL_AAD_ENGINE=AADET ctest --test-dir build/Release-linux -L examples --output-on-failure
```

## Products

Structured payoffs and their script representation, pricing and sensitivities.

| Program                                                  | Build target                  | Shows                                                                |
|----------------------------------------------------------|-------------------------------|----------------------------------------------------------------------|
| [autocallables](products/autocallables/)                 | `autocallables` (builds ten)  | Ten structures with double prices, AAD Greeks and selected second-order risk |
| [average_option_script](products/average_option_script/) | `average_option_script`       | Arithmetic-average call: conditional quadrature, Monte Carlo and AAD |
| [basket_mc](products/basket_mc/)                         | `basket_mc`                   | Two-asset basket call and a conditional Black reference              |
| [fixing_window](products/fixing_window/)                 | `fixing_window`               | Scheduled extrema, collars and a missing daily observation           |
| [bermudan_swaption](products/bermudan_swaption/)         | `bermudan_swaption`            | Physically settled European and Bermudan payer swaptions under GSR    |
| [digital](products/digital/)                             | `digital`                     | Digital option pricing and sensitivities                             |
| [script](products/script/)                               | `script`                      | Scripted product definition and evaluation                           |
| [script_settings](products/script_settings/)             | `dal_script_settings_example` | Contract settings, historical fixings and owning diagnostics         |
| [script_tree](products/script_tree/)                     | `script_tree`                 | Barrier-product syntax trees in Unicode and ASCII                    |
| [snowball](products/snowball/)                           | `snowball`                    | Snowball autocallable pricing and Greeks                             |
| [uoc](products/uoc/)                                     | `uoc`                         | Up-and-out call pricing and Greeks                                   |

The swaption comparison uses a common swap maturity and strike. The European
holder can enter the two-year swap on the first date. The Bermudan holder can
also wait one year and enter the remaining one-year swap. The example compares
the hard-exercise PVs and reports first and second AAD derivatives with respect
to strike and GSR volatility, using smoothed exercise and frozen regression
coefficients. For these swaps, the frozen exercise weights stay fixed under
strike changes, so the linear fixed coupons give zero strike curvature.

## Curves

Yield-curve construction, interpolation, calibration and risk, including cross-currency workflows.

| Program                                                                | Build target                    | Shows                                                                     |
|------------------------------------------------------------------------|---------------------------------|---------------------------------------------------------------------------|
| [curve_calibration](curves/curve_calibration/)                         | `curve_calibration`             | Single- and multi-curve construction and instrument repricing             |
| [compounded_ois](curves/compounded_ois/)                               | `compounded_ois`                | Four modes, same-source calibration, Price/ParRate, AAD/FD and quote DV01 |
| [ois_trade_script](curves/ois_trade_script/)                           | `ois_trade_script`              | Convert an OIS with a holiday and a published fixing, verify AAD deltas   |
| [euribor3m_curve](curves/euribor3m_curve/)                             | `euribor3m_curve`               | Euribor 3M curve construction                                             |
| [interpolate_curve](curves/interpolate_curve/)                         | `interpolate_curve`             | Compare log-discount interpolation schemes                                |
| [joint_multi_curve_calibration](curves/joint_multi_curve_calibration/) | `joint_multi_curve_calibration` | Joint multi-curve calibration                                             |
| [joint_basis_script](curves/joint_basis_script/)                       | `joint_basis_script`            | Joint tenor-basis calibration and quote DV01 against staged script refits  |
| [nanoql_multi_curve](curves/nanoql_multi_curve/)                       | `nanoql_multi_curve`            | €STR discounting and Euribor 6M forecasting                               |
| [overnight_future](curves/overnight_future/)                           | `overnight_future`              | Average and compounded settlement, script margin and AAD risk             |
| [overnight_convexity](curves/overnight_convexity/)                     | `overnight_convexity`           | Hull-White futures convexity, script volatility fit and AAD quote risk    |
| [quote_risk](curves/quote_risk/)                                       | `quote_risk`                    | Single-curve quote risk and coordinate reporting                          |
| [strict_curve_routing](curves/strict_curve_routing/)                   | `strict_curve_routing`          | Explicit USD and EUR routes, script par spread and native AAD             |
| [term_projection_keys](curves/term_projection_keys/)                   | `term_projection_keys`          | Two USD 3M indices, collateral agreements, script pricing and quote DV01   |
| [meeting_turns](curves/meeting_turns/)                                 | `meeting_turns`                 | Meeting dates, year-end spreads and scripted AAD parameter risk           |
| [meeting_turn_fit](curves/meeting_turn_fit/)                           | `meeting_turn_fit`              | Joint fit of meeting dates and temporary spreads with AAD quote risk      |
| [rate_portfolio_pnl](curves/rate_portfolio_pnl/)                       | `rate_portfolio_pnl`            | Two closing marks, settlement cash and AAD quote attribution              |
| [ccp_basis](curves/ccp_basis/)                                         | `ccp_basis`                     | Clearing basis, funding of initial margin and scripted AAD risk           |
| [quote_hedge](curves/quote_hedge/)                                     | `quote_hedge`                   | Bounded hedge quantities and residual DV01 from scripted coupons          |
| [underdetermined](curves/underdetermined/)                             | `underdetermined`               | Yield-curve calibration with underdetermined search                       |
| [asset_collateral](curves/asset_collateral/)                           | `asset_collateral`              | Single-asset collateral, delayed script payments and AAD sensitivities    |
| [xccy_cash_collateral](curves/xccy_cash_collateral/)                   | `xccy_cash_collateral`          | Compare GBP and USD collateral with script payments and AAD deltas      |
| [xccy_cash_switch](curves/xccy_cash_switch/)                           | `xccy_cash_switch`              | Scheduled collateral changes, FX forwards and four AAD curve risks        |
| [xccy_rfr](curves/xccy_rfr/)                                           | `xccy_rfr`                      | Two overnight calendars, payment-date FX and scripted AAD sensitivities   |
| [xccy_rfr_reset](curves/xccy_rfr_reset/)                               | `xccy_rfr_reset`                | FX resets, overnight observation weights and AAD spot and spread risk   |
| [xccy_rfr_calibration](curves/xccy_rfr_calibration/)                   | `xccy_rfr_calibration`          | Fit foreign discounts and compare AAD quote risk with bump and refit   |
| [xccy_curve_calibration](curves/xccy_curve_calibration/)               | `xccy_curve_calibration`        | Staged cross-currency basis calibration                                   |
| [xccy_mtm_calibration](curves/xccy_mtm_calibration/)                   | `xccy_mtm_calibration`          | Joint domestic, foreign and resettable cross-currency calibration         |
| [xccy_mtm_principal](curves/xccy_mtm_principal/)                       | `xccy_mtm_principal`            | Rolling principal exchanges and native versus script PV                  |
| [xccy_reset_pricing](curves/xccy_reset_pricing/)                       | `xccy_reset_pricing`            | Reset-aware cross-currency swap pricing                                   |
| [yield_curve_jacobian](curves/yield_curve_jacobian/)                   | `yield_curve_jacobian`          | Compare analytic and finite-difference curve Jacobians                    |

`nanoql_multi_curve` uses DAL's natural-cubic log-discount interpolation to
reproduce the published spot and forward payer swap values under the 0.762% and
0.900% five-year quotes. [NanoQL multi-curve example](https://nanoql.org/docs/rates/multi-curve.html)

## Models

The [market F/D workflow](models/market_iv_local_vol/) builds as
`dal_market_iv_local_vol_example`, links only core, and is registered with CTest
and installed under `bin`. It prints fit residuals, identities, vanilla prices,
forward/DF checks and preparation counters. This specialized model is price-only;
second-order MC examples use other supported models. It builds with public and bindings off.

Complex model construction, calibration and pricing with GSR, SLV and hybrid composition.

| Program                                                       | Build target                | Shows                                                            |
|---------------------------------------------------------------|-----------------------------|------------------------------------------------------------------|
| [dupire_quote_second_order](models/dupire_quote_second_order/) | `dupire_quote_second_order` | Fixed-plan European call PV, quote Vega, Volga and HVPs           |
| [gsr_slv_calibration](models/gsr_slv_calibration/)              | `gsr_slv_calibration`       | Multi-factor GSR and stochastic-local-volatility calibration     |
| [gsr_swap_swaption](models/gsr_swap_swaption/)                  | `gsr_swap_swaption`         | GSR swap and swaption pricing                                    |
| [gsr_tenor_basis](models/gsr_tenor_basis/)                    | `gsr_tenor_basis`           | Stochastic tenor spreads, a variance quote and AAD risk          |
| [hybrid_script](models/hybrid_script/)                         | `dal_hybrid_script_example` | Hybrid model composition with scripted rate and exercise payoffs |

## Methods

Numerical methods and comparison results: Monte Carlo, PDEs, AAD, sampling and parallel execution. The Excel writer supports exporting numerical results.

| Program                                                     | Build target              | Shows                                                                         |
|-------------------------------------------------------------|---------------------------|-------------------------------------------------------------------------------|
| [aad](methods/aad/)                                         | `aad`                     | Native AAD and analytic Black Greeks                                          |
| [aad_financial](methods/aad_financial/)                     | `aad_financial`           | Weighted/blocked risk, shared portfolios and selected MC second-order risk |
| [aad_operators](methods/aad_operators/)                     | `aad_operators`           | Recorded solves and roots, structural Jacobians and HVPs                      |
| [aad_second_order](methods/aad_second_order/)               | `aad_second_order`         | Single-direction Volga and shared Black–Scholes Gamma, Vanna, Volga and HVPs |
| [lsmc_second_order](methods/lsmc_second_order/)             | `lsmc_second_order`        | Frozen-policy second-order risk for a Bermudan put and swaption               |
| [american_put_mc](methods/american_put_mc/)                 | `american_put_mc`         | Compare LSMC early exercise with European and PDE references                  |
| [concurrency](methods/concurrency/)                         | `concurrency`             | Compare serial and parallel execution                                         |
| [european_aad_fd](methods/european_aad_fd/)                 | `european_aad_fd`         | Fixed-grid PDE risk with native AAD                                           |
| [european_fd](methods/european_fd/)                         | `european_fd`             | Compare explicit, Crank-Nicolson and implicit PDE schemes                     |
| [early_exercise_pde_risk](methods/early_exercise_pde_risk/) | `early_exercise_pde_risk` | Owning Bermudan/American finite-scale risk and boundary PARTIAL               |
| [european_mc](methods/european_mc/)                         | `european_mc`             | Monte Carlo pricing and Greek estimators                                      |
| [excelwriter](methods/excelwriter/)                         | `excelwriter`             | Export numerical results to Excel (MSVC and Office only)                      |
| [fix_mc](methods/fix_mc/)                                   | `fix_mc`                  | Monte Carlo scenarios with historical and simulated fixings                   |
| [pde_second_order](methods/pde_second_order/)               | `pde_second_order`        | Compare AAD, finite differences and exact European call Greeks              |
| [sobol](methods/sobol/)                                     | `sobol`                   | Sobol quasi-random sampling                                                   |
| [vanilla](methods/vanilla/)                                 | `vanilla`                 | Compare analytic and Monte Carlo prices, Delta, Vega, Gamma and Volga        |

The second-order PDE example rolls back a European call price and its first
two volatility derivatives on a fixed log-moneyness grid. Each time step uses
the same tridiagonal factors for all three solves, and the rollback stores two
time layers. Native AAD differentiates the final cubic interpolation to
combine spot and volatility risk. Centered bumps reprice the same mesh.
The output compares PV and all five Greeks from the PDE, finite differences,
and the Black–Scholes formula.

Run `pde_second_order` for 1,281 spatial nodes and 200 time intervals,
`pde_second_order --wide` for 2,561 nodes and 200 intervals, or
`pde_second_order --refined` for 2,561 nodes and 800 intervals.

## Build and run

From the workspace root, enable core examples with the public component disabled:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux -DDAL_BUILD_PUBLIC=OFF -DDAL_BUILD_EXCEL_PORTABLE_TESTS=OFF -DDAL_CPP_BUILD_EXAMPLES=ON
cmake --build build/Release-linux --target bermudan_swaption pde_second_order -j 4
ctest --test-dir build/Release-linux -R '^(bermudan_swaption|pde_second_order(_wide|_refined)?)$' --output-on-failure
```

Source directories follow `dal-cpp/examples/<category>/<program>/`. Target names,
CTest names and installed program names are independent of that source layout.
For example, the single-configuration Linux build places the Snowball executable
at `build/Release-linux/dal-cpp/examples/products/snowball/snowball`; installation
places it in `bin/snowball`. Multi-configuration generators also add the build
configuration, such as `Release`, to the executable directory. CTest resolves the
correct target location automatically.

See [second-order AAD and Dupire quote Greeks](../../docs/methodology/aad/examples.md#pointwise-second-order-aad-and-dupire-quote-greeks)
for a core-only build and the input and output conventions of those two examples.

Run the two uninstalled executables `dal_script_settings_example` and
`dal_hybrid_script_example` through their CTest entries `ScriptSettingsExample`
and `HybridScriptExample`, respectively.

`european_mc` keeps its `examples_slow` label. `excelwriter` requires MSVC and
Microsoft Office type libraries and is excluded from automatic smoke tests because
it starts a live Excel COM instance. The other examples keep the `examples` label;
UOC's output and invalid-argument checks remain registered with the UOC target.

Shared `aadreport.hpp` and `floatformat.hpp` stay at the examples root. Numerical
algorithms live in the library; the examples illustrate their use. See the
[native AAD workflows](../../docs/methodology/aad/examples.md), [installation guide](../../docs/installation.md)
and [methodology index](../../docs/README.md#quantitative-methods) for details.
