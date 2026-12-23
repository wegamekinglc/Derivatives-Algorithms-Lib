"""Owning risk, shared portfolios, selected second-order Monte Carlo risk and fixed-grid PDE risk."""

import math

import dal
from compare_aad import first_order
from risk_report import compare, print_reference_footer, print_reference_header
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table


VALUATION = dal.ScriptValuationSettings_(evaluation_date=dal.Date_(2026, 10, 10))
MATURITY = dal.Date_(2027, 10, 10)


def weighted_and_blocked_risk(perf):
    product = dal.Product_New(
        ["X", "Y", MATURITY], ["2", "3", "a = X * Y b = X + Y pay PAYS 5"]
    )
    model = dal.BSModelData_New(100.0, 0.2, 0.0, 0.0)
    selection = dict(outputs=["output:0", "output:1", "payoff"], inputs=["constant:0", "constant:1"])
    rows, jac_ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithJacobianRisk(
            product, model, 33, valuation=VALUATION,
            request=dal.JacobianRiskRequest_(**selection, max_block_width=2),
        ),
        warmup=1,
        rounds=3,
    )
    weighted, wt_ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithWeightedRisk(
            product, model, 33, valuation=VALUATION,
            request=dal.WeightedRiskRequest_(**selection, weights=[2.0, -1.0, 0.5]),
        ),
        warmup=1,
        rounds=3,
    )
    compare("Weighted value: 2XY-X-Y+2.5", weighted.weighted_value, 9.5)
    for column, expected in enumerate([5.0, 3.0]):
        compare(f"Weighted gradient column {column}", weighted.jacobian[0, column], expected)
        transpose_sum = sum(weight * rows.jacobian[row, column] for row, weight in enumerate(weighted.weights))
        compare(f"J transpose weights column {column}", transpose_sum, expected)
    perf.append(("Blocked Jacobian MC", current_aad_engine(), "33 paths, 3x2", jac_ms, "median of 3"))
    perf.append(("Weighted risk MC", current_aad_engine(), "33 paths, 3 outputs", wt_ms, "median of 3"))


def shared_owner_portfolio(perf):
    products = [dal.Product_New([MATURITY], [event]) for event in
                ["pay PAYS 2 * spot() + 5", "pay PAYS 3 * spot() + 7"]]
    model = dal.BSModelData_New(100.0, 0.0, 0.0, 0.0)
    portfolio = dal.ScriptPortfolio_New(["A", "B"], products, [model, model])
    risk, port_ms = measure_median_ms(
        lambda: dal.PortfolioMonteCarlo_ValueWithWeightedRisk(
            portfolio, 33, valuation=VALUATION,
            request=dal.PortfolioWeightedRiskRequest_(
                outputs=["trade:0:payoff", "trade:1:payoff"], weights=[2.0, -1.0],
                inputs=["model:0:parameter:0"],
            ),
        ),
        warmup=1,
        rounds=3,
    )
    compare("Shared-owner portfolio PV", risk.weighted_value, 103.0)
    compare("Shared-owner portfolio Delta", risk.jacobian[0, 0], 1.0)
    if risk.provenance.model_owners != [0, 0]:
        raise RuntimeError("Expected one shared model owner")
    perf.append(("Shared-owner portfolio MC", current_aad_engine(), "2 trades, 33 paths", port_ms, "median of 3"))


def monte_carlo_second_order(perf):
    product = dal.Product_New(["SCALE", MATURITY], ["2", "pay PAYS SCALE * (spot() * spot())"])
    model = dal.BSModelData_New(100.0, 0.2, 0.03, 0.01)
    first_order("Quadratic", product, model, 33, valuation=VALUATION)
    risk, d2_ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithSettings(
            product, model, 33, valuation=VALUATION,
            simulation=dal.MonteCarloSettings_(enable_aad=True, compiled=True, second_order_inputs=["spot", "SCALE"]),
        ),
        warmup=1,
        rounds=3,
    )
    print_reference_header("Monte Carlo second-order reference checks")
    compare("Common-path spot Delta", risk["d_spot"], 2 * risk["PV"] / 100.0)
    compare("Common-path spot Gamma", risk["d2_spot"], 2 * risk["PV"] / 100.0 ** 2)
    compare("Scale curvature", risk["d2_SCALE"], 0.0)
    print_reference_footer()
    perf.append(("MC 2nd-order (spot, SCALE)", current_aad_engine(), "33 paths", d2_ms, "median of 3"))


def pde_risk(perf):
    risk, pde_ms = measure_median_ms(
        lambda: dal.EuropeanPdeRiskResult_New(
            0.05, 0.20, 110.0, settings=dal.EuropeanPdeSettings_(grid_points=65, ordinary_steps=64)
        ),
        warmup=1,
        rounds=5,
    )
    rows = []
    for row, payoff in enumerate(risk.payoff_labels):
        values = [risk.prices[row], *risk.jacobian.to_rows()[row]]
        if not all(math.isfinite(value) for value in values):
            raise RuntimeError("Expected finite fixed-grid PDE result")
        rows.append([payoff, *(f"{value:.8f}" for value in values)])
    print_table(
        "Fixed-grid European PDE: PV and raw derivatives at the reported spot",
        ["Payoff", "PV", "dPV/dRate", "dPV/dVol", "dPV/dStrike"],
        rows,
        alignments=["<", ">", ">", ">", ">"],
        min_widths=[12, 14, 14, 14, 14],
    )
    print(f"Spot {risk.spot}; derivatives hold the mesh fixed. Assess grid convergence separately.")
    perf.append(("European PDE AAD risk", current_aad_engine(), "65x64 grid", pde_ms, "median of 5"))


def main():
    perf = []
    print_reference_header("Native financial AAD: raw-coordinate references")
    weighted_and_blocked_risk(perf)
    shared_owner_portfolio(perf)
    print_reference_footer()
    monte_carlo_second_order(perf)
    pde_risk(perf)
    print_performance_table(perf)
    print("Native AAD risk examples passed.")


if __name__ == "__main__":
    main()
