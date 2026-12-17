# Discounting with a single noncash collateral asset

Use `Dal::Tape::AssetCollateralCurve_<>` to value payments in the currency of a
collateral agreement that specifies one reusable asset. The agreement fixes the
asset and collateral ratio for the entire valuation horizon. Both rate curves
are supplied by the caller. For cash collateral across currencies, see
[named cash agreements](../ccy-curves/cash-collateral.md).

## What accrues on each balance

Let $V$ be the contract value. The collateral amount is $\alpha V$ and accrues
at the asset's collateral rate $c_A$. The direct contractual payment accrues
on $V$ at $c_*$. For deterministic rates the effective rate and discount factor
are

$$
c_{\mathrm{eff}}(t) = \alpha c_A(t) + c_*(t), \qquad
D(s,t) = \exp\left(\alpha\log D_A(s,t) + \log D_*(s,t)\right).
$$

Each input factor discounts over the same interval, so the two curves may
have different knots. The identification of the two balances follows
Marc Henrard, *Interest Rate Modelling in the Multi-Curve Framework*, second
edition, §2.4.6–2.4.7, equation (2.15).

- Use the asset's **collateral rate** for $c_A$. Its price return, bond yield
  and the holder's funding rate describe different cash flows.
- Supply the net direct rate separately. Include any contractual funding
  adjustment exactly once. Use an explicit zero curve when no direct amount
  accrues.
- Enter the ratio directly, for example 1.05 for collateral worth 105% of
  contract value. Converting a haircut quote requires its quotation convention.

## Price and replay a payment

The [C++ example](../../dal-cpp/examples/curves/asset_collateral/asset_collateral.cpp)
receives USD 1,000,000 on 4 November 2027. It values the payment on
4 November 2026 using ACT/365F and continuous annual rates. The script fixes
the amount on day 90 with `pay PAYS 1000000 ON 2027-11-04`.
The Script Engine multiplies the event-to-payment factor by the
valuation-to-event factor. A fixed, unsettled amount remains payable through
its settlement date. See [payment dates](../methodology/script_engine.md#retained-observations-and-payment-dates).

```cpp
// assetRate and directRate are handles to USD discount curves.
const Dal::AssetCollateral_ terms(Dal::Ccy_("USD"), "CSA1", "UST", 1.05);
const Dal::Tape::AssetCollateralCurve_<> effective("effective", terms, assetRate, directRate);
const double pv = 1.e6 * effective(today, payment);
const Dal::Script::AssetCollateralScript_ trade("trade", terms, source);
Dal::Script::ScriptValuationSettings_ settings;
settings.evaluationDate_ = today;
const Dal::Script::PreparedAssetCollateralScript_ script(trade, effective, settings);
const double tree = script.Price(false);
const double bytecode = script.Price(true);
```

`AssetCollateralScript_` archives the source and terms through `Dal::JSON`.
The market is separate. A passive curve can be archived when both inputs are
serializable. Preparation requires a valuation date and matching currency,
agreement ID, asset ID and ratio. IDs use uppercase ASCII letters, digits,
underscores or hyphens. The ratio must be finite and nonnegative. Both
same-currency curves are required even at zero collateral.

`Price(compiled)` reuses the prepared discount factors.
`Price(otherCurve, compiled)` rebuilds the factors for the same terms and
leaves the original scenario unchanged. Construct a new trade and prepare it
again to change the contractual ratio. This C++ adapter supports deterministic
payments. Live index projections, exercise, stochastic rates and a choice
among eligible assets are outside its scope.

## Check the risk

Build and run the example in a Linux Release build with core examples enabled.

```bash
cmake --build build/Release-linux --target asset_collateral
build/Release-linux/dal-cpp/examples/curves/asset_collateral/asset_collateral
```

With $c_A=3\%$ and $c_*=0.4\%$, the two rate columns show first-order USD
changes for a parallel +1 bp move. The last column is USD per unit of ratio.

| Ratio | Effective rate | PV (USD) | Asset (USD/bp) | Direct (USD/bp) | Ratio derivative |
|---:|---:|---:|---:|---:|---:|
| 0 | 0.40% | 996,007.99 | 0.00 | −99.60 | −29,880.24 |
| 1 | 3.40% | 966,571.50 | −96.66 | −96.66 | −28,997.15 |
| 1.05 | 3.55% | 965,122.73 | −101.34 | −96.51 | −28,953.68 |

For AADET, register the two rates and ratio in one recording. Build the
active input curves and pass the ratio as the fifth constructor argument to
`Tape::AssetCollateralCurve_<AAD::Number_>`. Its value must match the
agreement. Omitting the fifth argument holds the ratio constant.
Differentiate the result of `script.Price(activeCurve, true)` with a unit
adjoint. For this one-year example, the rate derivatives are $-\alpha V$
and $-V$, and the ratio derivative is $-c_A V$. At zero collateral the asset
rate sensitivity vanishes while the right derivative in the ratio remains
nonzero. These are sensitivities to the supplied inputs, before any
quote recalibration.
