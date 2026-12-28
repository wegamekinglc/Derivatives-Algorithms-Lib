"""Compute Volga for a smooth terminal payoff through ordinary script Monte Carlo."""

import math

import dal
from compare_aad import first_order
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table


def common_path_reference(point, time, strike, paths):
    spot, vol, rate, dividend = point
    normals = dal.SobolRSG_Get_Normal(dal.SobolRSG_New(0, 1), paths)
    root_time = math.sqrt(time)
    values, vegas, volgas = [], [], []
    for i in range(paths):
        z = normals(i, 0)
        terminal = spot * math.exp((rate - dividend - 0.5 * vol * vol) * time + vol * root_time * z)
        value = math.exp(-rate * time) * terminal**2 / strike
        slope = 2.0 * (root_time * z - vol * time)
        values.append(value)
        vegas.append(value * slope)
        volgas.append(value * (slope * slope - 2.0 * time))
    return tuple(math.fsum(samples) / paths for samples in (values, vegas, volgas))


def main():
    today = dal.Date_(2026, 1, 2)
    maturity = dal.Date_(2027, 1, 2)
    point = (103.0, 0.24, 0.04, 0.01)
    strike, paths = 100.0, 4096
    product = dal.Product_New(["K", maturity], [str(strike), "pay PAYS spot() * spot() / K"])
    model = dal.BSModelData_New(*point)
    valuation = dal.ScriptValuationSettings_(evaluation_date=today)
    first_order("Terminal quadratic", product, model, paths, valuation=valuation)
    simulation = dal.MonteCarloSettings_(enable_aad=True, compiled=True, second_order_inputs=["vol"])
    result, aad2_ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithSettings(product, model, paths, valuation=valuation, simulation=simulation),
        warmup=1,
        rounds=5,
    )
    volga = result["d2_vol"]
    reference, ref_ms = measure_median_ms(
        lambda: common_path_reference(point, (maturity - today) / 365.0, strike, paths),
        warmup=1,
        rounds=3,
    )
    rows = []
    for name, actual, expected in zip(("PV", "Vega", "Volga"), (result["PV"], result["d_vol"], volga), reference):
        if not math.isclose(actual, expected, rel_tol=1e-11, abs_tol=1e-10):
            raise ValueError(f"{name} differs from the common-path reference: {actual} vs {expected}")
        rows.append([name, f"{actual:.8f}", f"{expected:.8f}", f"{abs(actual - expected):.3e}"])
    print_table(
        f"Smooth terminal payoff S(T)^2 / {strike:g} ({paths:,} Sobol paths)",
        ["Quantity", "Monte Carlo AAD", "Pathwise formula", "Abs error"],
        rows,
        alignments=["<", ">", ">", ">"],
        min_widths=[10, 18, 18, 12],
    )
    print_performance_table(
        [
            ("MC AAD + Volga (d2_vol)", current_aad_engine(), f"{paths} Sobol paths", aad2_ms, "median of 5"),
            ("Python pathwise formula", "Python", f"{paths} Sobol paths", ref_ms, "median of 3"),
        ]
    )


if __name__ == "__main__":
    main()
