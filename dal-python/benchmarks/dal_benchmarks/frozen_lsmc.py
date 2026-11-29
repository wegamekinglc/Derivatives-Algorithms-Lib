"""Published frozen-policy Bermudan requests and their fixed-path references."""

import math

import dal

from .harness import Workload, require


PATHS = 4096
AXES = {
    "put": ("spot", "vol"),
    "swaption": ("g:2026-09-28", "logdf:OIS:2034-09-28", "K"),
}

# The published frozen-replay examples at 4,096 training and pricing paths.
# The independent common-path derivative tests live in test_lsmc_second_order.cpp.
REFERENCE = {
    "put": {
        "PV": 5.81889264940023,
        "d_spot": -0.39371581066914757,
        "d_vol": 37.429833286209075,
        "d_rate": -35.13936250865624,
        "d_div": 30.95620422141517,
        "d2_spot": 0.0261404819457832,
        "d2_vol": -17.1499676690953,
    },
    "swaption": {
        "PV": 0.008959914888769877,
        "d_g:2026-09-28": 0.8800403761103477,
        "d_H:2026-09-28": 0.008800403761103479,
        "d_logdf:OIS:2034-09-28": 0.002018178209542133,
        "d_logdf:3M:2034-09-28": -0.12045067155831508,
        "d_K": -0.9562958007214514,
        "d2_g:2026-09-28": -30.640466138760722,
        "d2_logdf:OIS:2034-09-28": 0.00046317709235460086,
        "d2_K": -666.1949941374858,
    },
}


def _put():
    today = dal.Date_(2026, 10, 10)
    product = dal.Product_New(
        [dal.Date_(2027, 4, 10), dal.Date_(2027, 10, 10)],
        ["EXERCISE MAX(100 - spot(), 0)"] * 2,
    )
    return product, dal.BSModelData_New(100.0, 0.2, 0.05, 0.0), today, 2.0


def _swaption():
    today = dal.Date_(2026, 9, 28)
    horizon = dal.Date_(2034, 9, 28)
    years = (horizon - today) / 365.0
    curve = dal.GSRCurveData_New(
        "curve", today, "USD", [today, horizon], [0.0, -0.02 * years],
        ["3M"], dal.DoubleMatrix_([[0.0, -0.03 * years]]),
    )
    vol = dal.GSRVolData_New("vol", [today], [0.01], [today], [1.0])
    first = (
        "s = FIX(IR[USD,SWAP,2Y,2027-09-28]) "
        "a = 0.5 * (FIX(IR[USD,DF,2028-03-28]) + FIX(IR[USD,DF,2028-09-28]) "
        "+ FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])) "
        "EXERCISE MAX((s-K)*a, 0)"
    )
    last = (
        "s = FIX(IR[USD,SWAP,1Y,2028-09-28]) "
        "a = 0.5 * (FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])) "
        "pay PAYS MAX((s-K)*a, 0)"
    )
    product = dal.Product_New(
        ["K", dal.Date_(2027, 9, 28), dal.Date_(2028, 9, 28)],
        ["0.03", first, last],
        settings=dal.ScriptProductSettings_(regression_features=["VAR[s]"]),
    )
    return product, dal.GSRModelData_New("gsr", curve, vol), today, 2e-4


def prepare(kind):
    product, model, today, smooth = {"put": _put, "swaption": _swaption}[kind]()
    axes, reference = AXES[kind], REFERENCE[kind]
    valuation = dal.ScriptValuationSettings_(evaluation_date=today)
    simulation = dal.MonteCarloSettings_(
        compiled=True, smooth=smooth, lsmc_policy_risk_mode="Frozen",
        lsmc_training_paths=PATHS, second_order_inputs=list(axes),
    )

    def run():
        return dal.MonteCarlo_ValueWithRisk(
            product, model, PATHS, valuation=valuation, simulation=simulation,
        )

    def validate(result):
        values = result.legacy_values
        require(tuple(result.second_order_names) == axes, "Frozen LSMC axes changed")
        require(values.keys() == reference.keys(), "Frozen LSMC risk keys changed")
        for name, expected in reference.items():
            require(
                math.isclose(values[name], expected, rel_tol=1e-8, abs_tol=1e-10),
                f"Frozen LSMC {kind}: unexpected {name}: {values[name]} vs {expected}",
            )
        require(
            list(result.second_order_values) == [values[f"d2_{axis}"] for axis in axes],
            "Frozen LSMC structured and legacy curvature disagree",
        )

    return Workload(run, validate)
