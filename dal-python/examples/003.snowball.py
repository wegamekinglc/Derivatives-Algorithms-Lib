import datetime as dt
from dal import *
from float_format import format_float
from compare_aad import first_order
from table_format import current_aad_engine, format_ms, measure_ms, print_performance_table, print_table

spot = 1.00
vol = 0.15
rate = 0.0
div = 0.0
ko = 1.00
ki = 0.88
coupon = 0.069
today = dt.date(2023, 3, 1)
maturity = dt.date(2025, 3, 1)

event_dates = ["KI", "KO", "STRIKE", "COUPON"] + [Date_(today.year, today.month, today.day)]
start = event_dates[4]

EvaluationDate_Set(start)
events = [f"{ki:.6f}", f"{ko:.6f}", f"{spot:.6f}", f"{coupon:.6f}", "alive = 1 is_ki = 0"]

n_paths = 2 ** 20
freq = "1M"

event_dates.append(f"START: 2023-06-01 END: 2025-02-01 FREQ: {freq}")
events.append(
    f"""
    if spot() < KI:0.001 then is_ki = 1 end
    if spot() > KO:0.001 then call pays alive * COUPON * DCF(ACT365F, {start}, PeriodEnd) alive = 0 end
    """
)

event_dates.append(Date_(maturity.year, maturity.month, maturity.day))
events.append(
    f"""
    if spot() < KI:0.001 then is_ki = 1 end
    if spot() > KO:0.001 then call pays alive * COUPON * DCF(ACT365F, {start}, {event_dates[-1]}) alive = 0 end
    call pays alive * is_ki * (spot() - STRIKE) + alive * (1.000000 - is_ki) * COUPON * DCF(ACT365F, {start}, {event_dates[-1]})
    """
)

print_table(
    "Snowball model & product specification",
    ["Parameter", "Value"],
    [
        ["Rate / Div / Vol", f"{format_float(rate * 100)}% / {format_float(div * 100)}% / {format_float(vol * 100)}%"],
        ["Valuation / Maturity", f"{event_dates[4]} -> {event_dates[-1]}"],
        ["Knock-in / Knock-out", f"{format_float(ki)} / {format_float(ko)}"],
        ["Observations / Paths", f"{(len(event_dates) - 4) * 12 if freq == '1M' else (len(event_dates) - 4) * 51} / {n_paths}"],
    ],
    alignments=["<", ">"],
    min_widths=[24, 28],
    banner=True,
)

product = Product_New(event_dates, events)
model = BSModelData_New(spot, vol, rate, div)

first_order("Snowball", product, model, n_paths, smooth=0.001)
plain_res, plain_ms = measure_ms(
    lambda: MonteCarlo_ValueWithSettings(
        product, model, n_paths, simulation=MonteCarloSettings_(enable_aad=False, compiled=True)
    )
)
aad2_res, aad2_ms = measure_ms(
    lambda: MonteCarlo_ValueWithSettings(
        product,
        model,
        n_paths,
        simulation=MonteCarloSettings_(enable_aad=True, compiled=True, smooth=0.001, second_order_inputs=["spot", "vol"]),
    )
)

print_table(
    "Snowball product evaluation",
    ["Method", "NPV", "Delta", "Vega", "Gamma", "Volga", "dP/dR", "dP/dDiv", "Elapsed (ms)"],
    [
        ["Non-AAD", f"{plain_res['PV']:.6f}", "-", "-", "-", "-", "-", "-", format_ms(plain_ms)],
        [
            "AAD + d2",
            f"{aad2_res['PV']:.6f}",
            f"{aad2_res['d_spot']:.6f}",
            f"{aad2_res['d_vol']:.6f}",
            f"{aad2_res['d2_spot']:.6f}",
            f"{aad2_res['d2_vol']:.6f}",
            f"{aad2_res['d_rate']:.6f}",
            f"{aad2_res['d_div']:.6f}",
            format_ms(aad2_ms),
        ],
    ],
    alignments=["<", ">", ">", ">", ">", ">", ">", ">", ">"],
    min_widths=[12, 10, 10, 10, 10, 10, 10, 10, 12],
)
print_performance_table(
    [
        ("Snowball primal (double)", "Primal", f"{n_paths} Sobol paths", plain_ms, ""),
        ("Snowball AAD + 2nd-order", current_aad_engine(), f"{n_paths} Sobol paths", aad2_ms, "spot + vol d2"),
    ]
)
