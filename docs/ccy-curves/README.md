# Currency Curves

[Cash collateral agreements](cash-collateral.md) compares GBP and USD
collateral on one USD/EUR trade, including script payments and AADET risk.
[Scheduled changes](scheduled-collateral.md) covers fixed switch dates,
per-currency discounting, script replay and risk on either side of a switch.

[Explicit compounded OIS scripts](compounded-ois.md) covers mixed historical
and projected coupons, public/Python/Excel calls and resource measurement.
[Two overnight legs](compounded-rfr-xccy.md) covers independent observation rules,
FX reset payments and payment lags on a cross-currency swap with script replay and AADET.
[RFR calibration and quote risk](rfr-calibration.md) fits one effective foreign
discount curve under a single agreement or a scheduled collateral switch.

[Cross-currency pricing and calibration](pricing-calibration.md) covers FX-forward
conventions, fixed and resettable notionals, market-fixing snapshots, staged
basis calibration, and the joint domestic/foreign/basis solve. Its examples use
the C++ public facade. The [yield-curve Jacobian guide](../yield-curves/jacobian-risk.md)
explains the corresponding matrix blocks and quote-risk transform.

For binding-specific calls, see [Python](../python/README.md) and
[Excel](../excel/README.md).
