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


def test_gsr_xva_phase3_credit_market_risk_ftd_and_bermudan():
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
    trade = {
        "trade_id": "SWAP_1",
        "netting_set_id": "NS_P3",
        "fixed_coupons": [{"payment_date": y3, "amount": -1.0e6 * (k_atm + 0.001)}],
        "float_coupons": [
            {
                "fixing_date": y2,
                "accrual_start": y2,
                "accrual_end": y3,
                "payment_date": y3,
                "notional": 1.0e6,
                "rate_accrual": 1.0,
            }
        ],
    }
    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2, y3],
        "n_paths": 1024,
        "chunk_size": 512,
        "rsg": "mrg32",
        "seed": 42,
        "default_weight_mode": dal.DefaultWeightMode_BilateralFirstToDefault(),
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
    }

    base = dal.EvaluateGsrPortfolioXva(model, [trade], cfg)
    credit_risk = dal.ComputeCreditCurveRisk(base, cfg)
    assert math.isclose(credit_risk["cva"], base["total_cva"], rel_tol=0.0, abs_tol=1e-10)
    assert np.asarray(credit_risk["cva_counterparty_hazard_delta"]).shape == (1,)
    assert np.asarray(credit_risk["cva_own_hazard_delta"]).shape == (1,)
    assert "aad_diagnostics" in credit_risk
    if credit_risk["aad_diagnostics"]["aad_engine"] == "JIT" and credit_risk["aad_diagnostics"]["used_compiled_jit"]:
        assert credit_risk["aad_diagnostics"]["jit_code_bytes"] > 0
        assert credit_risk["aad_diagnostics"]["jit_lanes"] >= 4

    mkt_risk = dal.EvaluateGsrPortfolioXvaMarketRisk(
        model,
        [trade],
        cfg,
        {"verify_with_finite_diff": True, "max_fd_checks": 8},
    )
    assert math.isclose(mkt_risk["cva"], base["total_cva"], rel_tol=1e-10, abs_tol=1e-10)
    assert mkt_risk["max_fd_cva_rel_error"] < 1e-5
    assert len(mkt_risk["parameter_labels"]) == np.asarray(mkt_risk["cva_sensitivities"]).shape[0]
    assert "aad_diagnostics" in mkt_risk
    if mkt_risk["aad_diagnostics"]["aad_engine"] == "JIT" and mkt_risk["aad_diagnostics"]["used_compiled_jit"]:
        assert mkt_risk["aad_diagnostics"]["jit_code_bytes"] > 0
        assert mkt_risk["aad_diagnostics"]["jit_lanes"] >= 4

    berm = {
        "trade_id": "BERM_3NC1",
        "netting_set_id": "NS_P3",
        "exercise_dates": [y1, y2],
        "training_paths": 2048,
        "underlying_swaps": [
            {
                "trade_id": "U1",
                "netting_set_id": "NS_P3",
                "fixed_coupons": [
                    {"payment_date": y2, "amount": -1.0e6 * k_atm},
                    {"payment_date": y3, "amount": -1.0e6 * k_atm},
                ],
                "float_coupons": [
                    {
                        "fixing_date": y1,
                        "accrual_start": y1,
                        "accrual_end": y2,
                        "payment_date": y2,
                        "notional": 1.0e6,
                        "rate_accrual": 1.0,
                    },
                    {
                        "fixing_date": y2,
                        "accrual_start": y2,
                        "accrual_end": y3,
                        "payment_date": y3,
                        "notional": 1.0e6,
                        "rate_accrual": 1.0,
                    },
                ],
            },
            {
                "trade_id": "U2",
                "netting_set_id": "NS_P3",
                "fixed_coupons": [{"payment_date": y3, "amount": -1.0e6 * k_atm}],
                "float_coupons": [
                    {
                        "fixing_date": y2,
                        "accrual_start": y2,
                        "accrual_end": y3,
                        "payment_date": y3,
                        "notional": 1.0e6,
                        "rate_accrual": 1.0,
                    }
                ],
            },
        ],
    }

    berm_res = dal.EvaluateBermudanSwaptionExposure(model, berm, cfg)
    assert berm_res["diagnostics"]["pv"] > 0.0
    assert np.asarray(berm_res["mtm"]).shape == (1024, 4)

    port_res = dal.EvaluateGsrPortfolioWithBermudansXva(model, [trade], [berm], cfg)
    assert len(port_res["bermudan_diagnostics"]) == 1
    assert port_res["xva"]["total_cva"] < 0.0


def test_gsr_xva_phase4_multiccy_and_funding_capital():
    today = dal.Date_(2026, 1, 5)
    y1 = today.AddDays(365)
    y2 = today.AddDays(730)

    eur_c = dal.GSRCurveData_New("eurc", today, "EUR", [today, y1, y2], [0.0, -0.02, -0.04], [], dal.DoubleMatrix_(0, 0))
    eur_v = dal.GSRVolData_New("eurv", [today], [0.01], [today], [1.0])
    eur_m = dal.GSRModelData_New("eur", eur_c, eur_v)

    usd_c = dal.GSRCurveData_New("usdc", today, "USD", [today, y1, y2], [0.0, -0.04, -0.08], [], dal.DoubleMatrix_(0, 0))
    usd_v = dal.GSRVolData_New("usdv", [today], [0.011], [today], [1.0])
    usd_m = dal.GSRModelData_New("usd", usd_c, usd_v)

    corr = dal.DoubleMatrix_(3, 3)
    for i in range(3):
        for j in range(3):
            corr[i, j] = 1.0 if i == j else (0.3 if {i, j} == {0, 1} else 0.0)

    mc_model = {
        "name": "eur_usd",
        "domestic_model": eur_m,
        "foreign_currencies": [
            {
                "currency": "USD",
                "rates_model": usd_m,
                "fx_spot": 0.90,
                "fx_vol_knot_dates": [today],
                "fx_vol_values": [0.10],
            }
        ],
        "joint_correlation": corr,
    }
    fwd_trade = {
        "trade_id": "FX_FWD_2Y",
        "netting_set_id": "NS_MC",
        "fx_forwards": [
            {
                "foreign_currency": "USD",
                "maturity_date": y2,
                "foreign_notional": 1.0e6,
                "domestic_notional": -0.90e6,
            }
        ],
    }
    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2],
        "n_paths": 1024,
        "chunk_size": 512,
        "rsg": "mrg32",
        "seed": 42,
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
    }

    mc_res = dal.EvaluateMultiCcyPortfolioXva(mc_model, [fwd_trade], cfg)
    assert mc_res["total_cva"] < 0.0
    assert mc_res["multiccy_diagnostics"]["foreign_currencies"] == ["USD"]

    fc_cfg = {
        "fva": {
            "borrowing_spread": 0.01,
            "lending_spread": 0.005,
            "stopping_rule": dal.FundingStoppingRule_FirstToDefault(),
        },
        "mva": {
            "im_funding_spread": 0.008,
            "mode": dal.MvaModelMode_StaticScalarScale(),
            "im_scale_factor": 0.25,
        },
        "kva": {
            "hurdle_rate": 0.10,
            "mode": dal.KvaCapitalMode_ExposureProfileProxy(),
        },
    }
    full = dal.EvaluateFundingAndCapitalXva(mc_res, cfg, fc_cfg, 0.0)
    assert full["fca"] < 0.0
    assert full["mva"] < 0.0
    assert full["kva"] < 0.0
    assert math.isclose(
        full["total_xva_value_impact"],
        full["cva"] + full["dva"] + full["fva"] + full["colva"] + full["mva"] + full["kva"],
        rel_tol=0.0,
        abs_tol=1e-12,
    )


def test_phase6_columnar_builder_snapshot_aad_cross_gamma_and_allocation():
    import array

    today = dal.Date_(2026, 1, 5)
    y1 = today.AddDays(365)
    y2 = today.AddDays(730)
    y3 = today.AddDays(1095)
    curve = dal.GSRCurveData_New("curve", today, "EUR", [today, y1, y2, y3], [0.0, -0.02, -0.04, -0.06], [], dal.DoubleMatrix_(0, 0))
    vol = dal.GSRVolData_New("vol", [today], [0.01], [today], [1.0])
    model = dal.GSRModelData_New("rates", curve, vol)

    k_atm = math.expm1(0.02)
    builder = dal.XvaPortfolioBuilder_()
    idx0 = builder.add_trade("COL_A", "NS1")
    builder.add_fixed_coupons_columnar(today, array.array("i", [idx0]), array.array("i", [1095]), array.array("d", [-2.0e6 * (k_atm + 0.001)]))
    builder.add_float_coupons_columnar(
        today,
        array.array("i", [idx0]),
        array.array("i", [730]),
        array.array("i", [730]),
        array.array("i", [1095]),
        array.array("i", [1095]),
        array.array("d", [2.0e6]),
        array.array("d", [1.0]),
        array.array("d", [1.0]),
        array.array("d", [0.0]),
    )
    builder.add_vanilla_swap("VAN_B", "NS1", today, 3, 365, 1.0e6, k_atm - 0.001, False)
    assert builder.size() == 2

    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2, y3],
        "n_paths": 1024,
        "chunk_size": 512,
        "rsg": "mrg32",
        "seed": 55,
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
        "csa_agreements": [{"netting_set_id": "NS1", "counterparty_threshold": 3000.0, "own_threshold": 3000.0, "counterparty_mta": 500.0, "own_mta": 500.0}],
    }

    snap = dal.BuildGsrNettingSetSnapshot(model, builder, cfg)
    assert snap.num_paths == 1024
    assert snap.memory_bytes > 0
    cand = dal.XvaPortfolioBuilder_()
    cand.add_vanilla_swap("CAND", "NS1", today, 3, 365, 0.5e6, k_atm, True)
    fast_inc = dal.EvaluateFastIncrementalFromSnapshot(snap, cand)
    assert math.isfinite(fast_inc["incremental_cva"])

    mr = dal.EvaluateGsrPortfolioXvaMarketRisk(model, builder, cfg, {"csa_smooth_epsilon": 50.0})
    assert len(mr["parameter_labels"]) > 0
    assert len(mr["cva_sensitivities"].tolist()) == len(mr["parameter_labels"])

    so = dal.EvaluateGsrPortfolioXvaSecondOrderRisk(model, builder, cfg, {"smooth_epsilon": 100.0})
    assert so["cross_gamma"].shape[0] > 0
    assert so["cross_gamma"].shape[1] == len(so["all_parameter_labels"])

    alloc = dal.ComputeXvaTradeAllocation(model, builder, cfg, {"method": dal.XvaAllocationMethod_.AumannShapley})
    ns = alloc["netting_sets"][0]
    shares = ns["trade_cva_allocation"].tolist()
    assert math.isclose(sum(shares) + ns["baseline_collateral_cva"], ns["netting_set_cva"], rel_tol=1e-7, abs_tol=1e-7)


def test_phase7_cross_asset_script_amc_and_advanced_credit():
    today = dal.Date_(2026, 1, 5)
    y1 = today.AddDays(365)
    y2 = today.AddDays(730)
    curve = dal.GSRCurveData_New("curve_p7", today, "EUR", [today, y1, y2], [0.0, -0.02, -0.04], [], dal.DoubleMatrix_(0, 0))
    vol = dal.GSRVolData_New("vol_p7", [today], [0.01], [today], [1.0])
    gsr = dal.GSRModelData_New("gsr_p7", curve, vol)

    builder = dal.XvaPortfolioBuilder_()
    builder.add_vanilla_swap("S1", "NS_P7", today, 2, 365, 2.0e6, math.expm1(0.02), True)
    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2],
        "n_paths": 512,
        "chunk_size": 256,
        "rsg": "mrg32",
        "seed": 83,
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
    }

    assert 0.90 < dal.CirAnalyticSurvival(0.02, 0.5, 0.02, 0.08, 3.0) < 1.0
    cir = dal.EvaluateGsrPortfolioCirWwrXva(
        gsr,
        builder,
        cfg,
        {"target_survival": {"flat_hazard": 0.03}, "market_correlations": [0.5], "xi": 0.08},
        None,
    )
    assert cir["max_counterparty_survival_error"] < 1e-6
    assert cir["total_cva"] < 0.0

    corr = dal.EvaluateCorrelatedBilateralXva(gsr, builder, cfg, 0.4, "CounterpartyFirst")
    assert corr["cva"] < 0.0 and corr["dva"] > 0.0

    repl = dal.EvaluateReplacementCloseoutXva(gsr, builder, cfg, True)
    assert math.isfinite(repl["replacement_cva"])

    corr_mat = dal.DoubleMatrix_(2, 2)
    corr_mat[0, 0] = 1.0
    corr_mat[1, 1] = 1.0
    cross_model = {
        "name": "py_cross",
        "rates_fx": {"name": "eur", "domestic_model": gsr, "foreign_currencies": []},
        "equities": [{"equity_id": "EQ1", "currency": "EUR", "spot": 100.0, "dividend_yield": 0.01, "vol_model": "BlackScholes", "vol_knot_dates": [today], "vol_values": [0.20]}],
        "joint_correlation": corr_mat,
    }
    cross_trades = [{"trade_id": "EQ_OPT", "netting_set_id": "NS_EQ", "equity_options": [{"equity_id": "EQ1", "expiry_date": y1, "payment_date": y1, "notional_units": 1000.0, "strike": 100.0, "is_call": True, "is_long": True}]}]
    cross_res = dal.EvaluateCrossAssetPortfolioXva(cross_model, cross_trades, cfg)
    assert cross_res["portfolio_ee"].tolist()[0] > 0.0

    bs = dal.BSModelData_New(100.0, 0.20, 0.03, 0.01)
    prod = dal.Product_New([dal.Cell_(y1)], ["n PAYS max(spot() - 100.0, 0.0)"])
    sc_res = dal.EvaluatePortfolioWithScriptExoticsXva(
        bs,
        [{"trade_id": "SC1", "netting_set_id": "NS_SC", "product": prod, "training_paths": 512}],
        cfg,
    )
    assert sc_res["script_diagnostics"][0]["t0_pv"] > 5.0


def test_phase8_simm_capital_collateral_and_serialization():
    today = dal.Date_(2026, 1, 5)
    y1 = today.AddDays(365)
    y2 = today.AddDays(730)
    y3 = today.AddDays(1095)
    curve = dal.GSRCurveData_New("curve_p8", today, "EUR", [today, y1, y2, y3], [0.0, -0.02, -0.04, -0.06], [], dal.DoubleMatrix_(0, 0))
    vol = dal.GSRVolData_New("vol_p8", [today], [0.01], [today], [1.0])
    gsr = dal.GSRModelData_New("gsr_p8", curve, vol)

    builder = dal.XvaPortfolioBuilder_()
    builder.add_vanilla_swap("SW1", "NS1", today, 3, 365, 5.0e6, math.expm1(0.02) - 0.003, True)
    cfg = {
        "valuation_date": today,
        "observation_dates": [today, y1, y2, y3],
        "n_paths": 256,
        "chunk_size": 256,
        "rsg": "mrg32",
        "seed": 88,
        "counterparty_credit": {"flat_hazard": 0.03, "recovery_rate": 0.4},
        "own_credit": {"flat_hazard": 0.02, "recovery_rate": 0.4},
    }

    static_im = dal.ComputeStaticSimmIm([{"risk_class": "IR", "bucket": "EUR", "tenor_years": 5.0, "amount": 10000.0}])
    assert static_im["total_im"] > 0.0

    mva_res = dal.EvaluateDynamicSimmMva(gsr, builder, cfg, {"im_funding_spread": 0.008}, True)
    assert mva_res["mva"] < 0.0 and mva_res["t0_im"] > 0.0
    assert len(mva_res["mva_sensitivities"].tolist()) > 0
    assert isinstance(mva_res["aad_diagnostics"]["used_compiled_jit"], bool)

    sa = dal.ComputeSaCcrEad(
        [{"trade_id": "T1", "netting_set_id": "NS1", "asset_class": "IR", "hedging_set": "EUR", "adjusted_notional": 1.0e7, "supervisory_delta": 1.0, "start_years": 0.0, "end_years": 5.0, "current_mtm": 50000.0}]
    )
    assert sa["ead"] > 0.0

    ba = dal.ComputeBaCvaCapital([{"counterparty_id": "CP1", "risk_weight": 0.05, "ead": sa["ead"], "effective_maturity_years": 5.0}])
    assert ba["k_reduced"] > 0.0

    rec = dal.EvaluateRegulatoryKvaAndRecursiveXva(gsr, builder, cfg, {"capital_funding_offset_fraction": 1.0})
    assert rec["converged"] is True and rec["funding_capital_relief"] > 0.0

    ctd = dal.SelectCheapestToDeliverCollateral(
        [
            {"asset_id": "EUR_CASH", "currency": "EUR", "asset_haircut": 0.0, "fx_mismatch_haircut": 0.0, "carry_spread": 0.002},
            {"asset_id": "USD_CASH", "currency": "USD", "asset_haircut": 0.0, "fx_mismatch_haircut": 0.08, "carry_spread": 0.0005},
        ],
        today,
    )
    assert ctd["posted_asset_id"] == "USD_CASH"

    adv = dal.EvaluateAdvancedCollateralXva(
        gsr,
        builder,
        cfg,
        {
            "netting_set_id": "NS1",
            "threshold": 5000.0,
            "mta": 1000.0,
            "mpor_days": 14,
            "eligible_assets": [{"asset_id": "BOND", "currency": "USD", "asset_haircut": 0.05, "fx_mismatch_haircut": 0.08, "carry_spread": 0.003}],
            "received_im": [50000.0] * 4,
            "posted_im": [50000.0] * 4,
            "dispute_policy": {"enabled": True, "dispute_threshold_amount": 1000.0, "dispute_lag_days": 60, "undisputed_delivery_fraction": 0.5},
        },
    )
    assert adv["cva_im_benefit"] > 0.0 and adv["cva_haircut_cost"] > 0.0

    snap = dal.BuildGsrNettingSetSnapshot(gsr, builder, cfg)
    raw64 = dal.SerializeNettingSetSnapshot(snap, False)
    raw32 = dal.SerializeNettingSetSnapshot(snap, True)
    assert len(raw32) < len(raw64)
    snap2 = dal.DeserializeNettingSetSnapshot(raw64, gsr, cfg, True)
    inc1 = dal.EvaluateFastIncrementalFromSnapshot(snap, builder)
    inc2 = dal.EvaluateFastIncrementalFromSnapshot(snap2, builder)
    assert math.isclose(inc1["incremental_cva"], inc2["incremental_cva"], rel_tol=1e-10, abs_tol=1e-10)
