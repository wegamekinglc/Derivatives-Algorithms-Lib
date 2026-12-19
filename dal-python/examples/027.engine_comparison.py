"""Keep each exercise calendar fixed while comparing eligible pricing methods."""

import math

import dal


today = dal.Date_(2026, 9, 28)
first = dal.Date_(2027, 3, 27)
expiry = dal.Date_(2027, 9, 28)
model = dal.BSModelData_New(100.0, 0.2, 0.05, 0.0)


def compare(dates, selected, tolerance):
    put = dal.EquityVanilla_New("PUT", 100.0, dates)
    request = dal.PricingRequest_New(put, model, today, paths=65536)
    reference = dal.ValueByPricingMethod(request)
    if reference["method"] != selected:
        raise RuntimeError(f"Unexpected default method {reference}")
    print(f"{len(dates)} exercise date(s), default {selected}")
    for row in dal.InspectPricingMethods(request):
        if row["reason"]:
            print(f"  {row['method']} declined: {row['reason']}")
            continue
        result = dal.ValueByPricingMethod(request, row["method"])
        difference = result["price"] - reference["price"]
        print(f"  {result['engine']:<20} PV={result['price']:.8f}  difference={difference:+.8f}")
        if not math.isclose(result["price"], reference["price"], rel_tol=0, abs_tol=tolerance):
            raise RuntimeError(f"{result['engine']} exceeded the same-calendar tolerance")
    return reference["price"]


european = compare([expiry], "Analytic", 0.01)
bermudan = compare([first, expiry], "PDE", 0.05)
if not math.isclose(european, 5.5735260223, abs_tol=1e-8) or bermudan <= european:
    raise RuntimeError("Expected the Black put and a positive early-exercise premium")
print(f"Exercise calendars checked, premium={bermudan - european:.8f}")
