# Black / Bachelier Vanilla Pricing

This guide describes the Monte Carlo Black-Scholes model and the closed-form
European option pricers used as vanilla benchmarks: **Black** (lognormal) and
**Bachelier** (normal). The two pricing kernels take a forward, a
*de-annualized* volatility (the standard deviation over the option's life), and a strike,
and return a price, greeks, or an implied volatility — but they differ in the underlying
distribution assumed for the forward at expiry. The load-bearing numerical content lives
in `dal-cpp/dal/math/distribution/black.hpp` (and its `.cpp`), with the annualized-vol
entry points `BlackScholesIVol` / `BachelierIVol` in `dal-cpp/dal/math/analytics/vanilla.hpp`.

## Black-Scholes Simulation Model

`BSModelData_` holds the initial spot, constant volatility, domestic rate, and
dividend yield. `BlackScholes_<T_>` advances one log-spot state per positive
time step using drift $(r-q-\sigma^2/2)\Delta t$ and diffusion
$\sigma\sqrt{\Delta t}\,Z$. Its numeraire is the deterministic $e^{rt}$.
The model supplies one ordinary equity observation to the script engine and
exposes `spot`, `vol`, `rate`, and `div` as AAD parameters. The normal
Bachelier implementation described below is a vanilla pricing kernel; it is
not a separate Monte Carlo model. The simulation implementation is in
`dal-cpp/dal/model/blackscholes.hpp`.

`Init` prepares the initial log spot together with step coefficients and
deterministic discount factors. With AAD, these calculations belong to the
recording prefix and retain their parameter derivatives across path replays.
Re-run `Init` after changing model parameters or starting a fresh recording.

## Notation and the Volatility Convention

Throughout, let $F$ be the forward, $K$ the strike, $\sigma$ the (annualized) volatility,
$T$ the time to expiry, and $\Phi$ / $\varphi$ the standard normal CDF / PDF. The library
works in the **de-annualized** parametrization, defining

$$
\nu \;=\; \sigma \sqrt{T} ,
$$

the standard deviation of $\ln(F_T/F)$ under the Black measure (or of $F_T$ under the
Bachelier measure). Every Black/Bachelier routine in `Distribution::` and in the
`DistributionBlack_` / `DistributionBachelier_` classes takes this $\nu$ directly. The
`Dal::AAD::BlackScholes` / `Dal::AAD::Bachelier` helpers in `vanilla.hpp` are the thin
annualized-to-de-annualized adapters: they fold the $\sqrt{T}$ in before dispatching to
`Distribution::BlackOpt` / `Distribution::BachelierOpt`, and the corresponding `*IVol`
helpers divide by $\sqrt{T}$ on the way out. This convention keeps the closed-form
kernels independent of any discounting, day-count, or term-structure concern — the
caller supplies $F$ and $\nu$, the kernel prices.

## The Black (Lognormal) Closed Form

Under the Black measure, $\ln F_T$ is normal with mean $\ln F - \tfrac{1}{2}\nu^{2}$ and
variance $\nu^{2}$. With

$$
d_{-} \;=\; \frac{\ln(F/K)}{\nu} - \frac{\nu}{2}, \qquad d_{+} \;=\; d_{-} + \nu ,
$$

the call and put prices are

$$
\begin{aligned}
C &\;=\; F \, \Phi(d_{+}) \;-\; K \, \Phi(d_{-}), \\
P &\;=\; K \, \Phi(-d_{-}) \;-\; F \, \Phi(-d_{+}).
\end{aligned}
$$

The library evaluates these via `Distribution::BlackOpt(F, \nu, K, type)`. The
`OptionType_` argument selects `CALL`, `PUT`, or `STRADDLE` (aliases `C`, `P`, `V`);
`STRADDLE` is priced as $C + P$, equivalently $F\,(1 - 2\Phi(-d_{+})) + K\,(1 - 2\Phi(d_{-}))$.
The kernel returns intrinsic value
$\max(0, F - K)$ / $\max(0, K - F)$ / $|F - K|$ when `IsZero(ν)` holds.
For finite $F$ and $K$, it also returns intrinsic value when either input is
zero or their signs differ. The supported
lognormal domain is $F>0$ and $K>0$. Positive pairs enter the formula regardless
of the size of their product. Both-negative pairs are outside the supported
domain and retain the `IsPositive(F * K)` test for entering the formula.

## The Bachelier (Normal) Closed Form

Under the Bachelier measure, $F_T$ is normal with mean $F$ and variance $\nu^{2}$ (so
$\nu = \sigma\sqrt{T}$ is in *price* units here, not log-units). With

$$
d \;=\; \frac{F - K}{\nu} ,
$$

the prices are

$$
\begin{aligned}
C &\;=\; (F - K)\,\Phi(d) \;+\; \nu\,\varphi(d), \\
P &\;=\; (K - F)\,\Phi(-d) \;+\; \nu\,\varphi(d).
\end{aligned}
$$

These are evaluated by `Distribution::BachelierOpt(F, \nu, K, type)`, with the same
`OptionType_` dispatch. The normal model is well defined for every real $F$ and $K$,
including zero, negative, and opposite-sign pairs. An exactly zero $\nu$
returns intrinsic value. For positive $\nu$, the kernel first evaluates the
out-of-the-money leg with the Gaussian density and complementary error function.
It adds intrinsic value for the opposite leg, or adds intrinsic value to twice
the smaller leg for a straddle. This keeps even a rounded premium at or above
intrinsic. The price, analytical vega and AAD path retain the Gaussian tail
beyond ten standard deviations, subject to floating-point underflow.

### Black vs. Bachelier: When to Use Which

The two models are the standard normal/lognormal pair for interest-rate and equity
vanillas:

- **Black** is the legacy default for lognormal-underlying markets (most equity FX, and
  historically LIBOR-rate caps/floors/swaptions). Use it with $F>0$ and $K>0$.
  The kernel returns intrinsic when $F K \le 0$, but both-negative inputs remain
  outside the supported lognormal domain.
- **Bachelier** is the natural choice for normal-underlying markets (most modern rates:
  SOFR/SONIA swaptions, caps/floors after the post-2016 rates moved through zero). Its
  $\nu$ has the units of the underlying (e.g. bp), so the same number is directly
  comparable across strikes and remains usable when forwards or strikes are non-positive.

The library keeps both kernels side by side behind the shared `DistributionNormalLike_`
base rather than picking one, so that downstream code (e.g. the IVS / Dupire machinery in
`dal-cpp/dal/model/ivs.hpp`) can be parameterized by which distribution it assumes.

## Greeks

The free functions `Distribution::BlackGreeks(F, \nu, K, type)` and
`Distribution::BachelierGreeks(F, \nu, K, type)` return a `Vector_<>` of length two,
$(\Delta, \Lambda)$, where both are sensitivities to the de-annualized inputs:

| Greek                           | Black ($\partial/\partial F$, $\partial/\partial \nu$)                            | Bachelier ($\partial/\partial F$, $\partial/\partial \nu$)  |
|---------------------------------|-----------------------------------------------------------------------------------|-------------------------------------------------------------|
| Forward delta $\Delta$          | CALL: $\Phi(d_{+})$; PUT: $-\Phi(-d_{+})$; STRADDLE: $\Phi(d_{+}) - \Phi(-d_{+})$ | CALL: $\Phi(d)$; PUT: $-\Phi(-d)$; STRADDLE: $2\Phi(d) - 1$ |
| Vega $\Lambda$ (per unit $\nu$) | CALL/PUT: $F\,\varphi(d_{+})$; STRADDLE: $2 F\,\varphi(d_{+})$                    | CALL/PUT: $\varphi(d)$; STRADDLE: $2\,\varphi(d)$           |

At $\nu=0$, both Greek functions use the limiting values of these formulas rather than dividing by zero. At-the-money uses $d=0$;
away from the money uses $d=\pm\infty$, preserving finite delta and vega.

Note that the **vega** returned here is $\partial V / \partial \nu$ — i.e. per unit of
*de-annualized* standard deviation, not per unit of annualized vol $\sigma$. The
`DistributionNormalLike_::VolVega` method rescales it: because the distribution stores
$\nu$ in its `vol_` member, `VolVega` returns $\nu \cdot \partial V/\partial \nu$, the
**vega notional** (equivalently $\sigma \cdot \partial V/\partial \sigma$, the same
elasticity-scaled quantity regardless of annualization). This is the form used by
calibration, which minimizes over a *relative* vol perturbation. The full greek set
exposed through
`DistributionNormalLike_::ParameterDerivatives` is:

- `delta` — the forward delta $\Delta$ above.
- `vega` — $\partial V/\partial \nu$ from the greeks vector.
- `volvega` — the rescaled $\nu \cdot \partial V/\partial \nu$.

Asking `ParameterDerivatives` for any other name throws.

## Implied Volatility Inversion

`Distribution::BlackIV(F, K, type, price, guess)` and
`Distribution::BachelierIV(...)` invert their respective pricers to recover the
de-annualized implied $\nu$ that re-prices a given market `price`. Both solve the
scalar residual $V(\nu) - \text{price}$, but their coordinates and bracketing
contracts differ.

### Black inversion

A price below intrinsic is rejected before iteration. A price exactly at
intrinsic returns $\nu=0$. For a higher price, Black solves in the log-volatility
coordinate $x=\ln\nu$, starting at $\ln g$ for a positive guess $g$ and at
$-1.5$ otherwise.

For finite positive $F$ and $K$ and a finite quote $p$, the quote must be
strictly below the limiting price ($F$ for a call, $K$ for a put, and $F+K$
for a straddle). The search and solve share a budget of 100 trial iterations.
Brent uses the normalized residual $(V(\exp(x))-p)/S$, where
$S=\max(F,K,p)$. It compares residual signs directly and falls back to
bisection if interpolation produces a non-finite trial coordinate. If the
trial price overflows to positive infinity, the solver reprices with scaled
inputs to obtain a positive residual for updating the bracket.

Acceptance requires a finite volatility and a repricing error measured in the
original price units. With time value $q=p-\text{intrinsic}$ and double-precision
machine epsilon $\epsilon$, the solver accepts a trial whose absolute error is
at most $\min(q/4,\max(10^{-10}q,\epsilon p))$. When the log-volatility bracket
narrows to $4\epsilon\max(1,|x|)$ or less, the solver can return the best trial
by absolute repricing error if that error is at most $\min(q/4,4\epsilon S)$.
Both tolerances cap the allowed error at a quarter of the quoted time value.

A quote at or above the limiting price, an unsuccessful stalled search, or
exhaustion of the trial budget raises `exhausted iterations in BlackIV`.
The same error is raised if the trial volatility is non-finite or the
normalized residual is non-finite or rounds to zero before the price check
passes. Inputs outside the finite positive forward and strike path or with a
non-finite quote use the 30-iteration compatibility solver after the intrinsic
checks.

### Bachelier inversion

`BachelierIV` requires finite forward, strike,
price, guess, represented moneyness $F-K$, and intrinsic value. A price below
intrinsic is rejected. A price exactly at intrinsic returns $\nu=0$.

For ordinary quotes, the solver uses a near-the-money approximation to
start up to six Newton trials with analytic vega. Each trial is checked
against the original pricing function. Deep tails, large inputs and
unsuccessful trials fall back to a finite bracket for $\nu$.

The bracket starts at $\nu=0$. For $S=\max(|F-K|,p)$, the initial upper
endpoint is $S$ unless the supplied guess lies in $(S,4S]$, in which case
the solver uses the guess. At $\nu=4S$ even the out-of-the-money leg is
worth at least $S$ since $4\varphi(1/4)-1/2 > 1$. The solver therefore
needs at most two doublings. It caps the last endpoint at the largest
finite double and raises a DAL exception if the interval still fails to
bracket the price or if a price or residual is non-finite.

For upper endpoint $U$, `BracketedBrent_` works on $\nu/U$ with residual
$(V(\nu)-p)/U$. Direct sign comparisons keep tiny residuals from losing
their sign through multiplication. Non-finite interpolation trials fall
back to bisection.

Every accepted endpoint or trial must reproduce the quoted premium $p$ in
the original price units. The absolute error limit is
$\min(q/4,\max(10^{-10}q,\epsilon p))$ with $q=p-\text{intrinsic}$ and
double-precision machine epsilon $\epsilon$. After 100 unsuccessful Brent trials
the solve raises a DAL exception. The result is invariant under common
shifts of forward and strike that preserve the represented difference $F-K$.

For example, a call with $F=0$, $K=0.06$ and $\nu=0.01$ has a premium of
approximately $1.56357\times10^{-12}$. A zero reprice would lose the entire
time value and fails the acceptance check. If an in-the-money premium rounds
to intrinsic, the zero-volatility convention applies because the quote no
longer encodes a positive time value.

The annualized implied-volatility helpers in `vanilla.hpp`,
`Dal::AAD::BlackScholesIVol(spot, K, prem, T)` and `Dal::AAD::BachelierIVol(...)`, hard-code
the `CALL` type, dispatch to the corresponding `*IV`, and divide by $\sqrt{T}$ to return
the annualized $\sigma$.

## Examples

The closed-form kernels above are the analytical benchmark that the pricing
example programs converge to. The vanilla program prices a European call by
Monte Carlo on a `BSModelData_`-driven `BlackScholes_<T_>` model and by AAD
against an inlined closed-form payoff. The canonical kernel those runs measure
against is `Distribution::BlackOpt`, defined in the header below; the European
Monte Carlo and finite-difference examples call it directly as their benchmark.
See [`dal-cpp/examples/methods/vanilla/`](../../dal-cpp/examples/methods/vanilla) for a
runnable version; the closed-form kernel is:

```cpp
// from dal-cpp/dal/math/distribution/black.hpp
#include <dal/platform/platform.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/storage/globals.hpp>

using namespace Dal;

RegisterAll_::Init();
Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

const double spot = 100.0;
const double vol = 0.15;
const double rate = 0.05;
const double div = 0.03;
const double strike = 120.0;
const Date_ maturity(2025, 9, 24);
const double t = (maturity - Global::Dates_::EvaluationDate()) / 365.0;

const double discount = std::exp(-rate * t);
const double fwd = std::exp((rate - div) * t) * spot;
const double volStd = std::sqrt(t) * vol;
// de-annualized kernel: caller supplies forward and sigma * sqrt(T)
const double price = discount * Distribution::BlackOpt(fwd, volStd, strike, OptionType_::Value_::CALL);
```

The `OptionType_::Value_::CALL` argument is the dispatch described in *The Black
(Lognormal) Closed Form*; `PUT` and `STRADDLE` go through the same template. The
European Monte Carlo program reuses this closed form as the convergence target
of a quasi-Monte Carlo sweep on a `BSModelData_` model. See
[`dal-cpp/examples/methods/european_mc/`](../../dal-cpp/examples/methods/european_mc); its
per-path pricing loop is:

```cpp
// from dal-cpp/examples/methods/european_mc/euorpean_mc.cpp
#include <dal/platform/platform.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/script/event.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

using namespace Dal;
using namespace Dal::Script;
using Dal::AAD::BlackScholes_;

// Closed-form benchmark (de-annualized inputs), as in euorpean_mc.cpp.
double discounts = std::exp(-rate * t);      // P(0, T), t = time to expiry in years
double fwd       = std::exp((rate - div) * t) * spot;
double volStd    = std::sqrt(t) * vol;
const auto benchmark = discounts * Distribution::BlackOpt(fwd, volStd, strike, OptionType_::Value_::CALL);

Handle_<ModelData_> modelData(new BSModelData_("bsmodel", spot, vol, rate, div));
ScriptProduct_ product(eventDates, events, "call");
int maxNested = product.PreProcess(true, true);

for (int i = 12; i <= 30; ++i) {
    const int numPaths = std::pow(2, i);
    SimResults_ results = MCSimulation<Real_>(product, modelData, numPaths, rsg, false, compiled, maxNested);
    const double calculated = results.aggregated_ / static_cast<double>(numPaths);
    // calculated -> benchmark as numPaths grows
}
```

A finite-difference European pricer exercises the same closed form through
explicit, implicit, and Crank-Nicolson $\theta$-schemes on the Black-Scholes
PDE, and checks the recovered price against `Distribution::BlackOpt`. See
[`dal-cpp/examples/methods/european_fd/`](../../dal-cpp/examples/methods/european_fd); its PDE
coefficient setup is:

```cpp
// from dal-cpp/examples/methods/european_fd/european_fd.cpp
#include <dal/platform/platform.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/pde/pdegrid.hpp>
#include <dal/math/pde/thetascheme.hpp>

using namespace Dal;

const double fwd = std::exp((kRate - kDiv) * kT) * kSpot;
const double volStd = std::sqrt(kT) * kVol;
const auto benchmark = std::exp(-kRate * kT)
                     * Distribution::BlackOpt(fwd, volStd, kStrike, OptionType_::Value_::CALL);

// Black-Scholes PDE coefficients: drift (r-q)S, variance sigma^2 S^2
const Handle_<PDE::ScalarCoeff_> disc(PDE::NewConstCoeff(kRate));
const Handle_<PDE::VectorCoeff_> mu(PDE::NewVectorCoeff([](double s) { return (kRate - kDiv) * s; }));
const Handle_<PDE::MatrixCoeff_> var(PDE::NewMatrixCoeff([](double s) { return kVol * kVol * s * s; }));
PDE::ThetaScheme_ scheme(theta);
scheme.Prepare(dt, grids, *disc, *mu, *var);
```

Additional example programs that price off the Black/Bachelier kernels:

- [`dal-cpp/examples/products/digital/`](../../dal-cpp/examples/products/digital) — a digital
  payoff priced analytically, by finite-difference bumps, and by pathwise AAD.
- [`dal-cpp/examples/products/uoc/`](../../dal-cpp/examples/products/uoc) — an up-and-out call
  priced on a Hybrid Local Vol equity fed by a flat volatility surface.
- [`dal-cpp/examples/products/snowball/`](../../dal-cpp/examples/products/snowball) — a snowball
  autocallable priced on a `BlackScholes_<T_>` model with scripted monitoring.

## See Also

- [Yield-curve Jacobian](../yield-curves/jacobian-risk.md) — how greeks feed calibration risk.
- [Dupire local volatility](dupire.md) — Black-Scholes calls are the input to the IVS
  inversion that recovers the local-volatility surface.
