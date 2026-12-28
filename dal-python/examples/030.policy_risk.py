"""Separate the change from policy retraining and a full-repricing spot bump."""

import math

import dal
from compare_aad import first_order
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table


exercise = "EXERCISE MAX(100 - SPOT(), 0)"
put = dal.Product_New(
    [dal.Date_(2027, 3, 27), dal.Date_(2027, 9, 28)], [exercise, exercise]
)
valuation = dal.ScriptValuationSettings_(evaluation_date=dal.Date_(2026, 9, 28))


def value(spot, mode, aad=True):
    simulation = dal.MonteCarloSettings_(
        enable_aad=aad, compiled=True, smooth=0.5, lsmc_training_paths=4096, lsmc_policy_risk_mode=mode
    )
    return dal.MonteCarlo_ValueWithSettings(
        put, dal.BSModelData_New(spot, 0.2, 0.05, 0.0), 4096,
        valuation=valuation, simulation=simulation,
    )


hard, hard_ms = measure_median_ms(lambda: value(100.0, "Frozen", aad=False), warmup=1, rounds=3)
model = dal.BSModelData_New(100.0, 0.2, 0.05, 0.0)
frozen, retrained = (
    first_order(mode, put, model, 4096, valuation=valuation, smooth=0.5,
                lsmc_training_paths=4096, lsmc_policy_risk_mode=mode)
    for mode in ("Frozen", "RetrainedBump")
)
if frozen["PV"] != retrained["PV"]:
    raise RuntimeError("The policy risk mode changed the base value")
adjustment = retrained["d_spot"] - frozen["d_spot"]
# Each new valuation trains at its own initial spot. Frozen refers to differentiation within that call.
step = 0.5
(up, down), bump_ms = measure_median_ms(
    lambda: tuple(value(100.0 + offset, "Frozen", aad=False)["PV"] for offset in (step, -step)),
    warmup=1,
    rounds=3,
)
delta = (up - down) / (2 * step)
gamma = (up - 2 * frozen["PV"] + down) / step**2
if not all(math.isfinite(x) for x in (adjustment, delta, gamma)) or not -1 < delta < 0:
    raise RuntimeError("Unexpected put risk")

print_table(
    "LSMC policy risk attribution (Bermudan put, 4096 paths)",
    ["Quantity", "Value"],
    [
        ["Hard-exercise PV", f"{hard['PV']:.8f}"],
        ["Smoothed-exercise PV", f"{frozen['PV']:.8f}"],
        ["Frozen-policy AAD Delta", f"{frozen['d_spot']:.8f}"],
        ["Policy-retraining adjustment", f"{adjustment:+.8f}"],
        ["RetrainedBump total Delta", f"{retrained['d_spot']:.8f}"],
        ["Full-repricing bump Delta", f"{delta:.8f}"],
        ["Full-repricing bump Gamma", f"{gamma:.8f}"],
    ],
    alignments=["<", ">"],
    min_widths=[30, 16],
)
print_performance_table(
    [
        ("Hard LSMC primal", "Primal", "4096 paths", hard_ms, "median of 3"),
        ("Central spot bump (2x LSMC)", "FiniteDiff", "2x 4096 paths", bump_ms, "median of 3"),
    ]
)
print(f"Policy attribution checked, full repricing delta={delta:.8f}, gamma={gamma:.8f}")
