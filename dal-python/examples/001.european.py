from dal import *
from compare_aad import first_order

today = Date_(2022, 9, 15)
EvaluationDate_Set(today)

spot = 100.0
vol = 0.15
rate = 0.05
div = 0.03
strike = 120.0
maturity = Date_(2025, 9, 15)

n_paths = 2 ** 16
use_bb = False
rsg = "sobol"

event_dates = ["STRIKE", maturity]
events = [f"{strike}", f"call pays MAX(spot() - STRIKE, 0.0)"]

product = Product_New(event_dates, events)
model = BSModelData_New(spot, vol, rate, div)

first_order("European call", product, model, n_paths, smooth=0.25)
res = MonteCarlo_ValueWithSettings(
    product,
    model,
    n_paths,
    simulation=MonteCarloSettings_(smooth=0.25, second_order_inputs=["spot", "vol"]),
)
print("\n" + "=" * 70)
print("  European call Monte Carlo results")
print("=" * 70 + "\n")
print(f"{'Result':<18}{'Value':>14}")
print("-" * 32)
for k, v in res.items():
    print(f"{k:<18}{v:>14.4f}")
print("-" * 32)
