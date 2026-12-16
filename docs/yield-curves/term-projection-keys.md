# Term projection keys

Use [`TermCurveBook_`](../../dal-cpp/dal/curve/termcurves.hpp) when two
indices share a tenor or two collateral agreements use the same currency.
The C++ example prices synthetic USD 3M indices A and B under OIS and GC
collateral. Each agreement selects its own discount curve and its own set
of projections.

## Run the example

Build with `DAL_CPP_BUILD_EXAMPLES=ON`. The
[example](../../dal-cpp/examples/curves/term_projection_keys/term_projection_keys.cpp)
links to `DAL::cpp` and runs with the public component disabled.

```bash
cmake --build build/Release-linux --target term_projection_keys
ctest --test-dir build/Release-linux -R '^term_projection_keys$' -V
```

The four coupons receive floating and pay 3.5% on USD 1 million. The
valuation and fixing date is 2027-01-04 before publication. Accrual ends
and payment occurs on 2027-04-04. Dates are explicit and unadjusted.
Flat continuous forwards use ACT/365F. The coupon uses ACT/360.

| Agreement | Index | Forecast | Discount | PV in USD | Forecast USD/bp | Discount USD/bp |
|---|---|---:|---:|---:|---:|---:|
| OIS CSA1 | A | 4.0% | 2% | 1156.098137 | 24.779433 | −0.028507 |
| OIS CSA1 | B | 5.0% | 2% | 3637.098985 | 24.840609 | −0.089682 |
| GC CSA2 | A | 4.1% | 3% | 1400.465560 | 24.724504 | −0.034532 |
| GC CSA2 | B | 5.1% | 3% | 3875.966730 | 24.785544 | −0.095572 |

## Define the market and contract

```cpp
const Ccy_ usd("USD");
const TermCollateral_ csa{usd, CollateralType_("OIS"), "CSA1"};
const TermIndex_ a{usd, "A", PeriodLength_("3M")};
const TermIndex_ b{usd, "B", PeriodLength_("3M")};
TermCurveBook_ book;
book.AddDiscount(csa, discount);
book.AddProjection(csa, a, projectionA);
book.AddProjection(csa, b, projectionB);

const Date_ start(2027, 1, 4), end(2027, 4, 4);
TermCoupon_ trade{csa, a, b, start, start, end, end, DayBasis_("ACT_360"), 1.e6, 0.};
const auto contract = NewTermCouponScriptInstrument("basis", trade);
```

Use uppercase ASCII letters, digits, underscores and hyphens for family
and agreement IDs. Standard tenors are 1M, 3M, 6M and 12M. The tenor
identifies the index. Explicit accrual dates can describe a stub.
Registration requires distinct keys, same-currency native curves and
an explicit choice of OIS or GC. Missing live routes and uncovered
dates fail before the solve.

With accrual $a$, projection factor $P_i(S,E)$, payment date $T$ and
agreement discount $D(t,T)$, the coupon pays the following present value.

$$
F_i=\frac{1/P_i(S,E)-1}{a},\qquad
V=N a D(t,T) (F_A-F_B-K).
$$

Omit the pay index with `{}` to set $F_B=0$. The associated quote
measure is `ParRate` for a single index and `BasisSpread` for two.
Both use decimal rates. The formula also applies to a published fixing
with the observed rate replacing the corresponding forward.

## Run the same payment through Script Engine

The exported contract uses the `dal.term-rates/1` convention and stores
the discount route `TERM.USD.OIS.CSA1` in its header. The receive observation
in the payment script is
`FIX(IR[USD,TERM,A,3M,2027-01-04,2027-04-04,ACT_360],2027-01-04)`.
Its live projection uses `TERM.USD.OIS.CSA1.IR:USD,TERM,A,3M`. Historical
observations use `IR:USD,TERM,A,3M` at midnight on the fixing date across
all agreements. Use an explicit fixing snapshot and `RequireHistorical`
to include today's published rate. The default `Model` policy projects it.

```cpp
CurveInstrumentGeometry_ geometry;
geometry.today_ = start;
geometry.knotDates_ = {end};
geometry.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
const auto spec = book.Bind(csa, a, geometry);
const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(contract));
const PreparedTermScript_ script(restored, spec);
const double direct = book.Price(trade, spec.valuation_);
const double interpreted = script.Price<double>({.04}, false);
const double compiled = script.Price<double>({.04}, true);
```

`Bind` selects the active curve and snapshots the other curves for that
agreement. Supply its native parameters on each replay. Use `{}` for
the discount target. Both replay modes accept `Vector_<AAD::Number_>`
inside a recording. For measures, fixing sources and a full matrix of
native partials, use `EvaluateCurveScriptInstrument` with the same geometry,
market and valuation settings and select `AAD`.

## Interpret the risk

* Separate curve objects with identical node values retain independent
  risk. Reusing a handle shares its axis across routes in the agreement.
* To define B over A, replace the direct B registration with
  `book.AddSpreadProjection(csa, b, a, spreadCurve)`. The projection
  factor is $P_B=P_A P_{spread}$. Selecting A differentiates both legs.
  Selecting B differentiates the spread. With a flat 1% spread, the
  example reports −0.061175 and −24.840609 USD/bp respectively. One
  explicit spread layer over a standalone projection is supported.
* The A minus B coupon has PV −2481.000848 USD under CSA1. Fitting each
  independent projection to its own par quote gives +24.877016 USD/bp
  for A and −24.877016 USD/bp for B via `NewScriptCurveQuoteRiskSnapshot`
  and `ValueCalibrationInstrumentWithQuoteRisk`. Each fit holds the
  other curves fixed. These sensitivities refer to market quotes. The
  table above bumps continuous forward and discount parameters.

Use one named calibration target per fit. For multiple maturities a
log-discount grid with the valuation anchor and a node at each maturity
gives one free parameter per interval. Piecewise constant forward nodes
apply to the right of each knot, so a final forward starting at the last
payment cannot be inferred from earlier payments.

The scope is deterministic, same-currency, unsettled coupons with explicit
dates and ACT/360 or ACT/365F accrual. Use the separate
[joint calibration interface](joint-quote-risk.md) for coupled
tenor-based systems. Named bindings reject the tenor-only staging API,
mixed overnight contexts and ScriptMC.
