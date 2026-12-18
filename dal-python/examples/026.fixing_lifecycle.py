"""Follow a fixed coupon from the last fixing to its payment date."""

import math

import dal


fixed = dal.Date_(2026, 9, 21)
today = dal.Date_(2026, 9, 28)
payment = dal.Date_(2027, 9, 28)
trade = dal.Product_New([fixed], ["coupon PAYS FIX(EQ[A]) ON 2027-09-28"])
model = dal.BSModelData_New(100.0, 0.2, 0.05, 0.0)
simulation = dal.MonteCarloSettings_(enable_aad=True)


def settle(date, fixing, years):
    snapshot = dal.MarketFixingSnapshot_New({"EQ[A]": {dal.DateTime_(fixed, 0): fixing}})
    settings = dal.ScriptValuationSettings_(evaluation_date=date, fixings=snapshot)
    result = dal.MonteCarlo_ValueWithSettings(
        trade, model, 128, valuation=settings, simulation=simulation
    )
    reference = fixing * math.exp(-0.05 * years)
    for key, expected in (("PV", reference), ("d_rate", -years * reference), ("d_spot", 0)):
        if not math.isclose(result[key], expected, abs_tol=1e-10):
            raise RuntimeError(f"Unexpected {key} for fixing {fixing}: {result}")
    print(f"{date}  fixing={fixing:.2f}  PV={result['PV']:.8f}  d_rate={result['d_rate']:.8f}")
    return result


original = settle(today, 91.0, 1.0)
settle(today, 105.0, 1.0)
if settle(today, 91.0, 1.0) != original:
    raise RuntimeError("Repricing with the original fixing changed the result")
settle(payment, 91.0, 0.0)
print("Settlement and risk checked")
