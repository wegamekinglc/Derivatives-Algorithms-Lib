# Cross-currency swaps with two compounded overnight legs

The [core C++ example](../../dal-cpp/examples/curves/xccy_rfr/xccy_rfr.cpp)
pays USD overnight interest plus 10 bp and receives EUR overnight interest.
It shows how a holiday on just one leg changes the daily factors, which
fixings are still forecasts, and how payment lags affect FX conversion.

## Cash flows

For a coupon on leg $i$, let $w_j$ be the day count fraction between two
successive business dates on that leg. The coupon amount before direction
and currency conversion is

$$
N_i \left[\prod_j(1+w_j L_j)-1 + K_i\tau_i\right].
$$

Here $K_i$ is the decimal spread on the designated leg and zero on the
other. The spread accrues simply over the coupon fraction $\tau_i$.
For a forecast interval $[a,b]$, use the index projection curve $Q_i$
to compute $L_j=(1/Q_i(a,b)-1)/w_j$.

Specify spot $S$ in domestic currency per unit of foreign currency.
For a foreign amount $A$ payable on $P$, its domestic value is
$S D_f(t,P) A$. The script uses the payment-date forward
$F(t,P)=S D_f(t,P)/D_d(t,P)$ and discounts the converted amount
by $D_d(t,P)$. Both curves are effective discounts under the same
[cash agreement](cash-collateral.md), which may include
[scheduled changes](scheduled-collateral.md).

## Prepare and reprice

Use [the contract and market types](../../dal-cpp/dal/curve/xccyrfr.hpp)
and [the script interface](../../dal-cpp/dal/script/xccyrfr.hpp).

```cpp
const auto json = Script::DumpXccyRfrScriptJson(swap);
const PreparedXccyRfr_ fast(Script::LoadXccyRfrScriptJson(json), valuation, history);
const Script::PreparedXccyRfrScript_ script(fast);
const auto price = fast.Evaluate(market);
const auto tree = script.Evaluate(market, false);
const auto bytecode = script.Evaluate(market, true);
const auto par = price.ParSpread();
```

- Supply fixed positive notionals and explicit business-day boundaries.
  The legs share start and maturity. Intermediate coupon dates, resolved
  calendars, publication times, ACT/360 or ACT/365F bases and nonnegative
  payment lags can differ. Each lag counts business days on its own leg.
  Optional principal exchanges take place on the common start and maturity
  dates. The initial principal has the opposite sign to interest.
- By default the swap pays the domestic spread leg. Set
  `spreadOnForeignLeg_` to move the spread or `receiveNonSpreadPaySpread_`
  to false to reverse all signs. Each result payment carries its original
  currency and its signed, discounted amount in domestic currency.
- `Observations(currency)` exposes each interval, weight and fixing time.
  Use one clock for both indices. Before publication, even a supplied value
  is ignored. At publication use an exact fixing if present, otherwise
  project. After publication an exact fixing is mandatory for a live coupon.
  Payments remain live throughout their payment date. A fully settled
  swap has zero PV. A par spread needs a live spread coupon.
- Bind `XccyRfrMarket_` to a cash book and supply the overnight projection
  curves by the two distinct fixing keys. A fully observed leg needs no
  projection. Keep the cash book alive while using its view. Rebuild the
  prepared objects when the valuation timestamp or fixing snapshot changes.
- The `dal.xccy-rfr/1` archive contains the terms and generated payment
  statements. Loading regenerates and checks the source, including its
  daily `FIX` calls. Supply a fresh market and fixing snapshot for replay.
  The fast path evaluates the resolved schedule directly. The interpreter
  and bytecode evaluate the generated `PAYS` statements.
- Use `AAD::Number_` for the curves and spot inside a recording. Pass an
  active spread as the last argument of `Evaluate` to include its risk.
  The fixed-notional product uses ordinary compounding with supplied curves.
  FX resets, shifted observation periods and quote recalibration are outside
  this interface.

## Run the example

With core examples enabled, run from the repository root.

```bash
cmake --build build/Release-linux --target xccy_rfr
ctest --test-dir build/Release-linux -R '^xccy_rfr$' -V
```

The synthetic accrual period is 8–13 January 2027. Only USD observes
Monday 11 January as a holiday. Friday's USD fixing of 3.60% covers four
days. The EUR leg uses 1.80% for three days and 2.20% for Monday.
At 10:30 on Tuesday, both 11:00 fixings still project. Both legs use
ACT/360. Continuous ACT/365F projection rates are 4.50% and 2.70%.
The GBP agreement gives USD and EUR discount rates of 4.00% and 2.50%.
Spot is 1.10 USD per EUR. This example exchanges interest only.

| Leg | Notional | Payment | PV in USD |
|---|---:|---|---:|
| Pay USD | 1,100,000 | 14 Jan | −590.827316 |
| Receive EUR | 1,000,000 | 15 Jan | +313.557921 |

The net PV is **−277.269394 USD**. The par spread on the USD leg is
**−171.525204 bp**. The AADET changes for a +1 bp move are
+0.000324 and −0.000258 USD for the USD and EUR discount rates,
−0.301462 and +0.301394 USD for the forecasts, and −1.527443 USD for
the spread. Spot delta is +285.052656 USD per unit of USD/EUR.
