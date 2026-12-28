from dal import *
from compare_aad import first_order
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table

today = Date_(2022, 9, 15)
EvaluationDate_Set(today)

spot = 100.0
vol = 0.15
rate = 0.05
div = 0.03
strike = 120.0
maturity = Date_(2025, 9, 15)

n_paths = 2 ** 16
event_dates = ["STRIKE", maturity]
events = [f"{strike}", "call pays MAX(spot() - STRIKE, 0.0)"]

product = Product_New(event_dates, events)
model = BSModelData_New(spot, vol, rate, div)

first_order("European call", product, model, n_paths, smooth=0.25)
plain_sim = MonteCarloSettings_(method="sobol", use_bb=False, enable_aad=False, compiled=True)
aad2_sim = MonteCarloSettings_(
    method="sobol",
    use_bb=False,
    enable_aad=True,
    compiled=True,
    smooth=0.25,
    second_order_inputs=["spot", "vol"],
)
_, plain_ms = measure_median_ms(
    lambda: MonteCarlo_ValueWithSettings(product, model, n_paths, simulation=plain_sim),
    warmup=1,
    rounds=3,
)
res, aad2_ms = measure_median_ms(
    lambda: MonteCarlo_ValueWithSettings(product, model, n_paths, simulation=aad2_sim),
    warmup=1,
    rounds=3,
)
print_table(
    "European call Monte Carlo results",
    ["Result", "Value"],
    [[k, f"{v:.6f}"] for k, v in res.items()],
    alignments=["<", ">"],
    min_widths=[18, 14],
    banner=True,
)
print_performance_table(
    [
        ("MC primal (double)", "Primal", f"{n_paths} Sobol paths", plain_ms, "median of 3"),
        ("MC AAD + 2nd-order (spot, vol)", current_aad_engine(), f"{n_paths} Sobol paths", aad2_ms, "median of 3"),
    ]
)
