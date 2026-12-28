"""Follow a fixed coupon from the last fixing to its payment date."""

import math

import dal
from table_format import current_aad_engine, format_ms, measure_median_ms, print_performance_table, print_table


fixed = dal.Date_(2026, 9, 21)
today = dal.Date_(2026, 9, 28)
payment = dal.Date_(2027, 9, 28)
trade = dal.Product_New([fixed], ["coupon PAYS FIX(EQ[A]) ON 2027-09-28"])
model = dal.BSModelData_New(100.0, 0.2, 0.05, 0.0)
simulation = dal.MonteCarloSettings_(enable_aad=True, compiled=True)

rows = []
perf = []


def settle(stage, date, fixing, years):
    snapshot = dal.MarketFixingSnapshot_New({"EQ[A]": {dal.DateTime_(fixed, 0): fixing}})
    settings = dal.ScriptValuationSettings_(evaluation_date=date, fixings=snapshot)
    result, ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithSettings(trade, model, 128, valuation=settings, simulation=simulation),
        warmup=1,
        rounds=5,
    )
    reference = fixing * math.exp(-0.05 * years)
    for key, expected in (("PV", reference), ("d_rate", -years * reference), ("d_spot", 0)):
        if not math.isclose(result[key], expected, abs_tol=1e-10):
            raise RuntimeError(f"Unexpected {key} for fixing {fixing}: {result}")
    rows.append([stage, str(date), f"{fixing:.2f}", f"{result['PV']:.8f}", f"{result['d_rate']:.8f}", format_ms(ms)])
    perf.append((stage, current_aad_engine(), "128 paths", ms, "median of 5"))
    return result


original = settle("Initial fixing", today, 91.0, 1.0)
settle("Corrected fixing", today, 105.0, 1.0)
if settle("Replayed fixing", today, 91.0, 1.0) != original:
    raise RuntimeError("Repricing with the original fixing changed the result")
settle("Payment date", payment, 91.0, 0.0)
print_table(
    "Fixed coupon lifecycle from fixing to payment",
    ["Stage", "Eval date", "Fixing", "PV", "d_rate", "Median (ms)"],
    rows,
    alignments=["<", "<", ">", ">", ">", ">"],
    min_widths=[18, 12, 8, 14, 14, 12],
)
print_performance_table(perf)
print("Settlement and risk checked")
