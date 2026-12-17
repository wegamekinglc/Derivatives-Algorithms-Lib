# Cross-currency swaps under a cash collateral agreement

Use the [core C++ example](../../dal-cpp/examples/curves/xccy_cash_collateral/xccy_cash_collateral.cpp)
to compare a USD/EUR swap collateralised in GBP with the same cash flows
collateralised in USD. The contract names a cash collateral agreement (CSA).
Both payment currencies use effective discount curves for that agreement.
The rates below are synthetic.

## Run the example

Enable `DAL_CPP_BUILD_EXAMPLES`. The example links to `DAL::cpp` and can
run with `DAL_BUILD_PUBLIC=OFF`.

```bash
cmake --build build/Release-linux --target xccy_cash_collateral
ctest --test-dir build/Release-linux -R '^xccy_cash_collateral$' -V
```

On 4 November 2026 the spot rate is 1.10 USD per EUR for exchange today.
The swap starts on 4 May 2027 with no initial exchange. It receives EUR
1 million and pays USD 1.1 million on 4 November 2027. Zero 3M USD and 6M
EUR forecast rates isolate the principal exchange. Discount rates are flat
and continuously compounded on ACT/365F.

| Cash CSA | USD / EUR rates | Forward USD/EUR | PV in USD | USD curve USD/bp | EUR curve USD/bp | Spot delta |
|---|---|---:|---:|---:|---:|---:|
| GBP | 4.00% / 2.50% | 1.1166243711 | 15972.520164 | +105.686838 | −107.284090 | 975309.912028 |
| USD | 4.20% / 3.00% | 1.1132795178 | 12733.328274 | +105.475676 | −106.749009 | 970445.533549 |

Both legs use the same CSA. The GBP case requires curves for USD payments
and EUR payments under GBP collateral. A GBP discount curve alone cannot
determine either value. For effective discount factors $D_d^C$ and $D_f^C$
at maturity under agreement $C$, the forward and domestic PV are

$$
F=S\frac{D_f^C}{D_d^C},\qquad
V=D_d^C(N_fF-N_d)=S N_f D_f^C-N_d D_d^C.
$$

The change of USD 3239.191890 comes from the two sets of discount curves.
The curve columns show the first-order change for an upward 1 bp move in
one rate. Spot delta is USD per unit of USD/EUR with all curves fixed.
The example verifies native and scripted PV against the formula and
differentiates the bytecode with AADET.

## Bind the agreement and curves

```cpp
const XccyCashCollateral_ csa(Ccy_("GBP"), "CSA1");
terms.cashCollateral_ = csa;
XccyCashCurveBook_<> book;
book.AddDiscount(csa, usdUnderGbp);
book.AddDiscount(csa, eurUnderGbp);
book.AddProjection(csa, PeriodLength_("3M"), usdForecast);
book.AddProjection(csa, PeriodLength_("6M"), eurForecast);
const auto market = book.Bind(csa, terms.pair_, valuation, 1.10);
const auto plan = BuildXccyCashflowPlan(start, end, terms);
const double pv = PriceXccyContract(plan, market, fixings, spread,
                                    terms.convention_.spreadOnForeignLeg_, true);
```

The [book](../../dal-cpp/dal/curve/xccycash.hpp) owns curve handles and
keys each block by collateral currency, agreement ID and payment currency.
Use uppercase ASCII letters, digits, underscores and hyphens in the ID.
The curve supplies its payment currency. Register its effective discount
curve first, then one projection per supported tenor. Use OIS selectors
and explicit projections on both legs. A fully observed leg needs no
forecast curve. Duplicate entries, missing live projections and mixed
agreements fail. A bound view borrows its blocks. Keep the book alive
and unchanged during valuation.

The same view works with `XccyFxForward`, `PriceXccyParSpread` and
`PriceXccyContract`. Use `XccyCashCurveBook_<AAD::Number_>` with active
curves and spot for risk. Selection of a currency or agreement is discrete.
Rebind and reprice to compare agreements.

In the [separate basis convention](pricing-calibration.md#market-and-fx-forward-convention),
the equivalent effective factors for domestic collateral are $D_d=P_d$
and $D_f=P_f/P_b$. Keep the forecast curves unchanged for this comparison.
Adding another basis curve to an effective market is rejected.

## Script execution

```cpp
const CrossCurrencySwap_ swap(today, start, end, spread, terms);
const auto source = NewXccyScriptInstrument(swap, {"swap", csa.Agreement()});
const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
const auto context = XccyCashScriptContext(csa, terms.pair_, valuation, snapshot);
const auto fast = PrepareCalibrationInstrument(restored, "Price", context);
const auto price = EvaluateXccyScript(fast, market);
const Script::PreparedXccyCashScript_ script(restored, context);
const auto payments = script.EvaluatePayments(market, true);
```

The `dal.xccy-cash/1` header stores the collateral currency and uses
the discount route for the agreement ID. Preparation checks the source,
context and frozen fixing snapshot. Fast evaluation supports `Price` and
`BasisSpread`. For individual discounted payments in domestic currency,
pass `false` for the interpreter or `true` for bytecode. All three paths
accept active inputs. Payment FX uses the payment-date forward even
when a reset on the same date has a published fixing.

An observed coupon remains in the price through its payment date, even
after the other leg settles. For example, suppose both principals settled
on 4 November 2027 and the only remaining payment is 184 days of EUR
interest at 2% on EUR 1 million, due 8 November. With the GBP agreement
above, its value on 5 November is
$1.10 \times 10^6 \times 0.02 \times (184/360) \times e^{-0.025(3/365)}$
or USD 11,242.134180. The EUR discount curve and spot still affect the
price. A par spread requires a remaining coupon on the leg bearing the
spread. After the last payment date, the price is zero and no par spread
is available.

This deterministic core C++ path accepts the [canonical XCCY script
geometry](../methodology/script_calibration_contract.md) for fixed,
resettable and mark-to-market notionals. It takes supplied effective curves.
The separate-basis calibration and Gaussian engines retain their domestic
collateral contracts. Named cash agreements have no dedicated Python or
Excel constructor. This example covers neither collateral choice nor
stochastic changes of agreement.
For a predetermined switch, see [scheduled changes of cash collateral](scheduled-collateral.md).
