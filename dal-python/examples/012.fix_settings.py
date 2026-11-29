import math
import dal
from float_format import format_float

D = dal.Date_(2026, 9, 12)
H = dal.Date_(2026, 9, 11)
P = dal.Date_(2026, 9, 22)
index = "EQ[DAL196_TEST]"

snapshot = dal.MarketFixingSnapshot_New(
    {
        index: {dal.DateTime_(H, 0): 80.0},
    }
)
model = dal.BSModelData_New(spot=100.0, vol=0.0, rate=0.0, div=0.0)
product = dal.Product_New(
    ["SCALE", H, P],
    [
        "2.0",
        "x = SCALE * FIX(EQ[DAL196_TEST])",
        "pay PAYS x + FIX(EQ[DAL196_TEST], 2026-09-15)",
    ],
    settings=dal.ScriptProductSettings_(default_index=index),
)
valuation = dal.ScriptValuationSettings_(
    evaluation_date=D,
    today_fixing=dal.TodayFixingPolicy_.MODEL,
    fixings=snapshot,
)
result = dal.MonteCarlo_ValueWithSettings(
    product,
    model,
    4096,
    valuation=valuation,
    simulation=dal.MonteCarloSettings_(enable_aad=True, compiled=True, second_order_inputs=["spot", "SCALE"]),
)
if not math.isclose(result["PV"], 260.0, rel_tol=0.0, abs_tol=2.6e-10):
    raise RuntimeError(f"Expected PV=260.0 within 2.6e-10; got {result['PV']!r}")
if not math.isclose(result["d_SCALE"], 80.0, rel_tol=0.0, abs_tol=1e-10):
    raise RuntimeError(f"Expected d_SCALE=80.0 within 1e-10; got {result['d_SCALE']!r}")
if not all(
    math.isclose(result[key], 0.0, rel_tol=0.0, abs_tol=1e-10)
    for key in ("d2_spot", "d2_SCALE")
):
    raise RuntimeError(
        "Linear historical fixing must have zero selected curvature; "
        f"got d2_spot={result['d2_spot']!r}, d2_SCALE={result['d2_SCALE']!r}"
    )
if not all(key == "PV" or key.startswith("d_") or key.startswith("d2_") for key in result):
    raise RuntimeError(f"Expected only PV/d_ result keys; got {list(result)!r}")
description = dal.Product_Describe(product)
explanation = dal.ScriptValuation_Explain(product, model, valuation=valuation)
if description["schema"] != "dal.script-product/2":
    raise RuntimeError(
        f"Expected Product_Describe schema dal.script-product/2; got {description['schema']!r}"
    )
if explanation["schema"] != "dal.script-valuation/1":
    raise RuntimeError(
        f"Expected ScriptValuation_Explain schema dal.script-valuation/1; got {explanation['schema']!r}"
    )
# The engine binds the model spot to the script's future FIX index by name
if explanation["model_bindings"] != [
    {"asset": "spot", "index_original": index, "index_canonical": index}
]:
    raise RuntimeError(
        f"Expected inferred spot binding for {index}; got {explanation['model_bindings']!r}"
    )
print(", ".join(f"{key}={format_float(value, 4)}" for key, value in result.items()))
