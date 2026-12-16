# Overnight futures

[`PreparedOvernightFuture_`](../../dal-cpp/dal/curve/overnightfuture.hpp)
prices a cash-settled contract from published fixings, overnight projections
and an optional convexity adjustment. Use `Arithmetic` for a day-weighted average or
`Compound` for the rate on a reinvested balance. The contract specifies
the complete observation schedule, settlement date, price convention and
position. The C++ example links to `DAL::cpp`.

## Settlement and units

For observation $i$, let $a_i$ be the year fraction of the complete rate
interval and $w_i$ the fraction inside the delivery period. The intervals
must be contiguous and cover delivery. A weekend or holiday can give one
observation several days of weight. Use ACT/360 or ACT/365F throughout.
For a projected observation use $r_i=(1/P_i-1)/a_i$, with forecast factor
$P_i$ over the complete interval. Write $d=\sum_i w_i$.

$$
r_{\rm avg}=\frac{\sum_i w_i r_i}{d},\qquad
r_{\rm cmp}=\frac{\prod_i(1+w_i r_i)-1}{d}.
$$

The returned `price_` is in points. The returned `margin_` is the
variation margin in contract currency for a single marking interval.

$$
Q=100(1-r+c),\qquad M=n V (Q-Q_{\rm ref}).
$$

Use positive contracts $n$ for a long position and negative contracts
for a short position. The multiplier $V$ is currency per full price
point per contract. Set the reference price to the trade price or
previous settlement, in the same points. No payment discount applies.
The optional adjustment $c$ uses decimal rate units and the existing
DAL futures sign convention. A positive 0.0001 adds 0.01 point. The
caller can supply it explicitly or let the Hull-White model calculate it.
It must be zero once all rates are known. The calculation covers one
mark, without an exchange rounding rule or a daily margin account.

## Bind the observations

Supply one `OvernightFutureObservation_` for each complete rate interval
with the precise publication timestamp. Publication can occur on the
following business day. The timestamps must increase and fall between
the respective rate starts and settlement. The immutable snapshot must
contain a rate for the specified index and timestamp after publication.
At publication a supplied rate takes effect, otherwise it still projects.
Before publication the rate projects even when the snapshot already
contains it. Provide a same-currency forecast curve covering every
unpublished interval, including any start before the valuation date.
The settlement date is live. Later dates are rejected.

```cpp
PreparedOvernightFuture_ future(spec, valuation, history);
const auto native = future.Evaluate(*curve);
const auto source = future.Export(*curve);
const auto archive = JSON::WriteString(*source);
const auto loaded = handle_cast<Script::ScriptProductData_>(JSON::ReadString(archive, false));
PreparedOvernightFutureScript_ script(future, *loaded);
const auto interpreted = script.Evaluate(*curve, false);
const auto compiled = script.Evaluate(*curve, true);
```

The exported Script Engine product binds `ONRATE0`, `ONRATE1`, and
subsequent rates in schedule order, plus `ADJUSTMENT`. It computes
`QUOTE` and pays `MARGIN` at settlement with unit numeraire. The export
contains a snapshot of these inputs. The replay adapter checks the
contract and payoff, then binds the rates and adjustment on every run.
Rebuild the prepared trade and adapter when valuation time or history
changes. A compatible archived script can be reused. Pass a
`Tape::DiscountCurve_<AAD::Number_>` to differentiate the forecast.
Known fixings are constants. A rate-node derivative times 0.0001 is the
first-order effect of a one basis point increase in that node.

## Hull-White convexity

Use one-factor Hull-White with constant mean reversion $a$ per year and
absolute short-rate volatility $\sigma$ in decimal units per square root
year. Both parameters must be finite and nonnegative. The forecast curve
sets the initial bond ratios. Model times use ACT/365F independently of
the contract basis. The calculation assumes a single Gaussian rate driver,
with no separate stochastic spread or publication-delay model.

```cpp
const OvernightFutureHullWhite_<double> model{.03, .0065};
const auto quote = future.EvaluateHullWhite(*curve, model);
const auto snapshot = future.ExportHullWhite(*curve, model);
const PreparedOvernightFutureScript_ replay(future, *snapshot);
const auto interpretedQuote = replay.EvaluateHullWhite(*curve, false, model);
const auto compiledQuote = replay.EvaluateHullWhite(*curve, true, model);
```

`adjustment_` is the deterministic rate minus the expected settlement
rate. A higher expected rate reduces the futures price. The exported
product stores the resulting adjustment and rates as a snapshot. Supply
the model again on replay to recompute them with the live curve. Both
script modes use the same payoff. Calling `Evaluate` instead binds the
explicit adjustment, which defaults to zero. The two adjustments never add.
Use `OvernightFutureHullWhite_<AAD::Number_>` with an active curve to
differentiate the quote or margin with respect to the curve, $a$ and $\sigma$.

### Observation weights and dependence

Only observations starting after the valuation date receive a stochastic
adjustment. An interval that has started but has no published fixing
retains its curve projection and curve risk. Its growth is held fixed
when averaging over future shocks. A published fixing has no curve risk.
With zero volatility or no future starts, the model adjustment is zero.

Write $B(t)=(1-e^{-at})/a$, with $B(t)=t$ at $a=0$. For a time slice
of length $h$ ending at a rate start, and time $l$ from that start to
the relevant maturity, the log adjustment divided by $\sigma^2$ is

$$
K(h,l)=B(l)\left(\frac{B(h)^2}{2}+B(l)\frac{1-e^{-2ah}}{2a}\right).
$$

The last fraction tends to $h$ at zero mean reversion. For an arithmetic
average, multiply each projected growth $1/P_i$ by
$\exp(\sigma^2 K(h,l))$ before converting to a rate. Here $h$ runs from
valuation to the observation start and $l$ spans the full rate interval.

For a compounded block, multiply the product of projected growth factors
by $\exp(\sigma^2\sum_i K(h_i,l_i))$. Each $h_i$ runs from the previous
start (initially valuation) to the current start, and $l_i$ extends to
the **end of the block**. This retains cross-observation covariance.
Multiply by any accrued growth before converting to the annualized
rate. For a clipped boundary, set $p=w_i/a_i$ and expand the factor
as $(1-p)+p/P_i$. Two clipped boundaries give at most four contiguous
blocks. Each uses its own maturity. A single interval is weighted once.

### Fit volatility and check quote risk

The [convexity example](../../dal-cpp/examples/curves/overnight_convexity/overnight_convexity.cpp)
uses a synthetic flat 3% GBP curve, 3% mean reversion and 65 observations
over 13 weeks starting five years ahead. It fits volatility to a compound
price of 96.93840092 points using the reloaded script. The result is
65 bp. The example holds the curve and mean reversion fixed.

```bash
cmake --build build/Release-linux --target overnight_convexity
ctest --test-dir build/Release-linux -R '^overnight_convexity$' -V
```

| Method     | Price in points | Adjustment in bp | Margin per bp of volatility in GBP |
|------------|-----------------|------------------|------------------------------------|
| Compound   | 96.93840092     | −5.035188        | −7.746926                          |
| Arithmetic | 96.95204307     | −4.772795        | −7.342770                          |

For two long contracts at GBP 2,500 per point, the arithmetic margin
sensitivity to the compound quote is GBP 4,739.1510 per price point.
The example divides the arithmetic margin derivative by the compound
price derivative with respect to volatility and checks the result by
refitting after a quote bump in each direction. This inversion requires
a nonzero compound price derivative.

## Run the settlement example

The [example](../../dal-cpp/examples/curves/overnight_future/overnight_future.cpp)
uses two synthetic USD contracts, each worth USD 2,500 per point. The
reference is 96 points. A published 3.6% fixing covers four days from
1 January 2027. The last day uses a 4% continuously compounded forecast
until the final 5.4% fixing is published. The program recovers the
forecast node from the projected price, checks both script execution
modes and compares the compiled AADET delta with a central difference.

```bash
cmake --build build/Release-linux --target overnight_future
ctest --test-dir build/Release-linux -R '^overnight_future$' -V
```

| Method | Projected points | Margin delta in USD/bp | Settlement points | Final margin in USD |
|---|---:|---:|---:|---:|
| Arithmetic | 96.330916 | −9.864095 | 96.040000 | 200.00 |
| Compound | 96.330600 | −9.868040 | 96.039568 | 197.84 |
