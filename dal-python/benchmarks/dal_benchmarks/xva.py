"""End-to-end GSR portfolio valuation with and without retained path data."""

import math

import dal
import numpy as np

from .harness import Workload, require

PATHS = 1024
CHUNK_SIZE = 256
SEED = 42


def _check_buffer(buffer, shape):
    view = np.asarray(buffer)
    require(view.shape == shape, f"unexpected xVA buffer shape {view.shape}")
    require(view.ctypes.data == buffer.data_ptr, "NumPy copied an xVA buffer")
    require(np.isfinite(view).all(), "nonfinite xVA buffer")


def prepare(retention):
    today = dal.Date_(2026, 1, 5)
    dates = [today.AddDays(365 * year) for year in range(4)]
    log_df = [0.0, -0.02, -0.04, -0.06]
    curve = dal.GSRCurveData_New(
        "curve", today, "EUR", dates, log_df, [], dal.DoubleMatrix_(0, 0)
    )
    vol = dal.GSRVolData_New("vol", [today], [0.01], [today], [1.0])
    model = dal.GSRModelData_New("rates", curve, vol)

    def trade(name, notional, strike):
        return {
            "trade_id": name,
            "netting_set_id": "NS_AB",
            "fixed_coupons": [{"payment_date": dates[3], "amount": -notional * strike}],
            "float_coupons": [
                {
                    "fixing_date": dates[2],
                    "accrual_start": dates[2],
                    "accrual_end": dates[3],
                    "payment_date": dates[3],
                    "notional": notional,
                    "rate_accrual": 1.0,
                }
            ],
        }

    atm = math.expm1(0.02)
    trades = [trade("A", 10e6, atm), trade("B", -8e6, atm - 0.001)]
    config = {
        "valuation_date": today,
        "observation_dates": dates,
        "n_paths": PATHS,
        "chunk_size": CHUNK_SIZE,
        "rsg": "mrg32",
        "seed": SEED,
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
    }
    policies = {
        "None": dal.CubeRetentionPolicy_None(),
        "FullTradeCube": dal.CubeRetentionPolicy_FullTradeCube(),
    }
    retain = retention == "FullTradeCube"
    other = policies["None" if retain else "FullTradeCube"]
    reference = dal.EvaluateGsrPortfolioXva(
        model, trades, dict(config, cube_retention=other)
    )
    config["cube_retention"] = policies[retention]

    def run():
        return dal.EvaluateGsrPortfolioXva(model, trades, config)

    def validate(result):
        for key in ("total_cva", "total_dva"):
            require(
                abs(result[key] - reference[key]) <= 1e-10,
                f"{key} differs across retention policies",
            )
        require(result["total_cva"] < 0 < result["total_dva"], "unexpected xVA signs")
        _check_buffer(result["portfolio_ee"], (len(dates),))
        for key, shape in (
            ("retained_trade_cube", (PATHS, len(dates), len(trades))),
            ("retained_discount_factors", (PATHS, len(dates))),
        ):
            require((key in result) == retain, f"unexpected retention for {key}")
            if retain:
                _check_buffer(result[key], shape)

    return Workload(run, validate)
