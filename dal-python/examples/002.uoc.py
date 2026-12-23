import sys

from dal import *
from compare_aad import first_order
from table_format import current_aad_engine, measure_median_ms, measure_ms, print_performance_table, print_table


def linspace(start, stop, count):
    if count <= 1:
        return [float(start)]
    step = (stop - start) / (count - 1)
    return [start + i * step for i in range(count)]


def parse_args():
    if len(sys.argv) == 3:
        return int(sys.argv[1]), [sys.argv[2]]
    if len(sys.argv) == 2:
        return int(sys.argv[1]), ["bs", "local_vol"]
    return 14, ["bs", "local_vol"]


def build_model(model_name, spot, vol, rate, div):
    if model_name == "bs":
        return BSModelData_New(spot, vol, rate, div), "BS up-and-out call", ["spot", "vol"]
    if model_name == "local_vol":
        times = linspace(0.0, 5.0, 61)
        spots = linspace(50.0, 200.0, 31)
        vols = DoubleMatrix_(len(spots), len(times), vol)
        surface = LocalVolSurfaceData_New("uoc_vol", spots, times, vols)
        bs = BSModelData_New(spot, vol, rate, div)
        model = BSLocalVolModelData_New("uoc_local_vol", "EQ[UOC]", "USD", "W_EQ", bs, surface)
        return model, "Local-vol up-and-out call", ["spot:EQ[UOC]", "STRIKE"]
    raise ValueError(f"{model_name} is not a supported model type")


def format_result_rows(res):
    vega = 0.0
    rows = []
    for k, v in res.items():
        if k.startswith("d_lvol"):
            vega += v
        else:
            rows.append([k, f"{v:.6f}"])
    if vega != 0:
        rows.append(["d_vol", f"{vega:.6f}"])
    return rows


def run_model_case(model_name, product, n_paths, spot, vol, rate, div):
    model, label, second_order = build_model(model_name, spot, vol, rate, div)
    first_order(label, product, model, n_paths, smooth=0.1)
    plain_sim = MonteCarloSettings_(method="sobol", use_bb=False, enable_aad=False, compiled=True)
    aad2_sim = MonteCarloSettings_(
        method="sobol",
        use_bb=False,
        enable_aad=True,
        compiled=True,
        smooth=0.1,
        second_order_inputs=second_order,
    )
    _, plain_ms = measure_median_ms(
        lambda: MonteCarlo_ValueWithSettings(product, model, n_paths, simulation=plain_sim),
        warmup=1,
        rounds=3,
    )
    res, aad2_ms = (
        measure_median_ms(
            lambda: MonteCarlo_ValueWithSettings(product, model, n_paths, simulation=aad2_sim),
            warmup=1,
            rounds=3,
        )
        if model_name == "bs"
        else measure_ms(lambda: MonteCarlo_ValueWithSettings(product, model, n_paths, simulation=aad2_sim))
    )
    print_table(
        f"UOC Monte Carlo results ({model_name}, {n_paths} Sobol paths)",
        ["Result", "Value"],
        format_result_rows(res),
        alignments=["<", ">"],
        min_widths=[20, 14],
        banner=True,
    )
    note = "median of 3" if model_name == "bs" else "warmed single run"
    return [
        (f"{label} (primal)", "Primal", f"{n_paths} paths", plain_ms, "median of 3"),
        (f"{label} (AAD + d2)", current_aad_engine(), f"{n_paths} paths", aad2_ms, note),
    ]


def main():
    start = Date_(2022, 9, 15)
    maturity = Date_(2025, 9, 15)
    EvaluationDate_Set(start)

    spot, vol, rate, div = 100.0, 0.15, 0.00, 0.00
    strike, barrier = 120.0, 150.0

    n, model_names = parse_args()
    n_paths = 2**n

    event_dates = [
        "STRIKE",
        "BARRIER",
        start,
        f"START: {start} END: {maturity} FREQ: 1W",
        maturity,
    ]
    events = [
        f"{strike:.2f}",
        f"{barrier:.2f}",
        "alive = 1",
        "if spot() >= BARRIER:0.1 then alive = 0 end",
        "if spot() >= BARRIER:0.1 then alive = 0 end\ncall pays alive * MAX(spot() - STRIKE, 0.0)",
    ]
    product = Product_New(event_dates, events)

    perf_rows = []
    for model_name in model_names:
        perf_rows.extend(run_model_case(model_name, product, n_paths, spot, vol, rate, div))
    print_performance_table(perf_rows)


if __name__ == "__main__":
    main()
