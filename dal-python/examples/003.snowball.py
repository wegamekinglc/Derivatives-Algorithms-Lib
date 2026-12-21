import datetime as dt
from dal import *
from float_format import format_float
from compare_aad import first_order

spot = 1.00
vol = 0.15
rate = 0.0
div = 0.0
ko = 1.00
ki = 0.88
coupon = 0.069
today = dt.date(2023, 3, 1)
maturity = dt.date(2025, 3, 1)

event_dates = []
event_dates = ["KI", "KO", "STRIKE", "COUPON"] + [Date_(today.year, today.month, today.day)]
start = event_dates[4]

EvaluationDate_Set(start)
events = [f"{ki:.6f}", f"{ko:.6f}", f"{spot:.6f}", f"{coupon:.6f}", "alive = 1 is_ki = 0"]

n_paths = 2 ** 20
use_bb = False
rsg = "sobol"
freq = "1M"

event_dates.append(f"START: 2023-06-01 END: 2025-02-01 FREQ: {freq}")
events.append(
    f"""
    if spot() < KI:0.001 then is_ki = 1 end
    if spot() > KO:0.001 then call pays alive * COUPON * DCF(ACT365F, {start}, PeriodEnd) alive = 0 end
    """)

event_dates.append(Date_(maturity.year, maturity.month, maturity.day))
events.append(
    f"""
    if spot() < KI:0.001 then is_ki = 1 end
    if spot() > KO:0.001 then call pays alive * COUPON * DCF(ACT365F, {start}, {event_dates[-1]}) alive = 0 end
    call pays alive * is_ki * (spot() - STRIKE) + alive * (1.000000 - is_ki) * COUPON * DCF(ACT365F, {start}, {event_dates[-1]})
    """
)

print("\n" + "=" * 70)
print("  Model Parameters")
print("=" * 70 + "\n")
print(f"rate : {format_float(rate * 100)}%")
print(f"div  : {format_float(div * 100)}%")
print(f"vol  : {format_float(vol * 100)}%\n")

print("\n" + "=" * 70)
print("  Product Description")
print("=" * 70 + "\n")
print(f"NPV date  : {event_dates[4]}")
print(f"Maturity  : {event_dates[-1]}")
print(f"knock in  : {format_float(ki)}")
print(f"knock out : {format_float(ko)}")
print(f"# of obs  : {(len(event_dates) - 4) * 12 if freq == '1M' else (len(event_dates) - 4) * 51}")
print(f"# of paths: {n_paths}\n")


product = Product_New(event_dates, events)
model = BSModelData_New(spot, vol, rate, div)

print("\n" + "=" * 70)
print("  Product Evaluation")
print("=" * 70 + "\n")
first_order("Snowball", product, model, n_paths, smooth=0.001)
now = dt.datetime.now()
res = MonteCarlo_ValueWithSettings(product, model, n_paths)
all_res = {"Non-AAD": [res["PV"], float("nan"), float("nan"), float("nan"), float("nan"), float("nan"), float("nan"),
                       (dt.datetime.now() - now).total_seconds() * 1000]}

now = dt.datetime.now()
res = MonteCarlo_ValueWithSettings(
    product,
    model,
    n_paths,
    simulation=MonteCarloSettings_(smooth=0.001, second_order_inputs=["spot", "vol"]),
)
all_res["AAD + d2"] = [res["PV"], res["d_spot"], res["d_vol"], res["d2_spot"], res["d2_vol"], res["d_rate"],
                        res["d_div"], (dt.datetime.now() - now).total_seconds() * 1000]

labels = ["NPV", "delta", "vega", "gamma", "volga", "dP/dR", "dP/dDiv", "Elapsed (ms)"]
print(f"{'Method':<14}" + "".join(f"{label:>16}" for label in labels))
print("-" * 110)
for method, values in all_res.items():
    print(f"{method:<14}" + "".join(f"{value:>16.6f}" for value in values))
print("-" * 110)
