# CCP basis and initial margin

Consider two offsetting overnight swaps on the same benchmark. Receive fixed
at clearing house R and pay fixed at P. The quoted basis is the fixed rate at
R minus the fixed rate at P. How much of this spread remains after funding the
initial margin posted at **both** clearing houses?

The [C++ example](../../dal-cpp/examples/curves/ccp_basis/ccp_basis.cpp) labels
the receive-fixed venue R as `A` and the pay-fixed venue P as `B`.
It uses USD 10 million, a 2.50 bp quoted basis and 365-day periods. First it sets
discount factors to one and uses the same projection at both venues. At each
venue the initial balance starts at 0.5% of notional per year of maturity,
declines linearly to zero and costs 50 bp a year to fund. The period average
is the balance at the midpoint.

| Years | Combined funding cost (USD) | Break-even basis (bp) | Net PV (USD) |
|------:|----------------------------:|----------------------:|-------------:|
|     5 |                       6,250 |                  1.25 |        6,250 |
|    10 |                      25,000 |                  2.50 |            0 |
|    30 |                     225,000 |                  7.50 |     −150,000 |

Doubling the maturity doubles the starting balance and the time spent
funding it. The fixed leg annuity only doubles. The resulting break-even
spread depends on these assumptions and does not predict a market quote.

## How the two curves enter

Use [`CcpBasisSwap_` and `CcpBasisMarket_`](../../dal-cpp/dal/curve/ccpbasis.hpp)
with a common currency, overnight index and positive notional $N$. The
market supplies a distinct ID, fixed rate $K_i$, funding spread $s_i$,
discount curve and projection curve for each venue $i$. All rates and
spreads are annual decimals. Supply one nonnegative average posted balance
$M_i$ per period in trade currency. The caller determines these balances
and any portfolio netting.

Specify consecutive future accrual periods, starting on or after valuation.
Payments must increase and may fall on or after each period end. The fixed
and funding year fractions $a$ and $t$ can independently use ACT/360 or
ACT/365F. Funding accrues over the period and settles on its payment date.
Projection uses the unshifted compounded return $G_j=1/P_j(start,end)-1$
from the projection curve at venue $j$. This excludes past fixings, lookback
and lockout. Let $D_i$ discount each payment to the valuation date.

$$
A_i = N \sum a D_i, \qquad
V_{ij}(K) = N \sum D_i (G_j - a K), \qquad
C_i = \sum D_i M_i t s_i.
$$

`ValueCcpBasis` reports the gross value $V_{PP}(K_P)-V_{RR}(K_R)$ as
three contributions. Replacing discounting first assigns the interaction
between the two curve moves to projection.

| Result field                         | Amount in trade currency             |
|--------------------------------------|--------------------------------------|
| `quotePv_`                           | $A_R (K_R-K_P)$                      |
| `discountPv_`                        | $V_{PR}(K_P)-V_{RR}(K_P)$            |
| `projectionPv_`                      | $V_{PP}(K_P)-V_{PR}(K_P)$            |
| `receiveFundingPv_`, `payFundingPv_` | $C_R$, $C_P$, deducted from gross PV |

Hold the pay quote, curves and funding inputs fixed. Divide both costs
combined by $A_R$ to get `fundingBasis_`. Subtract the discount and
projection contributions from those costs before dividing to obtain
`breakEvenBasis_`. Multiply the returned spreads by 10,000 for bp.

$$
\text{net PV} = A_R (K_R - K_P - \text{break-even basis}).
$$

In the second ten-year case, the two discount rates are 2.9% and 3.1%,
projection rates are 3.2% and 3.23%, and funding spreads are 60 and 40 bp.
The funding equivalent is 2.611757 bp. The curve contributions add
USD 2,219.58 and USD 26,227.50, reducing the break-even spread to
−0.713323 bp. The 2.50 bp quote then gives **USD 27,490.97** net PV.

## Script Engine and AADET

```cpp
const auto archive = JSON::WriteString(*NewCcpBasisScript(swap));
const auto source = handle_cast<Script::ScriptProductData_>(JSON::ReadString(archive, false));
const PreparedCcpBasisScript_ script(swap, *source);
const auto interpreted = script.Value(market, false);
const auto compiled = script.Value(market, true);
```

The archive holds a payment template. Retain the swap terms separately.
Preparation checks that the template matches the terms. Each valuation
binds the two venues in turn, using their own payment numeraires, projected
returns, rates and balances. Reuse the prepared script across market shocks.

Both the native function and the script accept `CcpBasisMarket_<AAD::Number_>`.
Register inputs with the caller's recording scope and build active curves
inside the recording. The example seeds `netPv_` with one, reverses the
tape and multiplies rate adjoints by 0.0001 for USD per bp. It compares all
eight rate sensitivities with central differences.

From a build configured with core examples enabled, run

```bash
cmake --build build/Release-linux --target ccp_basis
ctest --test-dir build/Release-linux -R '^ccp_basis$' -V
```
