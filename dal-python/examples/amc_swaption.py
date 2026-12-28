"""Print and price physical European and Bermudan swaption event tables."""

import argparse

import dal
from table_format import format_ms, measure_median_ms, print_performance_table, print_table


TODAY = dal.Date_(2026, 9, 28)
FIRST_EXERCISE = dal.Date_(2027, 9, 28)
SECOND_EXERCISE = dal.Date_(2028, 9, 28)
MATURITY = dal.Date_(2029, 9, 28)


def exercise_table(bermudan):
    definitions = [
        ("N", "1.0"),
        ("K", "0.03"),
        ("STREAM Swap2Y", f"SWAP USD {FIRST_EXERCISE} {MATURITY} PAYER N K"),
    ]
    events = [(FIRST_EXERCISE, "EXERCISE INTO Swap2Y")]
    if bermudan:
        definitions.append(("STREAM Swap1Y", f"SWAP USD {SECOND_EXERCISE} {MATURITY} PAYER N K"))
        events.append((SECOND_EXERCISE, "EXERCISE INTO Swap1Y"))
    return [*definitions, *events]


def gsr_model():
    horizon = dal.Date_(2034, 9, 28)
    years = (horizon - TODAY) / 365.0
    curve = dal.GSRCurveData_New(
        "USD rates", TODAY, "USD", [TODAY, horizon], [0.0, -0.02 * years],
        ["3M"], dal.DoubleMatrix_([[0.0, -0.03 * years]]),
    )
    volatility = dal.GSRVolData_New("USD GSR volatility", [TODAY], [0.01], [TODAY], [1.0])
    return dal.GSRModelData_New("USD GSR", curve, volatility)


def show(label, rows, model, paths, show_cashflows, summary_rows, perf_rows):
    dates, events = zip(*rows)
    product = dal.Product_New(list(dates), list(events))
    valuation = dal.ScriptValuationSettings_(evaluation_date=TODAY)
    simulation = dal.MonteCarloSettings_(compiled=True, lsmc_training_paths=paths)
    res, ms = measure_median_ms(
        lambda: dal.MonteCarlo_ValueWithSettings(product, model, paths, valuation=valuation, simulation=simulation),
        warmup=1,
        rounds=3,
    )
    pv = res["PV"]
    summary_rows.append([label, str(paths), f"{pv:.8f}", format_ms(ms)])
    perf_rows.append((label, "PhysicalAMC", f"{paths} paths", ms, "median of 3"))
    print_table(
        f"{label} event table (PV per unit notional = {pv:.8f})",
        ["Date or definition", "Script"],
        [[str(date), str(event)] for date, event in rows],
        alignments=["<", "<"],
        min_widths=[20, 44],
    )
    if show_cashflows:
        print_table(
            f"{label} expanded swap cash flows",
            ["Stream", "Amount date", "Payment date", "Amount expression"],
            [
                [c["stream"], str(c["amount_date"]), str(c["payment_date"]), c["amount_expression"]]
                for c in dal.Product_Describe(product)["coupons"]
            ],
            alignments=["<", "<", "<", "<"],
            min_widths=[10, 12, 12, 32],
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--paths", type=int, default=32768)
    parser.add_argument("--cashflows", action="store_true", help="show expanded swap cash flows")
    args = parser.parse_args()
    model = gsr_model()
    summary_rows = []
    perf_rows = []
    for label, bermudan in (("European payer swaption", False), ("Bermudan payer swaption", True)):
        show(label, exercise_table(bermudan), model, args.paths, args.cashflows, summary_rows, perf_rows)
    print_table(
        "Physical swaption AMC valuation summary",
        ["Contract", "Paths", "PV (per notional)", "Median (ms)"],
        summary_rows,
        alignments=["<", ">", ">", ">"],
        min_widths=[26, 8, 18, 12],
    )
    print_performance_table(perf_rows)


if __name__ == "__main__":
    main()
