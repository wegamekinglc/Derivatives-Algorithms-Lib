"""Separate the change from policy retraining and a full-repricing spot bump."""

import math

import dal
from compare_aad import first_order


exercise = "EXERCISE MAX(100 - SPOT(), 0)"
put = dal.Product_New(
    [dal.Date_(2027, 3, 27), dal.Date_(2027, 9, 28)], [exercise, exercise]
)
valuation = dal.ScriptValuationSettings_(evaluation_date=dal.Date_(2026, 9, 28))


def value(spot, mode, aad=True):
    simulation = dal.MonteCarloSettings_(
        enable_aad=aad, smooth=0.5, lsmc_training_paths=4096, lsmc_policy_risk_mode=mode
    )
    return dal.MonteCarlo_ValueWithSettings(
        put, dal.BSModelData_New(spot, 0.2, 0.05, 0.0), 4096,
        valuation=valuation, simulation=simulation,
    )


hard = value(100.0, "Frozen", aad=False)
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
up, down = (value(100.0 + offset, "Frozen")["PV"] for offset in (step, -step))
delta = (up - down) / (2 * step)
gamma = (up - 2 * frozen["PV"] + down) / step**2
if not all(math.isfinite(x) for x in (adjustment, delta, gamma)) or not -1 < delta < 0:
    raise RuntimeError("Unexpected put risk")
print(f"Hard PV={hard['PV']:.8f}, smooth PV={frozen['PV']:.8f}")
print(f"Frozen delta={frozen['d_spot']:.8f}, policy={adjustment:+.8f}, total={retrained['d_spot']:.8f}")
print(f"Policy attribution checked, full repricing delta={delta:.8f}, gamma={gamma:.8f}")
