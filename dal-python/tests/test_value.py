"""Tests for MonteCarlo_Value — end-to-end MC pricing."""

import concurrent.futures
import math
import sys
import threading
import time

import dal
import pytest


# ---- Helpers -----------------------------------------------------------------


def _bs_call_price(spot, strike, vol, rate, div, maturity_years):
    """Analytical Black-Scholes European call price for test validation."""
    d1 = (math.log(spot / strike) + (rate - div + 0.5 * vol**2) * maturity_years) / (
        vol * math.sqrt(maturity_years)
    )
    d2 = d1 - vol * math.sqrt(maturity_years)
    nd1 = 0.5 * (1.0 + math.erf(d1 / math.sqrt(2.0)))
    nd2 = 0.5 * (1.0 + math.erf(d2 / math.sqrt(2.0)))
    return spot * math.exp(-div * maturity_years) * nd1 - strike * math.exp(
        -rate * maturity_years
    ) * nd2


def _make_european_call(strike, maturity):
    """Build a European call product."""
    dates = [dal.Cell_("STRIKE"), dal.Cell_(maturity)]
    events = [str(strike), "call pays MAX(spot() - STRIKE, 0.0)"]
    return dal.Product_New(dates, events)


def _make_european_put(strike, maturity):
    """Build a European put product."""
    dates = [dal.Cell_("STRIKE"), dal.Cell_(maturity)]
    events = [str(strike), "put pays MAX(STRIKE - spot(), 0.0)"]
    return dal.Product_New(dates, events)


# ---- Basic Valuation ---------------------------------------------------------


def test_mc_value_returns_dict():
    """MonteCarlo_Value returns a Dictionary-like object with at least a PV key."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**14)
    assert "PV" in result  # nosec B101 - pytest assertions are intentional
    assert result["PV"] > 0  # nosec B101 - pytest assertions are intentional


@pytest.mark.parametrize("num_paths", [0, -1])
def test_mc_value_rejects_non_positive_path_counts(num_paths):
    """Invalid public path counts raise instead of returning NaN or crashing."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    with pytest.raises(
        RuntimeError, match="number of Monte Carlo paths must be positive"
    ):
        dal.MonteCarlo_Value(product, model, num_paths)


def test_mc_value_accepts_one_path():
    """The smallest valid path count produces a finite result."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 1)

    assert math.isfinite(result["PV"])  # nosec B101 - pytest assertions are intentional


def test_mc_value_releases_gil_during_native_pricing():
    """A Python worker can run while the pure native valuation call is active."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))
    ready = threading.Event()
    start = threading.Event()
    progressed = threading.Event()

    def worker():
        ready.set()
        start.wait()
        progressed.set()

    thread = threading.Thread(target=worker)
    thread.start()
    assert ready.wait(timeout=1.0)  # nosec B101 - pytest assertions are intentional

    old_switch_interval = sys.getswitchinterval()
    sys.setswitchinterval(100.0)
    try:
        start.set()
        dal.MonteCarlo_Value(product, model, 2**18)
        assert progressed.is_set()  # nosec B101 - pytest assertions are intentional
    finally:
        sys.setswitchinterval(old_switch_interval)
        start.set()
        thread.join(timeout=5.0)


def test_mc_value_and_date_setter_complete_without_gil_lock_inversion():
    """A Python setter waiting on native valuation does not block valuation's return."""
    original_date = dal.EvaluationDate_Get()
    next_date = dal.Date_(2022, 9, 26)
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))
    valuation_started = threading.Event()
    setter_started = threading.Event()

    def price():
        valuation_started.set()
        return dal.MonteCarlo_Value(product, model, 2**22)["PV"]

    def set_date():
        setter_started.set()
        dal.EvaluationDate_Set(next_date)

    old_switch_interval = sys.getswitchinterval()
    sys.setswitchinterval(100.0)
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as executor:
            # A descheduled observer may miss a completed valuation's lock window.
            for _ in range(3):
                valuation_started.clear()
                valuation = executor.submit(price)
                assert valuation_started.wait(timeout=5.0)  # nosec B101

                deadline = time.monotonic() + 5.0
                while dal._dal._EvaluationDateBarrier_AvailableForTesting():
                    if valuation.done():
                        assert math.isfinite(valuation.result(timeout=30.0))  # nosec B101
                        break
                    if time.monotonic() >= deadline:
                        pytest.fail(
                            "valuation did not hold the evaluation-date barrier"
                        )
                    time.sleep(0.001)
                else:
                    break
            else:
                pytest.fail("valuation did not hold the evaluation-date barrier")

            setter = executor.submit(set_date)
            assert setter_started.wait(timeout=5.0)  # nosec B101
            # Native pricing may release its barrier before this thread resumes.
            if setter.done():
                assert dal._dal._EvaluationDateBarrier_AvailableForTesting()  # nosec B101
            pv = valuation.result(timeout=30.0)
            setter.result(timeout=30.0)

        assert math.isfinite(pv)  # nosec B101 - pytest assertions are intentional
        assert dal.EvaluationDate_Get() == next_date  # nosec B101
    finally:
        sys.setswitchinterval(old_switch_interval)
        dal.EvaluationDate_Set(original_date)


def test_mc_value_serializes_concurrent_native_calls():
    """Concurrent callers remain deterministic under the serialized native contract."""
    call_model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    put_model = dal.BSModelData_New(spot=125.0, vol=0.35, rate=0.01, div=0.0)
    call_product = _make_european_call(100.0, dal.Date_(2023, 9, 25))
    put_product = _make_european_put(110.0, dal.Date_(2023, 9, 25))
    num_paths = 2**18
    expected_call = dal.MonteCarlo_Value(call_product, call_model, num_paths)["PV"]
    expected_put = dal.MonteCarlo_Value(put_product, put_model, num_paths)["PV"]
    rendezvous = threading.Barrier(2)

    def repeatedly_price(product, model):
        results = []
        for _ in range(8):
            rendezvous.wait(timeout=5.0)
            results.append(dal.MonteCarlo_Value(product, model, num_paths)["PV"])
        return results

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as executor:
        call_future = executor.submit(repeatedly_price, call_product, call_model)
        put_future = executor.submit(repeatedly_price, put_product, put_model)
        call_results = call_future.result(timeout=30.0)
        put_results = put_future.result(timeout=30.0)

    assert call_results == [expected_call] * 8  # nosec B101
    assert put_results == [expected_put] * 8  # nosec B101


def test_mc_value_european_call_sobol():
    """MC price of a European call is close to the BS analytical price."""
    spot, vol, rate, div = 100.0, 0.2, 0.05, 0.02
    strike = 100.0
    maturity_years = 1.0

    model = dal.BSModelData_New(spot=spot, vol=vol, rate=rate, div=div)
    product = _make_european_call(strike, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**16, "sobol")
    mc_price = result["PV"]
    bs_price = _bs_call_price(spot, strike, vol, rate, div, maturity_years)

    assert abs(mc_price - bs_price) < 0.5, (  # nosec B101 - pytest assertions are intentional
        f"MC price {mc_price:.4f} too far from BS price {bs_price:.4f}"
    )


def test_mc_value_european_call_mrg32():
    """MC price with MRG32 pseudo-random generator is close to BS price."""
    spot, vol, rate, div = 100.0, 0.2, 0.05, 0.02
    strike = 100.0
    maturity_years = 1.0

    model = dal.BSModelData_New(spot=spot, vol=vol, rate=rate, div=div)
    product = _make_european_call(strike, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**16, "mrg32")
    mc_price = result["PV"]
    bs_price = _bs_call_price(spot, strike, vol, rate, div, maturity_years)

    assert abs(mc_price - bs_price) < 1.0, (  # nosec B101 - pytest assertions are intentional
        f"MRG32 MC price {mc_price:.4f} too far from BS price {bs_price:.4f}"
    )


def test_mc_value_european_put():
    """MC price of a European put is close to the BS analytical put price."""
    spot, vol, rate, div = 100.0, 0.2, 0.05, 0.02
    strike = 100.0
    maturity_years = 1.0

    model = dal.BSModelData_New(spot=spot, vol=vol, rate=rate, div=div)
    product = _make_european_put(strike, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**16, "sobol")
    mc_price = result["PV"]

    # BS put price via put-call parity: P = C - S*exp(-div*T) + K*exp(-r*T)
    call_price = _bs_call_price(spot, strike, vol, rate, div, maturity_years)
    bs_put = call_price - spot * math.exp(-div * maturity_years) + strike * math.exp(
        -rate * maturity_years
    )

    assert abs(mc_price - bs_put) < 0.5, (  # nosec B101 - pytest assertions are intentional
        f"MC put price {mc_price:.4f} too far from BS put price {bs_put:.4f}"
    )


def test_mc_value_otm_call():
    """Deep OTM call has a small but positive price."""
    spot, vol, rate, div = 100.0, 0.2, 0.05, 0.02
    strike = 150.0  # 50% OTM

    model = dal.BSModelData_New(spot=spot, vol=vol, rate=rate, div=div)
    product = _make_european_call(strike, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**16, "sobol")
    mc_price = result["PV"]

    bs_price = _bs_call_price(spot, strike, vol, rate, div, 1.0)
    assert mc_price > 0, "OTM call should have positive price"  # nosec B101 - pytest assertions are intentional
    assert abs(mc_price - bs_price) < 0.3, (  # nosec B101 - pytest assertions are intentional
        f"OTM MC price {mc_price:.4f} too far from BS {bs_price:.4f}"
    )


def test_mc_value_itm_call():
    """Deep ITM call price is close to intrinsic + time value."""
    spot, vol, rate, div = 100.0, 0.2, 0.05, 0.02
    strike = 50.0  # 50% ITM

    model = dal.BSModelData_New(spot=spot, vol=vol, rate=rate, div=div)
    product = _make_european_call(strike, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**16, "sobol")
    mc_price = result["PV"]

    bs_price = _bs_call_price(spot, strike, vol, rate, div, 1.0)
    assert mc_price > strike * 0.4, "ITM call should be well above zero"  # nosec B101 - pytest assertions are intentional
    assert abs(mc_price - bs_price) < 1.0, (  # nosec B101 - pytest assertions are intentional
        f"ITM MC price {mc_price:.4f} too far from BS {bs_price:.4f}"
    )


def test_mc_value_more_paths_more_accurate():
    """More MC paths generally gives a price closer to the analytical value."""
    spot, vol, rate, div = 100.0, 0.2, 0.05, 0.02
    strike = 100.0

    model = dal.BSModelData_New(spot=spot, vol=vol, rate=rate, div=div)
    product = _make_european_call(strike, dal.Date_(2023, 9, 25))
    bs_price = _bs_call_price(spot, strike, vol, rate, div, 1.0)

    result_few = dal.MonteCarlo_Value(product, model, 2**10, "sobol")
    result_many = dal.MonteCarlo_Value(product, model, 2**16, "sobol")

    err_few = abs(result_few["PV"] - bs_price)
    err_many = abs(result_many["PV"] - bs_price)

    assert err_many < err_few, (  # nosec B101 - pytest assertions are intentional
        f"Many-path error {err_many:.4f} should improve on {err_few:.4f}"
    )
    assert err_many < 1.0, f"Many-path error {err_many:.4f} too large"  # nosec B101 - pytest assertions are intentional


# ---- AAD Greeks --------------------------------------------------------------


def test_mc_value_aad_returns_greeks():
    """With enable_aad=True, result dict includes gradient keys."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**14, "sobol", False, True)
    assert "PV" in result  # nosec B101 - pytest assertions are intentional
    greek_keys = [k for k in result if k.startswith("d_")]
    assert len(greek_keys) > 0, f"Expected AAD gradient keys, got: {list(result.keys())}"  # nosec B101 - pytest assertions are intentional


def test_mc_value_aad_pv_close_to_no_aad():
    """PV from AAD path is close to PV from non-AAD path."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result_no_aad = dal.MonteCarlo_Value(product, model, 2**14, "sobol", False, False)
    result_aad = dal.MonteCarlo_Value(product, model, 2**14, "sobol", False, True)

    assert abs(result_no_aad["PV"] - result_aad["PV"]) < 0.5, (  # nosec B101 - pytest assertions are intentional
        f"AAD PV {result_aad['PV']:.4f} differs from "
        f"non-AAD PV {result_no_aad['PV']:.4f}"
    )


def test_mc_value_aad_delta_reasonable():
    """AAD delta (d_spot) is in a reasonable range for an ATM call."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**14, "sobol", False, True)

    delta_keys = [k for k in result if "spot" in k.lower()]
    assert delta_keys, f"Expected spot delta key, got: {list(result.keys())}"  # nosec B101 - pytest assertions are intentional

    delta = result[delta_keys[0]]
    assert 0.0 < delta < 1.0, f"Delta {delta:.4f} out of expected range [0, 1]"  # nosec B101 - pytest assertions are intentional


def test_mc_value_aad_vega_positive():
    """AAD vega (d_vol) is positive for a vanilla call."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**14, "sobol", False, True)

    vega_keys = [k for k in result if "vol" in k.lower()]
    assert vega_keys, f"Expected volatility vega key, got: {list(result.keys())}"  # nosec B101 - pytest assertions are intentional

    vega = result[vega_keys[0]]
    assert vega > 0, f"Vega {vega:.4f} should be positive for a call"  # nosec B101 - pytest assertions are intentional


# ---- Default Arguments -------------------------------------------------------


def test_mc_value_default_method():
    """MonteCarlo_Value uses sobol by default when method is omitted."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**14)
    assert "PV" in result  # nosec B101 - pytest assertions are intentional
    assert result["PV"] > 0  # nosec B101 - pytest assertions are intentional


def test_mc_value_use_bb_flag():
    """MonteCarlo_Value accepts use_bb=True without error."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    result = dal.MonteCarlo_Value(product, model, 2**14, "sobol", True)
    assert "PV" in result  # nosec B101 - pytest assertions are intentional


# ---- Compiled Evaluator Flag ---------------------------------------------------


def test_mc_value_compiled_flag_parity():
    """The compiled default and explicit tree selection produce the same PV."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    pv_default = dal.MonteCarlo_Value(product, model, 2**14)["PV"]
    pv_compiled = dal.MonteCarlo_Value(product, model, 2**14, compiled=True)["PV"]
    pv_tree_walk = dal.MonteCarlo_Value(product, model, 2**14, compiled=False)["PV"]
    pv_unset = dal.MonteCarlo_Value(product, model, 2**14, compiled=None)["PV"]

    assert abs(pv_compiled - pv_tree_walk) < 1e-8  # nosec B101 - pytest assertions are intentional
    assert pv_default == pv_compiled == pv_unset  # nosec B101 - pytest assertions are intentional


def test_mc_value_compiled_flag_parity_aad():
    """The compiled flag preserves PV and every greek in the AAD path."""
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.02)
    product = _make_european_call(100.0, dal.Date_(2023, 9, 25))

    res_compiled = dal.MonteCarlo_Value(
        product, model, 2**14, enable_aad=True, compiled=True)
    res_tree_walk = dal.MonteCarlo_Value(
        product, model, 2**14, enable_aad=True, compiled=False)

    assert res_compiled.keys() == res_tree_walk.keys()  # nosec B101 - pytest assertions are intentional
    for key in res_compiled:
        assert abs(res_compiled[key] - res_tree_walk[key]) < 1e-8  # nosec B101 - pytest assertions are intentional


def test_mc_second_order_uses_named_settings_and_plain_dictionary_results():
    product = dal.Product_New(
        ["SCALE", dal.Date_(2026, 10, 1)], ["2", "pay PAYS SCALE * spot() ^ 2"]
    )
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.03, div=0.01)
    settings = dal.MonteCarloSettings_(second_order_inputs=["spot", "SCALE"])
    assert settings.second_order_inputs == ["spot", "SCALE"]

    result = dal.MonteCarlo_ValueWithSettings(
        product,
        model,
        16,
        valuation=dal.ScriptValuationSettings_(evaluation_date=dal.Date_(2026, 10, 1)),
        simulation=settings,
    )

    assert result["PV"] == pytest.approx(20000.0)
    assert result["d_spot"] == pytest.approx(400.0)
    assert result["d2_spot"] == pytest.approx(4.0)
    assert result["d2_SCALE"] == pytest.approx(0.0)
    assert "d2_vol" not in result


def test_mc_second_order_rejects_unknown_and_duplicate_inputs():
    product = dal.Product_New([dal.Date_(2026, 10, 1)], ["pay PAYS spot() ^ 2"])
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.03, div=0.01)
    valuation = dal.ScriptValuationSettings_(evaluation_date=dal.Date_(2026, 10, 1))
    for selection in (["unknown"], ["spot", "spot"]):
        with pytest.raises(RuntimeError, match="InvalidSecondOrderInput"):
            dal.MonteCarlo_ValueWithSettings(
                product,
                model,
                16,
                valuation=valuation,
                simulation=dal.MonteCarloSettings_(second_order_inputs=selection),
            )


def test_mc_full_hessian_and_optional_jit_modes():
    today = dal.Date_(2026, 10, 1)
    product = dal.Product_New(["SCALE", today], ["2", "pay PAYS SCALE * spot() ^ 2"])
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.03, div=0.01)
    settings = dal.MonteCarloSettings_(
        second_order_inputs=["SCALE", "spot"], full_hessian=True, adaptive_jit=True, jit_checkpoint=True
    )
    assert settings.full_hessian and settings.adaptive_jit and settings.jit_checkpoint
    result = dal.MonteCarlo_ValueWithRisk(
        product, model, 16, request=dal.RiskRequest_(inputs=["model:0"]),
        valuation=dal.ScriptValuationSettings_(evaluation_date=today), simulation=settings,
    )
    assert result.second_order_names == ["SCALE", "spot"]
    assert result.hessian[0, 1] == pytest.approx(200.0)
    assert result.hessian[1, 1] == pytest.approx(4.0)
    assert result.legacy_values["d2[spot,SCALE]"] == pytest.approx(200.0)
    settings.full_hessian = False
    assert not settings.full_hessian


def test_mc_structured_risk_retains_second_order_results():
    product = dal.Product_New([dal.Date_(2026, 10, 1)], ["pay PAYS spot() ^ 2"])
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.03, div=0.01)
    result = dal.MonteCarlo_ValueWithRisk(
        product,
        model,
        16,
        request=dal.RiskRequest_(inputs=["model:0"]),
        valuation=dal.ScriptValuationSettings_(evaluation_date=dal.Date_(2026, 10, 1)),
        simulation=dal.MonteCarloSettings_(second_order_inputs=["spot"]),
    )
    assert result.second_order_names == ["spot"]
    assert result.second_order_values == [pytest.approx(2.0)]
    assert result.legacy_values["d2_spot"] == pytest.approx(2.0)


def test_frozen_live_exercise_second_order_projection_and_replay_budget():
    today = dal.Date_(2026, 10, 10)
    valuation = dal.ScriptValuationSettings_(evaluation_date=today)
    product = dal.Product_New(
        [dal.Date_(2027, 4, 10), dal.Date_(2027, 10, 10)],
        ["EXERCISE MAX(100 - spot(), 0)"] * 2,
    )
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.05, div=0.0)
    settings = dal.MonteCarloSettings_(smooth=2.0, lsmc_training_paths=256, second_order_inputs=["vol", "spot"])
    ordinary = dal.MonteCarlo_ValueWithSettings(product, model, 129, valuation=valuation, simulation=settings)
    structured = dal.MonteCarlo_ValueWithRisk(
        product, model, 129, request=dal.RiskRequest_(inputs=["model:0"]), valuation=valuation, simulation=settings,
    )
    assert structured.second_order_names == ["vol", "spot"]
    assert structured.second_order_values == [ordinary["d2_vol"], ordinary["d2_spot"]]
    assert structured.legacy_values["PV"] == ordinary["PV"]
    assert structured.legacy_values["d_spot"] == ordinary["d_spot"]
    assert settings.lsmc_second_order_recording_capacity_budget_bytes is None
    settings.lsmc_second_order_recording_capacity_budget_bytes = 0
    with pytest.raises(RuntimeError, match="Tape capacity budget exceeded"):
        dal.MonteCarlo_ValueWithSettings(product, model, 129, valuation=valuation, simulation=settings)
    with pytest.raises(RuntimeError, match="Tape capacity budget exceeded"):
        dal.MonteCarlo_ValueWithRisk(
            product, model, 129, request=dal.RiskRequest_(inputs=["model:0"]), valuation=valuation, simulation=settings,
        )
    settings.second_order_inputs = None
    settings.enable_aad = True
    old = dal.MonteCarlo_ValueWithSettings(product, model, 129, valuation=valuation, simulation=settings)
    assert "d2_spot" not in old
    assert "d_spot" in old
    with pytest.raises(TypeError, match="lsmc_second_order_recording_capacity_budget_bytes"):
        dal.MonteCarloSettings_(lsmc_second_order_recording_capacity_budget_bytes=True)
