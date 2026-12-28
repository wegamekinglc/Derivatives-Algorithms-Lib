import math

import dal
from float_format import format_float
from table_format import format_ms, measure_median_ms, measure_ms, print_performance_table, print_table


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


today = dal.Date_(2026, 11, 16)
terms, quotes = [], []
for i in range(1, 9):
    days = 365 * i // 8
    t = days / 365
    expiry = today.AddDays(days)
    forward = 100 * math.exp(.02 * t + .01 * t * t)
    terms.append(dal.MarketIvTerm_(expiry, forward, math.exp(-.015 * t - .01 * t * t)))
    if i % 2 == 0:
        for k in (-.15, 0., .15):
            theta = .04 * t
            phi = .4 / math.sqrt(theta * (1 + theta))
            w = .5 * theta * (1 - .3 * phi * k + math.sqrt((phi * k - .3)**2 + .91))
            quotes.append(dal.MarketIvQuote_(id=str(len(quotes)), expiry=expiry,
                          strike=forward * math.exp(k), option_type="CALL", quote_type="DECIMAL_IV", mid=math.sqrt(w / t)))
market = dal.MarketIvMarket_(today, 100., terms)
fit, fit_ms = measure_ms(lambda: dal.MarketIvFitResult_New(dal.MarketIvFitRequest_(market, quotes)))
require(fit.is_success, fit.failure)
print_table(
    "Market IV calibration (decimal IV)",
    ["Quote", "Market", "Fitted", "Residual"],
    [
        [quote.id, format_float(quote.mid, 6), format_float(row.native_fitted, 6), format_float(row.native_residual, 6)]
        for quote, row in zip(quotes, fit.quotes)
    ],
    alignments=["<", ">", ">", ">"],
    min_widths=[8, 14, 14, 14],
    banner=True,
)
print(f"Fit status={fit.status} rho={format_float(fit.snapshot.rho)} "
      f"eta={format_float(fit.snapshot.eta)} certified={fit.snapshot.certificate.certified}")
grid, grid_ms = measure_ms(
    lambda: dal.MarketIvDupireResult_New(
        fit.snapshot,
        dal.MarketIvDupireRequest_(
            [100 * math.exp(-.7 + 1.4 * i / 20) for i in range(21)], [.01 + .99 * j / 12 for j in range(13)]
        ),
    )
)
require(grid.is_success, grid.failure)
settings = dal.MarketIvLocalVolModelSettings_("EQ[A]", "USD", "W_EQ", 1.25)
model = dal.MarketIvLocalVolModelData_New("market", grid, settings)
print(f"source={model.source_identity}\nmodel={model.model_identity}")
valuation = dal.ScriptValuationSettings_(evaluation_date=today)
simulation = dal.MonteCarloSettings_(method="mrg32")
call = dal.Product_New([today.AddDays(365)], ["pay PAYS MAX(FIX(EQ[A]) - 100, 0)"])
reference = dal.MarketIvPointResult_New(fit.snapshot, dal.MarketIvQuery_(100., 1.)).call_price
val_rows = []
perf_rows = [
    ("SSVI market IV fit", "Native C++", "12 quotes", fit_ms, ""),
    ("Dupire local-vol grid", "Native C++", "21x13 grid", grid_ms, ""),
]
for label, event, expected, tolerance in (
    ("Call", "pay PAYS MAX(FIX(EQ[A]) - 100, 0)", reference, .5),
    ("Forward claim", "pay PAYS FIX(EQ[A])", 100 * math.exp(.005), .8),
    ("Unit payment", "pay PAYS 1", math.exp(-.025), 2e-12),
):
    product = dal.Product_New([today.AddDays(365)], [event])
    res, mc_ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithSettings(product, model, 16384, valuation=valuation, simulation=simulation),
        warmup=1,
        rounds=3,
    )
    pv = res["PV"]
    require(math.isfinite(pv) and abs(pv - expected) < tolerance, f"{label} smoke check failed")
    val_rows.append([label, "Local-vol MC", format_float(pv, 6), format_float(expected, 6), format_float(pv - expected, 6), format_ms(mc_ms)])
    perf_rows.append((f"Local-vol MC {label}", "MRG32", "16384 paths", mc_ms, "median of 3"))

print_table(
    "Valuation (USD, 16384 paths; smoke tolerances)",
    ["Product", "Method", "PV", "Reference", "Error", "Median (ms)"],
    val_rows,
    alignments=["<", "<", ">", ">", ">", ">"],
    min_widths=[16, 14, 14, 14, 14, 12],
)
report = dal.MarketIvLocalVolModelData_Get_Execution(call, model, valuation=valuation, simulation=simulation)
require(report["per_path_market_queries"] == 0 and report["prepared_columns"] == report["internal_steps"], "Preparation check failed")
for warning in model.warnings:
    print(warning)
try:
    dal.MonteCarlo_ValueWithSettings(call, model, 16, valuation=valuation, simulation=dal.MonteCarloSettings_(enable_aad=True))
except dal.MarketIvLocalVolError as error:
    require(error.code == "DerivativeUnavailable", str(error))
    print(f"{error.code}: {error.field}")
else:
    raise RuntimeError("Expected passive-only rejection")
print_performance_table(perf_rows)
print("Market-grid checks passed")
