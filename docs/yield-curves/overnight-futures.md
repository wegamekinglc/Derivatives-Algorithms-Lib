# Overnight futures

[`PreparedOvernightFuture_`](../../dal-cpp/dal/curve/overnightfuture.hpp)
prices a cash-settled contract from published fixings and deterministic
overnight projections. Use `Arithmetic` for a day-weighted average or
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
caller supplies it explicitly and it must be zero once all rates are
known. The calculation covers one mark, without an exchange rounding
rule, a daily margin account or a stochastic convexity model.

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

## Run the example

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
