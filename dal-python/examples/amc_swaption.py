"""Print and price physical European and Bermudan swaption event tables."""

import argparse

import dal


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


def show(label, rows, model, paths, show_cashflows):
    dates, events = zip(*rows)
    product = dal.Product_New(list(dates), list(events))
    valuation = dal.ScriptValuationSettings_(evaluation_date=TODAY)
    simulation = dal.MonteCarloSettings_(lsmc_training_paths=paths)
    pv = dal.MonteCarlo_ValueWithSettings(
        product, model, paths, valuation=valuation, simulation=simulation,
    )["PV"]
    print(f"## {label}\n\nPV per unit notional = {pv:.8f}\n")
    print("| Date or definition | Script |")
    print("|---|---|")
    for date, event in rows:
        print(f"| `{date}` | `{event}` |")
    print()
    if show_cashflows:
        print("| Stream | Amount date | Payment date | Amount expression |")
        print("|---|---|---|---|")
        for coupon in dal.Product_Describe(product)["coupons"]:
            print(
                f"| {coupon['stream']} | {coupon['amount_date']} | {coupon['payment_date']}"
                f" | `{coupon['amount_expression']}` |"
            )
        print()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--paths", type=int, default=32768)
    parser.add_argument("--cashflows", action="store_true", help="show expanded swap cash flows")
    args = parser.parse_args()
    model = gsr_model()
    for label, bermudan in (("European payer swaption", False), ("Bermudan payer swaption", True)):
        show(label, exercise_table(bermudan), model, args.paths, args.cashflows)


if __name__ == "__main__":
    main()
