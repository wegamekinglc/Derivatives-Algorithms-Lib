"""Compute Volga for a smooth terminal payoff through ordinary script Monte Carlo."""

import math

import dal
from compare_aad import first_order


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
    result = dal.MonteCarlo_ValueWithSettings(
        product,
        model,
        paths,
        valuation=valuation,
        simulation=dal.MonteCarloSettings_(compiled=True, second_order_inputs=["vol"]),
    )
    volga = result["d2_vol"]
    reference = common_path_reference(point, (maturity - today) / 365.0, strike, paths)
    print(f"Smooth terminal payoff S(T)^2 / {strike:g}, {paths:,} Sobol paths")
    print(f"{'Quantity':<12}{'Monte Carlo AAD':>20}{'Pathwise formula':>20}")
    for name, actual, expected in zip(("PV", "Vega", "Volga"), (result["PV"], result["d_vol"], volga), reference):
        if not math.isclose(actual, expected, rel_tol=1e-11, abs_tol=1e-10):
            raise ValueError(f"{name} differs from the common-path reference: {actual} vs {expected}")
        print(f"{name:<12}{actual:>20.8f}{expected:>20.8f}")


if __name__ == "__main__":
    main()
