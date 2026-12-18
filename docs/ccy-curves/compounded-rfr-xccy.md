# Cross-currency swaps with two compounded overnight legs

The [core C++ example](../../dal-cpp/examples/curves/xccy_rfr/xccy_rfr.cpp)
pays USD overnight interest plus 10 bp and receives EUR overnight interest.
It shows how a holiday on just one leg changes the daily factors, which
fixings are still forecasts, and how payment lags affect FX conversion.

## Cash flows

For a coupon on leg $i$, let $w_j$ be the compounding weight of observation
$j$ and $N_i$ the principal for that coupon. The coupon amount before direction
and currency conversion is

$$
N_i \left[\prod_j(1+w_j L_j)-1 + K_i\tau_i\right].
$$

Here $K_i$ is the decimal spread on the designated leg and zero on the
other. The spread accrues simply over the coupon fraction $\tau_i$.
For a forecast interval $[a,b]$ with day count fraction $\delta_j$,
use the index projection curve $Q_i$ to compute
$L_j=(1/Q_i(a,b)-1)/\delta_j$.

Specify spot $S$ in domestic currency per unit of foreign currency.
For a foreign amount $A$ payable on $P$, its domestic value is
$S D_f(t,P) A$. The script uses the payment-date forward
$F(t,P)=S D_f(t,P)/D_d(t,P)$ and discounts the converted amount
by $D_d(t,P)$. Both curves are effective discounts under the same
[cash agreement](cash-collateral.md), which may include
[scheduled changes](scheduled-collateral.md).

## Observation conventions

Choose `observation_` independently on each leg. The [OIS rules](compounded-ois.md)
use business days on that leg's calendar. Keep the coupon spread accrual
on the original coupon dates in every mode.

| Mode | Rate interval | Compounding weight |
|---|---|---|
| `None` | Current business interval | Current interval |
| `Lookback` | Move back by the specified business days | Current interval |
| `ObservationShift` | Move back by the specified business days | Shifted interval |
| `Lockout` | Reuse the last rate before the lockout for the final intervals of each coupon | Current interval |

Use a positive lookback for the two shifting modes or a positive lockout
shorter than every coupon's observation count. Set unused counts to zero.
Supply earlier fixings when a shifted observation precedes the trade start.

## Domestic principal resets

The foreign notional $N_f$ stays fixed. The domestic notional in the first
period comes from the trade. For each subsequent period $k$ beginning on
$B_k$, supply the FX fixing timestamp $u_k$ in `fxFixingTimes_`. There is
one timestamp per interior domestic boundary, in increasing order. Its
date must be on or before the boundary. Supply resolved dates from the FX
calendar, including any fixing lag.

| `notionalMode_` | Domestic coupon and final principal | Net reset payment |
|---|---|---|
| `FIXED` | Original notional, empty FX schedule | None |
| `RESETTABLE` | $N_k=N_f X(u_k)$ | None |
| `MARK_TO_MARKET` | $N_k=N_f X(u_k)$ | On each $B_k$ |

$X$ is domestic currency per unit of foreign currency. For a future fixing
use the forward to the **fixing date**. Use `FxIndexName(swap.Pair())` as
the history key, for example `FX[EUR/USD]` for USD per EUR. The timestamp
policy is the same as for overnight observations. A past reset fixing
remains necessary while a lagged coupon, net reset payment or final
exchange still uses it. The domestic interest payer receives
$N_k-N_{k-1}$ on the reset date. The receiver has the opposite sign.
Initial and final exchanges remain independent switches.

The generated script expresses resets with `FIX(FX[EUR/USD],date)` and
converts foreign payments with `SPOT()` at their own payment dates.
Projected reset notionals carry spot and discount risk into coupons,
principal and the spread sensitivity. Published fixings are constants.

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

- Supply positive initial notionals and explicit business-day boundaries.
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
- Ordinary fixed swaps use `dal.xccy-rfr/1`. Swaps with observation
  conventions or FX resets use `dal.xccy-rfr/2`, which records both
  observation rules, the notional mode and exact FX timestamps as dates
  and fractions of a day. Loading regenerates and verifies the statements.
  Supply a fresh market and fixing snapshot for replay.
  The fast path evaluates the resolved schedule directly. The interpreter
  and bytecode evaluate the generated `PAYS` statements.
- Use `AAD::Number_` for the curves and spot inside a recording. Pass an
  active spread as the last argument of `Evaluate` to include its risk.

## Fixed principal example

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

## Reset example

The [reset example](../../dal-cpp/examples/curves/xccy_rfr_reset/xccy_rfr_reset.cpp)
uses the same market and extends the trade to 22 January. Coupon boundaries
are 8, 13, 18 and 22 January. The 12 January FX fixing at 10:00 is known
at 10:30, while both 11:00 interest rates still project. A fixing of 1.09
reduces USD principal from 1,100,000 to 1,090,000, so the USD payer pays
10,000 on 13 January. The 15 January forward implies USD principal of
1,100,135.624799 and a receipt of 10,135.624799 on 18 January.
The final principal exchanges on 22 January, with interest paid on 25 and
26 January.

```bash
cmake --build build/Release-linux --target xccy_rfr_reset
ctest --test-dir build/Release-linux -R '^xccy_rfr_reset$' -V
```

The example prints individual discounted payments, then reprices with
one business day of lookback, shift or lockout on both legs. Rates on
7 January are 3.10% for USD and 1.70% for EUR. In the first USD coupon,
lookback applies the 7 and 8 January rates for four and one days respectively.
Observation shift weights the same rates by one and four days. Lockout
uses the 8 January rate for both intervals.

| Mode | PV in USD | Par spread in bp | AADET spot delta in USD per unit |
|---|---:|---:|---:|
| Ordinary | −339.954642 | −69.786508 | 1,000,200.033562 |
| Lookback | −288.739264 | −57.766386 | 1,000,167.699411 |
| Observation shift | −330.881750 | −67.657122 | 999,926.823947 |
| Lockout | −328.444308 | −67.085061 | 1,000,187.152851 |

The forecast and discount curves are supplied directly. These risks
hold the other market inputs fixed and exclude quote recalibration.
For sensitivities to the par spreads used to build the foreign curve, see
[RFR calibration and quote risk](rfr-calibration.md).
