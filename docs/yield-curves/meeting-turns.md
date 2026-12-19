# Meeting dates and year-end turns

A policy decision can change the overnight forward from a given date.
A year-end funding spread can raise it for just two days.
[`PreparedEventCurve_`](../../dal-cpp/dal/curve/eventcurve.hpp) keeps
these inputs distinct even when their dates coincide. Supply resolved
calendar dates and annual decimal rates under continuous ACT/365F.

## Build a discount curve

```cpp
const Date_ today(2029, 12, 3), pay(2030, 1, 16);
const PreparedEventCurve_ overnight(
    pay, {{"Before", today}, {"After", Date_(2029, 12, 19)}},
    {{"YearEnd", Date_(2029, 12, 31), Date_(2030, 1, 2)}});
const Vector_<> rates{.041, .0385, .0125};
const auto discount = overnight.Build("OIS", "USD", rates);
```

The forward starts at 4.10% and resets to 3.85% on December 19.
It is 5.10% on December 31 and January 1, then returns to 3.85%.
The 125 bp spread contributes $0.0125 \times 2/365$ to the integral.
For an interval $[s,t)$ and turn $[a,b)$, multiply the spread by
$\max(0,\min(t,b)-\max(s,a))/365$. Overlapping turns add.
The discount factor is the exponential of the negative integral.
Reversing the dates gives the reciprocal.

- Declare at least one level. Effective dates increase strictly and
  precede the horizon. Each level replaces the previous one.
- Each turn has positive length and lies between the first effective
  date and the horizon. Turns may be negative and can arrive in any order.
- `ParameterIds()` lists levels first, then turns in input order.
  IDs are nonblank and unique within the layer under DAL's case-insensitive
  string comparison. Supply one finite rate per ID.
- `KnotDates()` merges effective dates, turn boundaries and the horizon.
  The horizon provides payment coverage without another input. Use the
  schedule within this date range. The underlying `DiscountPWC_` extends
  its first and last right forwards outside the grid.

## Project a term coupon

```cpp
const PreparedEventCurve_ spread(
    pay, {{"Spread1", today}, {"Spread2", Date_(2029, 12, 27)}});
const Vector_<> spreads{.0012, .0018};
const auto projection = spread.Build("1M", "USD", spreads, discount);
```

The same-currency base multiplies the layer's discount factor. Write
$Q(S,E)=D(S,E)D_{spread}(S,E)$. The example receives a synthetic 1M rate
and pays 4.30% on USD 10 million. It fixes at the start of the explicit
stub from December 12 to January 14 and pays on January 16. The projected
and fixed rates use ACT/360. With $T$ the payment date, the value is

$$
V=10^7 D(\mathrm{today},T)
\left(1/Q(S,E)-1-0.043(E-S)/360\right).
$$

## Reproduce the price and risk

Build the [core example](../../dal-cpp/examples/curves/meeting_turns/meeting_turns.cpp)
with `DAL_CPP_BUILD_EXAMPLES=ON`.

```bash
cmake --build build/Release-linux --target meeting_turns
ctest --test-dir build/Release-linux -R '^meeting_turns$' -V
```

For [named term routes](term-projection-keys.md), register the same
discount handle for discounting and the base projection. Register the
standalone spread with `AddSpreadProjection`. This lets the script use
the shared overnight input in both factors. Reload the coupon from
JSON, bind one layer at a time with `PIECEWISE_CONSTANT_FWD` and its
`KnotDates()`, and pass `plan.Forwards(inputs)` to
`PreparedTermScript_::Price`. Keep the schedule and parameter IDs
alongside the market data. The coupon JSON stores the contract, and
a serialized PWC curve stores the expanded nodes.

Native, interpreted and bytecode prices are **−1,983.807751 USD**.
Setting the year-end spread to zero gives −2,668.156620 USD.
The two-day turn therefore adds **684.348869 USD**.

| Input   | Rate in bp | USD per bp |
|---------|------------|------------|
| Before  | 410        | 19.166004  |
| After   | 385        | 71.170932  |
| YearEnd | 125        | 5.474603   |
| Spread1 | 12         | 41.051373  |
| Spread2 | 18         | 49.261648  |

Register the named rates with AADET before calling `Forwards` so that
each affected interval contributes to the same input adjoint. Scale
by $10^{-4}$ for USD per bp. The example checks each derivative against
a central difference with a 0.01 bp shift on either side. These are
parameter sensitivities with all other rates fixed. Market quote risk
for this example is available through the [joint fit](meeting-turn-fit.md).
