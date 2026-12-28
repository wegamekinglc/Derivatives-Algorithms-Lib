"""Reconcile the output of the C++ valuation lab with independent identities."""

import math
from statistics import NormalDist
import sys

from table_format import measure_ms, print_performance_table, print_table


def read_results(lines):
    values = {}
    for line in lines:
        if line.startswith("LAB,"):
            _, name, raw = line.split(",")
            value = float(raw)
            if name in values or not math.isfinite(value):
                raise ValueError(f"Invalid or duplicate metric {name}")
            values[name] = value
    return values


def put(spot):
    normal = NormalDist()
    d1 = (math.log(spot / 100) + 0.05 + 0.2**2 / 2) / 0.2
    return 100 * math.exp(-0.05) * normal.cdf(0.2 - d1) - spot * normal.cdf(-d1)


def reconcile(v):
    rows = []

    def check(name, expected, tolerance=1e-9):
        actual = v[name]
        if not math.isclose(actual, expected, abs_tol=tolerance, rel_tol=0):
            raise ValueError(f"{name} = {actual}, expected {expected} within {tolerance}")
        rows.append([name, f"{actual:.9f}", f"{expected:.9f}", f"{actual - expected:+.2e}", f"{tolerance:.0e}"])

    check("replayed_pv", 91 * math.exp(-0.05))
    check("corrected_pv", 105 * math.exp(-0.05))
    check("european_pv", put(100))
    check("same_engine_pv", put(105))
    check("bermudan_lsmc", v["bermudan_pde"], 0.05)
    check("retrained_delta", v["frozen_delta"] + v["policy_delta"])
    check("full_change", v["linear_change"], 1e-8)
    check("stress_change", put((100 + 10) * 0.8) - put(100))
    check("shifted_quote", 0.04 + (10 - 2) / 10000)
    check("refit_change", v["swap_change"] + v["put_change"])

    accrual = 91 / 365
    spread = (math.exp(0.10 * 91 / 731) - math.exp(0.08 * 91 / 731)) / accrual
    check("delivery_replay", spread * math.exp(-0.04 * 456 / 731))
    check("delivered_coupon", 0.03 * math.exp(-0.04))
    quanto = 100 * math.exp(0.03 - 0.01 - 0.05 - 0.4 * 0.1 * 0.2)
    check("quanto_pv", quanto, 0.02)
    check("quanto_fx_vega", -0.4 * 0.2 * quanto, 0.02)
    check("converted_pv", 120 * math.exp(-0.01), 0.03)
    check("converted_fx_delta", 100 * math.exp(-0.01), 0.03)

    check("survival_year2", math.exp(-v["hazard_year1"] - v["hazard_year2"]))
    check("par_spread", 0.015)
    check("buyer_pv", (120 - 150) * v["spread_pv01"], 1e-6)
    check("release_change", (108 - 105) / 100 * 1000 * 0.98)
    prepaid = (100 - 2 * math.exp(-0.05 * 210 / 365)) * 0.9 - math.exp(-0.05 * 455 / 365)
    check("dividend_forward", prepaid * math.exp(0.05))
    check("dividend_pv", prepaid - 90 * math.exp(-0.05))

    print_table(
        "Valuation lab independent identity crosscheck",
        ["Metric", "Actual", "Expected", "Difference", "Tolerance"],
        rows,
        alignments=["<", ">", ">", ">", ">"],
        min_widths=[22, 16, 16, 12, 10],
    )
    return len(rows)


if __name__ == "__main__":
    values, read_ms = measure_ms(lambda: read_results(sys.stdin))
    n_checks, check_ms = measure_ms(lambda: reconcile(values))
    print_performance_table(
        [
            ("Parse LAB stdin stream", "Python", f"{len(values)} metrics", read_ms, ""),
            ("Reconcile analytical identities", "Python", f"{n_checks} checks", check_ms, ""),
        ]
    )
