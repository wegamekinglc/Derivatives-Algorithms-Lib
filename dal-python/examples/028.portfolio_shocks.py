"""Reconcile a mixed USD book, then compare two orders of a large spot shock."""

import math

import dal
from table_format import current_aad_engine, format_ms, measure_median_ms, print_performance_table, print_table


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
linear_res, lin_ms = measure_median_ms(lambda: dal.EstimatePortfolioChange(book, small), warmup=1, rounds=5)
full_res, full_ms = measure_median_ms(lambda: dal.RevaluePortfolio(book, small), warmup=1, rounds=5)
linear = linear_res["changes_by_currency"]["USD"]
full = full_res["changes_by_currency"]["USD"]
if not math.isclose(linear, full, rel_tol=0.0, abs_tol=1e-8):
    raise RuntimeError("Small-shock estimates disagree")

add = dal.SpotShift_New("put", 1.0, 10.0)
scale = dal.SpotShift_New("put", 0.8, 0.0)
rows = [
    ["Small shock (linear)", "100.00001", f"{linear:+.10f}", format_ms(lin_ms)],
    ["Small shock (full reval)", "100.00001", f"{full:+.10f}", format_ms(full_ms)],
]
perf = [
    ("Linear shock estimate", current_aad_engine(), "2 trades (swap+put)", lin_ms, "median of 5"),
    ("Full shock revaluation", "Reval", "2 trades (swap+put)", full_ms, "median of 5"),
]
for label, steps, expected in (
    ("Order 1: (+10) then (*0.8)", [add, scale], 88.0),
    ("Order 2: (*0.8) then (+10)", [scale, add], 90.0),
):
    stress, s_ms = measure_median_ms(lambda s=steps: dal.RevaluePortfolio(book, s), warmup=1, rounds=5)
    if stress["steps"][-1]["after"] != expected:
        raise RuntimeError("Shift order changed")
    rows.append([label, f"{expected:.2f}", f"{stress['changes_by_currency']['USD']:+.8f}", format_ms(s_ms)])
    perf.append((label, "Reval", "2 trades (swap+put)", s_ms, "median of 5"))

print_table(
    "Mixed USD portfolio shock reconciliation & ordering",
    ["Scenario", "Final spot", "USD change", "Median (ms)"],
    rows,
    alignments=["<", ">", ">", ">"],
    min_widths=[28, 12, 16, 12],
)
print_performance_table(perf)
print("Ordered shifts checked")
