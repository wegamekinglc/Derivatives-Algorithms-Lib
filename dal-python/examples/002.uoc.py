import sys

from dal import *
import numpy as np
from compare_aad import first_order

start = Date_(2022, 9, 15)
maturity = Date_(2025, 9, 15)
EvaluationDate_Set(start)

spot = 100.0
vol = 0.15
rate = 0.00
div = 0.00
strike = 120.0
barrier = 150.0

n = int(sys.argv[1]) if len(sys.argv) == 3 else int(input("Plz input # of paths (power of 2):"))
n_paths = 2**n
use_bb = False
rsg = "sobol"
model_name = sys.argv[2] if len(sys.argv) == 3 else input("Plz input model name:")

event_dates = ["STRIKE", "BARRIER", start]
events = [f"{strike:.2f}", f"{barrier:.2f}", "alive = 1"]
event_dates.append(f"START: {start} END: {maturity} FREQ: 1W")
events.append("if spot() >= BARRIER:0.1 then alive = 0 end")
event_dates.append(maturity)
events.append(
    f"if spot() >= BARRIER:0.1 then alive = 0 end\ncall pays alive * MAX(spot() - STRIKE, 0.0)"
)
product = Product_New(event_dates, events)

if model_name == "bs":
    model = BSModelData_New(spot, vol, rate, div)
    first_order("BS up-and-out call", product, model, n_paths, smooth=0.1)
elif model_name == "local_vol":
    times = list(np.linspace(0.0, 5.0, 61))
    spots = list(np.linspace(50.0, 200.0, 31))
    vols = DoubleMatrix_(len(spots), len(times), vol)
    surface = LocalVolSurfaceData_New("uoc_vol", spots, times, vols)
    bs = BSModelData_New(spot, vol, rate, div)
    model = BSLocalVolModelData_New(
        "uoc_local_vol", "EQ[UOC]", "USD", "W_EQ", bs, surface
    )
else:
    raise ValueError(f"{model_name} is not a supported model type")

second_order = ["spot", "vol"] if model_name == "bs" else ["spot:EQ[UOC]", "STRIKE"]
res = MonteCarlo_ValueWithSettings(
    product,
    model,
    n_paths,
    simulation=MonteCarloSettings_(smooth=0.1, second_order_inputs=second_order),
)
vega = 0.0
rows = []
for k, v in res.items():
    if k.startswith("d_lvol"):
        vega += v
    else:
        rows.append((k, v))
if vega != 0:
    rows.append(("d_vol", vega))

print("\n" + "=" * 70)
print("  UOC Monte Carlo results")
print("=" * 70 + "\n")
print(f"{'Result':<18}{'Value':>14}")
print("-" * 32)
for name, value in rows:
    print(f"{name:<18}{value:>14.4f}")
print("-" * 32)
