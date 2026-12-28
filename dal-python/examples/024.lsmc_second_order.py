"""Price two Bermudan products with frozen-policy native second-order risk."""

import dal
from compare_aad import first_order
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table


def bermudan_put():
    today = dal.Date_(2026, 10, 10)
    exercise = "EXERCISE MAX(100 - spot(), 0)"
    product = dal.Product_New([dal.Date_(2027, 4, 10), dal.Date_(2027, 10, 10)], [exercise, exercise])
    model = dal.BSModelData_New(spot=100.0, vol=0.20, rate=0.05, div=0.0)
    return product, model, today, 2.0, ["spot", "vol"]


def bermudan_swaption():
    today = dal.Date_(2026, 9, 28)
    horizon = dal.Date_(2034, 9, 28)
    years = (horizon - today) / 365.0
    curve = dal.GSRCurveData_New(
        "curve", today, "USD", [today, horizon], [0.0, -0.02 * years],
        ["3M"], dal.DoubleMatrix_([[0.0, -0.03 * years]]),
    )
    vol = dal.GSRVolData_New("vol", [today], [0.01], [today], [1.0])
    model = dal.GSRModelData_New("gsr", curve, vol)
    first = (
        "s = FIX(IR[USD,SWAP,2Y,2027-09-28]) "
        "a = 0.5 * (FIX(IR[USD,DF,2028-03-28]) + FIX(IR[USD,DF,2028-09-28]) "
        "+ FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])) "
        "EXERCISE MAX((s-K)*a, 0)"
    )
    last = (
        "s = FIX(IR[USD,SWAP,1Y,2028-09-28]) "
        "a = 0.5 * (FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])) "
        "pay PAYS MAX((s-K)*a, 0)"
    )
    product = dal.Product_New(
        ["K", dal.Date_(2027, 9, 28), dal.Date_(2028, 9, 28)],
        ["0.03", first, last],
        settings=dal.ScriptProductSettings_(regression_features=["VAR[s]"]),
    )
    return product, model, today, 2e-4, ["g:2026-09-28", "logdf:OIS:2034-09-28", "K"]


def show(label, fixture, perf):
    product, model, today, width, axes = fixture
    valuation = dal.ScriptValuationSettings_(evaluation_date=today)
    simulation = dal.MonteCarloSettings_(
        enable_aad=True, compiled=True, lsmc_policy_risk_mode="Frozen", smooth=width,
        lsmc_training_paths=4096, second_order_inputs=axes,
    )
    first_order(label, product, model, 4096, valuation=valuation, smooth=width, lsmc_training_paths=4096)
    result, ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithRisk(product, model, 4096, valuation=valuation, simulation=simulation),
        warmup=1,
        rounds=3,
    )
    print_table(
        f"{label}  (PV={result.legacy_values['PV']:.12g})",
        ["Risk coordinate", "First derivative", "Second derivative"],
        [
            [axis, f"{result.legacy_values['d_' + axis]:.12g}", f"{curvature:.12g}"]
            for axis, curvature in zip(result.second_order_names, result.second_order_values)
        ],
        alignments=["<", ">", ">"],
        min_widths=[24, 18, 18],
    )
    perf.append((f"{label} (2nd-order LSMC)", current_aad_engine(), "4096-path LSMC", ms, "median of 3"))


if __name__ == "__main__":
    perf_rows = []
    show("Black-Scholes Bermudan put", bermudan_put(), perf_rows)
    show("One-factor GSR Bermudan swaption", bermudan_swaption(), perf_rows)
    print_performance_table(perf_rows)
