"""Deliver a named 3M spread and value a swap stream exercised in the past."""

import math

import dal


today = dal.Date_(2026, 9, 28)
exercise = dal.Date_(2027, 9, 28)
end = dal.Date_(2028, 9, 28)


def curve(name, log_df):
    return dal.DiscountLogDF_New(name, "USD", [today, end], [0.0, log_df])


direct = dal.GsrTermProjection_New("A", "3M", curve("A", -0.08))
spread = dal.GsrTermProjection_New("B", "3M", curve("spread", -0.02), "A", "3M")
snapshot = dal.SnapshotGSRTermCurves(
    "usd", "OIS", "CSA1", curve("ois", -0.04), [spread, direct], [today, end]
)
vol = dal.GSRVolData_New("vol", [today], [0.0], [today], [1.0])
model = dal.GSRModelData_New("rates", snapshot, vol)
coupon = (
    "swap PAYS FIX(IR[USD,TERM,B,3M,2027-09-28,2027-12-28,ACT_365F]) "
    "- FIX(IR[USD,TERM,A,3M,2027-09-28,2027-12-28,ACT_365F]) ON 2027-12-28"
)
product = dal.Product_New(
    ["STREAM swap", exercise, exercise], ["USD", "EXERCISE INTO swap", coupon]
)
result = dal.ValueByPricingMethod(dal.PricingRequest_New(product, model, today, paths=128))
difference = (math.exp(0.10 * 91 / 731) - math.exp(0.08 * 91 / 731)) / (91 / 365)
expected = difference * math.exp(-0.04 * 456 / 731)
if result["engine"] != "PhysicalAMC" or not math.isclose(result["price"], expected, abs_tol=1e-12):
    raise RuntimeError(f"Unexpected physical spread value {result}")

past = dal.Product_New(
    ["STREAM swap", dal.Date_(2026, 9, 21), end], ["USD", "EXERCISE INTO swap", "swap PAYS 0.03"]
)
valuation = dal.ScriptValuationSettings_(
    evaluation_date=today, amc_exercise_history_through=today, amc_exercised_stream="swap"
)
live = dal.MonteCarlo_ValueWithSettings(past, model, 128, valuation=valuation)
if not math.isclose(live["PV"], 0.03 * math.exp(-0.04), abs_tol=1e-12):
    raise RuntimeError("The outstanding coupon was lost")
print(f"Named coupon checked, spread={result['price']:.10f}, delivered={live['PV']:.10f}")
