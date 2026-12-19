# Yield Curves

These guides describe the C++ yield-curve implementation and its risk surfaces.
Examples use C++ unless a guide explicitly points to the dedicated
[Python](../python/README.md) or [Excel](../excel/README.md) interface chapter.

1. [Construction and calibration](construction.md) — discount and forward-curve
   representations, instrument equations, sequential and joint calibration.
2. [Log-discount curve](log-discount.md) — node coordinates, interpolation,
   extrapolation, and serialization.
3. [Jacobian and inverse-Jacobian risk](jacobian-risk.md) — calibration derivatives,
   parameter-to-quote risk, and XCCY matrix layouts.
4. [Rate-trade node risk](node-risk.md) — AAD eligibility and batch risk cells.
5. [Joint quote risk](joint-quote-risk.md) — coupled curve/base risk and
   provenance.
6. [PTIRDS replication](ptirds-replication.md) — external single-currency curve
   benchmark and the current test mapping.
7. [Term projection keys](term-projection-keys.md) — same-tenor indices by
   collateral agreement, shared curves and script quote risk.
8. [Noncash collateral](asset-collateral.md) — effective discounting, delayed
   script payments and risk for a single designated asset.
9. [Meeting dates and year-end turns](meeting-turns.md) — dated forward
   levels, temporary spreads and scripted parameter sensitivities.
10. [Joint calibration of meeting dates and turns](meeting-turn-fit.md) —
    single-period OIS, term forwards and AADET quote risk.
11. [Explain portfolio P&L](rate-portfolio-pnl.md) — reconcile two closing marks,
    settlement cash and signed contributions from changes in market rates.
12. [CCP basis and initial margin](ccp-basis.md) — separate quote, discount
    and projection effects and solve for the break-even fixed rate spread.
13. [Hedge a portfolio of quote sensitivities](quote-hedge.md) — choose bounded
    hedge quantities and measure the remaining risk by quote and by group.

For exchange settlement, see [overnight futures](overnight-futures.md).
The example recovers a forward from price points and computes variation
margin and its node sensitivity in the Script Engine.

The underlying solver is documented in
[underdetermined search](../methodology/underdetermined_search.md); the
cross-currency application has its own [CCY curves](../ccy-curves/README.md)
chapter.
