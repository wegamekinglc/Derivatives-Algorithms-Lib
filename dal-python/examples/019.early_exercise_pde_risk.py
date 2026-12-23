"""Owning finite-scale PDE risks with an explicit boundary PARTIAL case."""

import dal

from float_format import format_float
from table_format import current_aad_engine, format_ms, measure_ms, print_performance_table, print_table


def valuation(style, spot=100.0):
    today, maturity = dal.Date_(2026, 10, 18), dal.Date_(2027, 10, 18)
    dates = [dal.Date_(2027, 3, 4), maturity] if style == "BERMUDAN" else []
    contract = dal.EarlyExercisePdeContract_(today, maturity, 100.0, "PUT", style, exercise_dates=dates)
    market = dal.EarlyExercisePdeMarket_(spot, 0.2, [dal.EarlyExercisePdeCarrySegment_(maturity, 0.05, 0.0)])
    return dal.EarlyExercisePdeRequest_(contract, market, settings=dal.EarlyExercisePdeSettings_(upper=400.0))


def display(label, result, elapsed_ms):
    if not result.price_available:
        raise RuntimeError("example base price unavailable")
    rows = []
    for row in result.risks:
        available = row.status in ("AVAILABLE", "AVAILABLE_EXERCISE_REGION")
        if available != (row.value is not None):
            raise RuntimeError(f"availability/value mismatch: {row.risk_id}")
        value = format_float(row.value, 6) if available else "unavailable"
        rows.append([row.risk_id, value, row.status, row.unit])
    print_table(
        f"{label}  ({result.status}, {result.method}, PV={format_float(result.price, 6)}, {format_ms(elapsed_ms)} ms)",
        ["Risk", "Value", "Status", "Unit"],
        rows,
        alignments=["<", ">", "<", "<"],
        min_widths=[20, 14, 36, 24],
    )
    print("Gamma: FINITE_SCALE_MODEL_APPROXIMATION; carry: NATIVE_MARKET_PARAMETER_PARTIAL")


def main():
    perf = []
    for style in ("BERMUDAN", "AMERICAN"):
        result, ms = measure_ms(lambda: dal.EarlyExercisePdeRiskResult_New(dal.EarlyExercisePdeRiskRequest_(valuation(style))))
        if not result.is_complete:
            raise RuntimeError(f"smooth {style} example must be complete")
        display(style, result, ms)
        perf.append((f"{style.title()} PDE risk", current_aad_engine(), "early-exercise PDE", ms, result.status))
    price = dal.EarlyExercisePdeResult_New(valuation("AMERICAN"))
    if not price.is_success:
        raise RuntimeError("boundary control price failed")
    region = price.exercise_regions[price.exercise_levels[0].region_offset]
    if region.right_clipped:
        raise RuntimeError("boundary control edge is clipped")
    spot = 0.5 * (price.grid[region.last_node] + price.grid[region.last_node + 1])
    result, b_ms = measure_ms(lambda: dal.EarlyExercisePdeRiskResult_New(dal.EarlyExercisePdeRiskRequest_(valuation("AMERICAN", spot))))
    if result.status != "PARTIAL":
        raise RuntimeError("boundary example must be PARTIAL")
    if result.risks[0].status != "UNAVAILABLE_NEAR_EXERCISE_BOUNDARY":
        raise RuntimeError("boundary Delta must be unavailable near exercise boundary")
    display("Boundary", result, b_ms)
    perf.append(("Boundary PDE risk", current_aad_engine(), "early-exercise PDE", b_ms, result.status))
    print_performance_table(perf)


if __name__ == "__main__":
    main()
