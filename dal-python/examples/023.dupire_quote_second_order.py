"""Fixed-plan Dupire quote Greeks from the installed dal package."""

import dal

from float_format import format_float
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table


def main():
    base = dal.BSModelData_New(100.0, 0.20, 0.05, 0.02)
    inputs = dal.DupireRiskInputs_(
        quote_strikes=[75.0, 105.0, 135.0],
        quote_maturities=[0.4, 1.2],
        quote_spreads=dal.DoubleMatrix_([[0.008, 0.012], [0.0, 0.004], [0.006, 0.009]]),
        inclusion_spots=list(range(60, 141, 10)),
        max_spot_spacing=10.0,
        inclusion_times=[0.5, 1.0],
        max_time_spacing=0.5,
    )
    calibration, cal_ms = measure_median_ms(lambda: dal.DupireCalibration_New(base, inputs), warmup=1, rounds=3)
    plan, plan_ms = measure_median_ms(
        lambda: dal.DupireQuoteSecondOrderPlan_New(
            calibration, strike=105.0, maturity=1.0, underlying_id="EQ", currency="USD", grid=(0.8, 81, 64)
        ),
        warmup=1,
        rounds=3,
    )

    axis = plan.input_axis
    e3 = [0, 0, 0, 1, 0, 0]
    e2 = [0, 0, 1, 0, 0, 0]
    mixed = [0.5, -0.25, -0.5, 1.0, 0.25, -0.5]
    single, one_ms = measure_median_ms(
        lambda: dal.DupireQuoteSecondOrderResult_New(plan, input_axis=axis, directions=dal.DoubleMatrix_([e3])),
        warmup=1,
        rounds=3,
    )
    risk, three_ms = measure_median_ms(
        lambda: dal.DupireQuoteSecondOrderResult_New(plan, input_axis=axis, directions=dal.DoubleMatrix_([e3, e2, mixed])),
        warmup=1,
        rounds=3,
    )
    products = risk.hessian_products

    print(f"PV (USD) {risk.value:.8f}  |  Quote unit: {risk.quote_unit}")
    print(f"One direction: {single.method}  |  Three directions: {risk.method}")
    rows = [
        [
            quote_id,
            f"{strike:.0f}",
            f"{maturity:.1f}",
            format_float(vega, 8),
            format_float(products[0, col], 8),
            format_float(products[1, col], 8),
            format_float(products[2, col], 8),
        ]
        for col, ((quote_id, strike, maturity), vega) in enumerate(zip(risk.input_axis, risk.gradient))
    ]
    print_table(
        "Fixed-plan Dupire quote Greeks (Vega & directional Hessian products)",
        ["Quote", "Strike", "Years", "Vega", "H e3", "H e2", "H mixed"],
        rows,
        alignments=["<", ">", ">", ">", ">", ">", ">"],
        min_widths=[8, 6, 6, 14, 14, 14, 14],
    )
    print(f"Volga (quote:3)={products[0, 3]:.8f}  |  Cross-tenor (3,2)={products[0, 2]:.8f}  |  "
          f"Cross-strike (3,1)={products[0, 1]:.8f}  |  Mixed={risk.directional_derivatives[2]:.8f}")
    print_performance_table(
        [
            ("Dupire calibration", "Native C++", "6 vol quotes", cal_ms, "median of 3"),
            ("Second-order plan setup", current_aad_engine(), "81x64 PDE grid", plan_ms, "median of 3"),
            ("1-direction Hessian product", current_aad_engine(), "1 direction", one_ms, single.method),
            ("3-direction Hessian products", current_aad_engine(), "3 directions", three_ms, risk.method),
        ]
    )


if __name__ == "__main__":
    main()
