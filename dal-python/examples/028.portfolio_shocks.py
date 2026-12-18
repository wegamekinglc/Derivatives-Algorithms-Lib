"""Reconcile a mixed USD book, then compare two orders of a large spot shock."""

import math

import dal


today = dal.Date_(2026, 9, 28)
start = dal.Date_(2026, 10, 1)
expiry = dal.Date_(2027, 9, 28)
node = dal.Date_(2028, 9, 28)
curve = dal.DiscountLogDF_New("usd", "USD", [today, node], [0.0, -0.04])
market = dal.RatePricingMarket_(
    valuation_time=dal.DateTime_(today, 9, 0), result_currency="USD",
    curve_components={"usd": curve}, fixings=dal.MarketFixingSnapshot_New({}),
)
tenor = dal.PeriodLength_New("3M")
basis = dal.DayBasis_New("ACT_365F")
leg = dal.RateLegConvention_New(tenor, basis)
identity = dal.FixingIdentity_()
identity.index_name = "USD-3M"
identity.fixing_hour = 11
identity.fixing_minute = 0
terms = dal.FixedFloatTradeTerms_(
    notional=100000.0, contract_rate=0.05, pay_fixed=True, fixed_leg=leg, float_leg=leg,
    float_index=dal.RateIndexConvention_New(tenor, basis, dal.CollateralType_OIS()),
    fixing_identity=identity, forecast_component_key="usd", discount_component_key="usd",
)
swap = dal.RateTradeDefinition_(
    instrument_id="swap", instrument_type=dal.RateInstrumentType.IRS, trade_date=today,
    start_date=start, maturity_date=expiry, currency="USD", terms=dal.IrsTradeTerms_(value=terms),
)
put = dal.ScenarioOption_New(
    "put", "USD", dal.EquityVanilla_New("PUT", 100.0, [expiry]),
    dal.BSModelData_New(100.0, 0.2, 0.05, 0.0),
)
book = dal.ScenarioPortfolio_New(market, [swap, put])
small = [dal.LogDiscountShift_New("usd", node, -1e-7), dal.SpotShift_New("put", 1.0, 1e-5)]
linear = dal.EstimatePortfolioChange(book, small)["changes_by_currency"]["USD"]
full = dal.RevaluePortfolio(book, small)["changes_by_currency"]["USD"]
print(f"Small change in USD, linear={linear:.10f}, full={full:.10f}")
if not math.isclose(linear, full, rel_tol=0.0, abs_tol=1e-8):
    raise RuntimeError("Small-shock estimates disagree")

add = dal.SpotShift_New("put", 1.0, 10.0)
scale = dal.SpotShift_New("put", 0.8, 0.0)
for steps, expected in (([add, scale], 88.0), ([scale, add], 90.0)):
    stress = dal.RevaluePortfolio(book, steps)
    if stress["steps"][-1]["after"] != expected:
        raise RuntimeError("Shift order changed")
    print(f"Final spot {expected:.2f}  USD change {stress['changes_by_currency']['USD']:+.8f}")
print("Ordered shifts checked")
