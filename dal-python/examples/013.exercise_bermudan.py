import os

import dal
from float_format import format_float
from compare_aad import first_order
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table

EVAL = dal.Date_(2026, 9, 20)
MID = dal.Date_(2027, 9, 20)
MATURITY = dal.Date_(2028, 3, 20)
SPOT, VOL, RATE, DIV, STRIKE = 100.0, 0.20, 0.05, 0.0, 100.0

# Test harnesses shrink the run with DAL_EXAMPLE_NPATHS; default keeps 2^18.
NPATHS = int(os.environ.get("DAL_EXAMPLE_NPATHS", str(2**18)))

dal.EvaluationDate_Set(EVAL)
model = dal.BSModelData_New(SPOT, VOL, RATE, DIV)

# A put exercisable on the listed dates only: EXERCISE-only products, no PAYS.
exercise = f"EXERCISE MAX({STRIKE} - spot(), 0.0)"
european = dal.Product_New([MATURITY], [exercise])  # exercise at maturity only
terminal_put = dal.Product_New([MATURITY], [f"pay PAYS MAX({STRIKE} - spot(), 0.0)"])
bermudan = dal.Product_New([MID, MATURITY], [exercise, exercise])
weekly_dates = [EVAL.AddDays(7 * week) for week in range(1, 79)]
american = dal.Product_New(weekly_dates, [exercise] * len(weekly_dates))

simulation = dal.MonteCarloSettings_(
    compiled=True, enable_aad=False, lsmc_basis_degree=3, lsmc_training_paths=min(16384, NPATHS)
)


def value(product):
    return dal.MonteCarlo_ValueWithSettings(product, model, NPATHS, simulation=simulation)["PV"]


for label, contract in (("Terminal put", terminal_put), ("Maturity exercise", european),
                        ("Bermudan put", bermudan), ("Weekly put", american)):
    first_order(label, contract, model, NPATHS, lsmc_training_paths=simulation.lsmc_training_paths)

european_pv, eu_ms = measure_median_ms(lambda: value(european), warmup=1, rounds=3)
bermudan_pv, berm_ms = measure_median_ms(lambda: value(bermudan), warmup=1, rounds=3)
american_pv, amer_ms = measure_median_ms(lambda: value(american), warmup=1, rounds=3)
terminal_risk, d2_ms = measure_median_ms(
    lambda: dal.MonteCarlo_ValueWithSettings(
        terminal_put,
        model,
        NPATHS,
        simulation=dal.MonteCarloSettings_(enable_aad=True, compiled=True, second_order_inputs=["spot", "vol"]),
    ),
    warmup=1,
    rounds=3,
)
if terminal_risk["d2_spot"] <= 0.0:
    raise RuntimeError("Terminal put Gamma must be positive")

# The weekly grid and the two-date set are not nested, so their ordering is not
# a theorem — with these fixed seeds the gap is ~0.25; the guards catch gross
# regressions. The weekly premium over the maturity-only put clears the
# half-a-percent-of-spot bar of the PDE benchmark.
if not european_pv <= bermudan_pv + 1e-3:
    raise RuntimeError(f"two-date Bermudan {bermudan_pv} below the maturity-only put {european_pv}")
if not bermudan_pv <= american_pv + 1e-3:
    raise RuntimeError(f"weekly-exercise put {american_pv} below the two-date Bermudan {bermudan_pv}")
if not american_pv - european_pv > 0.005 * SPOT:
    raise RuntimeError(f"early-exercise premium {american_pv - european_pv} under the benchmark floor")

# The simulation diagnostic runs the full valuation and reports per-date
# regression and exercise statistics (dal.script-simulation/1).
diagnostic = dal.ScriptSimulation_Explain(bermudan, model, 4096)
if diagnostic["schema"] != "dal.script-simulation/1":
    raise RuntimeError(f"unexpected schema {diagnostic['schema']!r}")
if diagnostic["n_paths"] != 4096 or len(diagnostic["exercise_events"]) != 2:
    raise RuntimeError(f"unexpected diagnostic shape: {diagnostic!r}")
rates = [event["exercise_rate"] for event in diagnostic["exercise_events"]]
if not all(0.0 < rate <= 1.0 for rate in rates):
    raise RuntimeError(f"exercise rates out of range: {rates!r}")

print_table(
    f"Early-exercise LSMC put comparison ({NPATHS} paths)",
    ["Contract", "Exercise dates", "PV", "Notes"],
    [
        ["European put (maturity only)", "1", f"{european_pv:.6f}", "-"],
        ["Bermudan put", "2", f"{bermudan_pv:.6f}", f"rates=[{', '.join(format_float(r, 4) for r in rates)}]"],
        ["American put (weekly)", str(len(weekly_dates)), f"{american_pv:.6f}", f"Early-exercise premium={american_pv - european_pv:.6f}"],
        ["Terminal put (2nd-order AAD)", "1", f"{terminal_risk['PV']:.6f}", f"Gamma={terminal_risk['d2_spot']:.6f}, Volga={terminal_risk['d2_vol']:.6f}"],
    ],
    alignments=["<", ">", ">", "<"],
    min_widths=[30, 14, 12, 34],
)
print_performance_table(
    [
        ("European LSMC (primal)", "Primal", f"{NPATHS} paths", eu_ms, "median of 3"),
        ("Bermudan LSMC (primal)", "Primal", f"{NPATHS} paths", berm_ms, "median of 3"),
        ("Weekly LSMC (primal)", "Primal", f"{NPATHS} paths", amer_ms, "median of 3"),
        ("Terminal put AAD + d2", current_aad_engine(), f"{NPATHS} paths", d2_ms, "median of 3"),
    ]
)
