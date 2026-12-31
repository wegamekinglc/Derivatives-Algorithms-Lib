import math
import numpy as np
import dal


def test_gsr_xva_netting_and_zero_copy_buffers():
    today = dal.Date_(2026, 1, 5)
    y1 = today.AddDays(365)
    y2 = today.AddDays(730)
    y3 = today.AddDays(1095)

    nodes = [today, y1, y2, y3]
    log_df = [0.0, -0.02, -0.04, -0.06]
    curve = dal.GSRCurveData_New("curve", today, "EUR", nodes, log_df, [], dal.DoubleMatrix_(0, 0))
    vol = dal.GSRVolData_New("vol", [today], [0.01], [today], [1.0])
    model = dal.GSRModelData_New("rates", curve, vol)

    k_atm = math.expm1(0.02)
    trade_a = {
        "trade_id": "A",
        "netting_set_id": "NS_AB",
        "fixed_coupons": [{"payment_date": y3, "amount": -10.0e6 * k_atm}],
        "float_coupons": [
            {
                "fixing_date": y2,
                "accrual_start": y2,
                "accrual_end": y3,
                "payment_date": y3,
                "notional": 10.0e6,
                "rate_accrual": 1.0,
            }
        ],
    }
    trade_b = {
        "trade_id": "B",
        "netting_set_id": "NS_AB",
        "fixed_coupons": [{"payment_date": y3, "amount": 8.0e6 * (k_atm - 0.001)}],
        "float_coupons": [
            {
                "fixing_date": y2,
                "accrual_start": y2,
                "accrual_end": y3,
                "payment_date": y3,
                "notional": -8.0e6,
                "rate_accrual": 1.0,
            }
        ],
    }
    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2, y3],
        "n_paths": 1024,
        "chunk_size": 256,
        "rsg": "mrg32",
        "seed": 42,
        "cube_retention": dal.CubeRetentionPolicy_FullTradeCube(),
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
    }

    res = dal.EvaluateGsrPortfolioXva(model, [trade_a, trade_b], cfg)
    assert res["sign_convention"] == "ValueImpact"
    assert res["total_cva"] < 0.0
    assert res["total_dva"] > 0.0
    assert math.isclose(res["cva_charge"], abs(res["total_cva"]), rel_tol=0.0, abs_tol=1e-12)

    ee_buf = res["portfolio_ee"]
    ee_arr = np.asarray(ee_buf)
    assert ee_arr.shape == (4,)
    assert ee_arr.ctypes.data == ee_buf.data_ptr

    cube_buf = res["retained_trade_cube"]
    cube_arr = np.asarray(cube_buf)
    assert cube_arr.shape == (1024, 4, 2)
    assert cube_arr.ctypes.data == cube_buf.data_ptr

    ns = res["netting_sets"][0]
    alloc = np.asarray(ns["trade_cva_allocation"])
    assert math.isclose(float(alloc.sum()), ns["cva"], rel_tol=0.0, abs_tol=1e-10)


def test_gsr_xva_bilateral_csa_and_incremental():
    today = dal.Date_(2026, 1, 5)
    y1 = today.AddDays(365)
    y2 = today.AddDays(730)
    y3 = today.AddDays(1095)
    tail = y3.AddDays(14)

    nodes = [today, y1, y2, y3, tail]
    log_df = [0.0, -0.02, -0.04, -0.06, -0.06 * (1109.0 / 1095.0)]
    curve = dal.GSRCurveData_New("curve", today, "EUR", nodes, log_df, [], dal.DoubleMatrix_(0, 0))
    vol = dal.GSRVolData_New("vol", [today], [0.01], [today], [1.0])
    model = dal.GSRModelData_New("rates", curve, vol)

    k_atm = math.expm1(0.02)
    trade_a = {
        "trade_id": "A",
        "netting_set_id": "NS_CSA",
        "fixed_coupons": [{"payment_date": y3, "amount": -10.0e6 * k_atm}],
        "float_coupons": [
            {
                "fixing_date": y2,
                "accrual_start": y2,
                "accrual_end": y3,
                "payment_date": y3,
                "notional": 10.0e6,
                "rate_accrual": 1.0,
            }
        ],
    }
    trade_b = {
        "trade_id": "B",
        "netting_set_id": "NS_CSA",
        "fixed_coupons": [{"payment_date": y3, "amount": 8.0e6 * (k_atm - 0.001)}],
        "float_coupons": [
            {
                "fixing_date": y2,
                "accrual_start": y2,
                "accrual_end": y3,
                "payment_date": y3,
                "notional": -8.0e6,
                "rate_accrual": 1.0,
            }
        ],
    }
    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2, y3],
        "default_grid": [today, y1, y2, y3],
        "mpor_days": 14,
        "n_paths": 1024,
        "chunk_size": 256,
        "rsg": "mrg32",
        "seed": 42,
        "payment_boundary": dal.PaymentBoundary_PostPayment(),
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
        "csa_agreements": [
            {
                "netting_set_id": "NS_CSA",
                "threshold": 5000.0,
                "mta": 1000.0,
                "mpor_days": 14,
                "inside_threshold_policy": dal.InsideThresholdPolicy_RespectMta(),
            }
        ],
    }

    incr = dal.EvaluateIncrementalGsrPortfolioXva(model, [trade_a], [trade_b], cfg)
    assert math.isclose(
        incr["incremental_cva"],
        incr["combined"]["total_cva"] - incr["base"]["total_cva"],
        rel_tol=0.0,
        abs_tol=1e-12,
    )
    ns = incr["combined"]["netting_sets"][0]
    assert ns["has_csa"] is True
    alloc_sum = float(np.asarray(ns["trade_cva_allocation"]).sum()) + ns["collateral_cva_allocation"]
    assert math.isclose(alloc_sum, ns["cva"], rel_tol=0.0, abs_tol=1e-10)
