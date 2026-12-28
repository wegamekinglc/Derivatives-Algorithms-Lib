"""Keep each exercise calendar fixed while comparing eligible pricing methods."""

import math

import dal
from table_format import format_ms, measure_median_ms, print_performance_table, print_table


today = dal.Date_(2026, 9, 28)
first = dal.Date_(2027, 3, 27)
expiry = dal.Date_(2027, 9, 28)
model = dal.BSModelData_New(100.0, 0.2, 0.05, 0.0)
perf_rows = []


def compare(label, dates, selected, tolerance):
    put = dal.EquityVanilla_New("PUT", 100.0, dates)
    request = dal.PricingRequest_New(put, model, today, paths=65536)
    reference = dal.ValueByPricingMethod(request)
    if reference["method"] != selected:
        raise RuntimeError(f"Unexpected default method {reference}")
    rows = []
    for row in dal.InspectPricingMethods(request):
        if row["reason"]:
            rows.append([row["method"], "declined", "-", "-", "-", row["reason"]])
            continue
        result, ms = measure_median_ms(
            lambda m=row["method"]: dal.ValueByPricingMethod(request, m), warmup=1, rounds=3
        )
        difference = result["price"] - reference["price"]
        if not math.isclose(result["price"], reference["price"], rel_tol=0, abs_tol=tolerance):
            raise RuntimeError(f"{result['engine']} exceeded the same-calendar tolerance")
        rows.append([result["engine"], "eligible", f"{result['price']:.8f}", f"{difference:+.8f}", format_ms(ms), "-"])
        perf_rows.append((f"{label}: {result['engine']}", result["engine"], f"{len(dates)} date(s)", ms, "median of 3"))
    print_table(
        f"{label} ({len(dates)} exercise date(s), default={selected})",
        ["Engine / Method", "Status", "PV", "Diff vs default", "Median (ms)", "Reason"],
        rows,
        alignments=["<", "<", ">", ">", ">", "<"],
        min_widths=[18, 10, 12, 15, 12, 12],
    )
    return reference["price"]


european = compare("European put", [expiry], "Analytic", 0.01)
bermudan = compare("Bermudan put", [first, expiry], "PDE", 0.05)
if not math.isclose(european, 5.5735260223, abs_tol=1e-8) or bermudan <= european:
    raise RuntimeError("Expected the Black put and a positive early-exercise premium")
print_performance_table(perf_rows)
print(f"Exercise calendars checked, premium={bermudan - european:.8f}")
