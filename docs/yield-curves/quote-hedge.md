# Hedge a portfolio of quote sensitivities

Suppose a market maker can trade two term coupons to hedge a position.
The preferred hedge sells 1.046092 units of B, but the desk can sell at
most 0.60 units. How much of A should it trade instead?

The [C++ example](../../dal-cpp/examples/curves/quote_hedge/quote_hedge.cpp)
uses a five-quote [joint calibration](meeting-turn-fit.md). It reloads each
coupon from a Script Engine archive and uses AADET to obtain the signed USD
change for a 1 bp increase in each market quote. Both interpreted and
compiled scripts feed the same hedge calculation.

| Coupon | Unconstrained quantity | Quantity with B limited |
|--------|-----------------------:|------------------------:|
| A      |              −0.053977 |               −0.192301 |
| B      |              −1.046092 |               −0.600000 |

The limit changes both trades because the objective penalizes their combined
term exposure. The remaining DV01 of the second term quote falls from
+95.403992 to +45.623450 USD/bp. The first term quote moves from −4.147862
to −20.116263 USD/bp. To check the trade, the example holds these quantities
fixed, bumps each market rate by ±0.01 bp and refits the curves.

## Specify the objective

Use [`HedgeQuoteRisk`](../../dal-cpp/dal/risk/quotehedge.hpp) with a
`QuoteDv01_` for the portfolio and a `QuoteHedge_` for each instrument.
Supply at least one quote and one instrument. Each instrument carries a
unique ID, its DV01 per unit and optional lower and upper quantity limits.
Negative quantities reverse the trade. The defaults are negative infinity
for `lower_` and positive infinity for `upper_`. Equal finite limits fix
the quantity and set both bound flags. All risks must use the same reporting
currency, ordered list of unique quote IDs and shock unit. Convert to that
currency before calling.

Let $p$ be the portfolio DV01 vector. Each column of $H$ holds the DV01
of one hedge. For quantities $q$, the remaining risk is $r=p+Hq$. Choose
a matrix $W$ with one column per quote and at least one row. Each row
defines an exposure to penalize. The objective adds box constraints to
the formulation in Henrard, *Interest Rate Modelling in the Multi-Curve
Framework*, second edition, §8.5.

$$
\min_{l \leq q \leq u} \; \lVert W(p + Hq)\rVert_2^2
$$

For example, take a one-year and a five-year quote on each of two curves.
To give each maturity total five times the weight of an individual bucket,
append two rows to the identity. This multiplies the squared contribution
of each total by 25.

```cpp
const Ccy_ usd("USD");
const Vector_<String_> ids{"D1", "D5", "F1", "F5"};
const QuoteDv01_<> portfolio{usd, ids, {50., -20., 90., -45.}};
const Vector_<QuoteHedge_<>> hedges{
    {"A", {usd, ids, {40., 0., 10., 0.}}, -2.},
    {"B", {usd, ids, {3., 30., 0., 20.}}}
};
Matrix_<> w(6, 4, 0.);
for (int i = 0; i < 4; ++i)
    w(i, i) = 1.;
w(4, 0) = w(4, 2) = w(5, 1) = w(5, 3) = 5.;
const auto result = HedgeQuoteRisk(portfolio, hedges, w);
```

The optimum has A at −2 and B at +1.246838. Read the quantities and bound
flags from `positions_`, the residuals in quote order from `residual_.dv01_`,
the grouped vector $Wr$ from `weighted_` and its squared norm from
`objective_`. Continuous quantities allow fractional trades. Lot sizes
and transaction costs are outside this objective.

## Numerical checks and AADET

The solver scales the weighted columns and solves the free least-squares
problem by QR with reorthogonalization. It steps to the first binding limit
and resolves the remaining quantities. A bound can be released when moving
back inside the feasible range improves the objective. The weighted columns
of all instruments with unequal limits must be independent. A normalized
column with remaining norm at or below $10^{-8}$ after orthogonalization
is rejected. The solver also rejects nonfinite DV01s or weights, NaN limits,
a lower limit of positive infinity, an upper limit of negative infinity and
any lower limit above its upper limit. Failure to converge raises an exception.

Use `QuoteDv01_<AAD::Number_>` and `QuoteHedge_<AAD::Number_>` to differentiate
the optimum with respect to portfolio and instrument DV01 inputs. Limits and
weights stay fixed. The active set is chosen from the primal values. AADET
records only the final free solve and the risk calculation. A binding limit
with a strictly positive multiplier has zero quantity derivative.

Near a change in the active set, the double result sets `stable_` to false.
The active overload raises an exception there because the derivative can
depend on the direction of the shock. Derivatives of the hedge with respect
to DV01 inputs do not include derivatives of those inputs with respect to
market prices.

With core examples enabled, run

```bash
cmake --build build/Release-linux --target quote_hedge
ctest --test-dir build/Release-linux -R '^quote_hedge$' -V
```
