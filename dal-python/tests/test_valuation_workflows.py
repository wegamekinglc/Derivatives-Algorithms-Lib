"""Pricing method, portfolio scenario and named term curve contracts."""

import math

import dal
import numpy as np
import pytest


TODAY = dal.Date_(2026, 9, 28)
EXPIRY = dal.Date_(2027, 9, 28)
END = dal.Date_(2028, 9, 28)


def curve(log_df):
    return dal.DiscountLogDF_New("usd", "USD", [TODAY, END], [0.0, log_df])


def equity():
    return dal.EquityVanilla_New("PUT", 100.0, [EXPIRY])


def model():
    return dal.BSModelData_New(100.0, 0.2, 0.05, 0.0)


def test_price_and_inspect_discrete_exercise():
    request = dal.PricingRequest_New(equity(), model(), TODAY, risk_order=1)
    methods = dal.InspectPricingMethods(request)
    assert [row["method"] for row in methods] == ["Analytic", "PDE", "MonteCarlo"]
    assert methods[0]["max_risk_order"] == 2
    assert methods[0]["reason"] == ""
    result = dal.ValueByPricingMethod(request)
    assert result["method"] == "Analytic"
    assert result["engine"] == "Black"
    assert result["price"] == pytest.approx(5.573526, abs=1e-5)
    assert result["risks"]["Delta"] == pytest.approx(-0.363169, abs=1e-5)
    assert dal.ValueByPricingMethod(request, "MonteCarlo")["price"] == pytest.approx(result["price"], abs=0.01)
    put = dal.EquityVanilla_New("PUT", 100.0, [EXPIRY, END])
    bermudan = dal.PricingRequest_New(put, model(), TODAY, pde=dal.EarlyExercisePdeSettings_())
    assert dal.InspectPricingMethods(bermudan)[0]["reason"]
    with pytest.raises(RuntimeError):
        dal.ValueByPricingMethod(bermudan, "Analytic")
    assert dal.ValueByPricingMethod(bermudan)["method"] == "PDE"


def test_reject_invalid_pricing_inputs_at_construction():
    for settings in ({"paths": 0}, {"paths": -1}, {"risk_order": -1}, {"risk_order": 3}):
        with pytest.raises(RuntimeError):
            dal.PricingRequest_New(equity(), model(), TODAY, **settings)
    with pytest.raises(TypeError):
        dal.PricingRequest_New(equity(), model(), TODAY, risk_order=1.5)


def test_physical_delivery_uses_term_snapshot_and_rejects_bad_routes():
    direct = dal.GsrTermProjection_New("A", "3M", curve(-0.08))
    spread = dal.GsrTermProjection_New("B", "3M", curve(-0.02), "A", "3M")

    def snapshot(projections):
        return dal.SnapshotGSRTermCurves("term", "OIS", "CSA1", curve(-0.04), projections, [TODAY, END])

    for invalid in ([spread], [direct, direct], []):
        with pytest.raises(RuntimeError):
            snapshot(invalid)
    vol = dal.GSRVolData_New("vol", [TODAY], [0.0], [TODAY], [1.0])
    rates = dal.GSRModelData_New("rates", snapshot([spread, direct]), vol)
    product = dal.Product_New(["STREAM swap", EXPIRY, END], ["USD", "EXERCISE INTO swap", "swap PAYS 0.03"])
    request = dal.PricingRequest_New(product, rates, TODAY, paths=128)
    assert dal.InspectPricingMethods(request)[0]["reason"]
    value = dal.ValueByPricingMethod(request)
    assert value["engine"] == "PhysicalAMC"
    assert value["price"] == pytest.approx(0.03 * math.exp(-0.04), abs=1e-12)
    coupon = dal.Product_New(
        ["STREAM swap", EXPIRY, EXPIRY],
        ["USD", "EXERCISE INTO swap",
         "swap PAYS FIX(IR[USD,TERM,B,3M,2027-09-28,2027-12-28,ACT_365F]) "
         "- FIX(IR[USD,TERM,A,3M,2027-09-28,2027-12-28,ACT_365F]) ON 2027-12-28"],
    )
    spread_value = dal.ValueByPricingMethod(dal.PricingRequest_New(coupon, rates, TODAY, paths=128))
    expected = (math.exp(0.10 * 91 / 731) - math.exp(0.08 * 91 / 731)) / (91 / 365)
    assert spread_value["price"] == pytest.approx(expected * math.exp(-0.04 * 456 / 731), abs=1e-12)


def swap(start):
    basis = dal.DayBasis_New("ACT_365F")
    tenor = dal.PeriodLength_New("3M")
    leg = dal.RateLegConvention_New(tenor, basis)
    identity = dal.FixingIdentity_()
    identity.index_name = "USD-3M"
    identity.fixing_hour = 11
    identity.fixing_minute = 0
    terms = dal.FixedFloatTradeTerms_(
        notional=100000.0, contract_rate=0.05, pay_fixed=True, fixed_leg=leg, float_leg=leg,
        float_index=dal.RateIndexConvention_New(tenor, basis, dal.CollateralType_OIS()),
        fixing_identity=identity, forecast_component_key="usd", discount_component_key="usd",
    )
    return dal.RateTradeDefinition_(
        instrument_id="swap", instrument_type=dal.RateInstrumentType.IRS, trade_date=start,
        start_date=start, maturity_date=EXPIRY, currency="USD", terms=dal.IrsTradeTerms_(value=terms),
    )


def portfolio(start):
    market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(TODAY, 9, 0), result_currency="USD",
        curve_components={"usd": curve(-0.04)}, fixings=dal.MarketFixingSnapshot_New({}),
    )
    option = dal.ScenarioOption_New("put", "USD", equity(), model())
    return dal.ScenarioPortfolio_New(market, [swap(start), option])


@pytest.mark.parametrize("operation", [dal.RevaluePortfolio, dal.EstimatePortfolioChange])
def test_scenarios_withhold_only_the_overflowing_currency(operation):
    market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(TODAY, 9, 0), result_currency="USD",
        curve_components={"usd": curve(-0.04)}, fixings=dal.MarketFixingSnapshot_New({}),
    )
    call = dal.EquityVanilla_New("CALL", 1.0, [EXPIRY])
    underlying = dal.BSModelData_New(100.0, 0.2, 0.0, 0.0)
    options = [dal.ScenarioOption_New(name, currency, call, underlying)
               for name, currency in (("a", "USD"), ("b", "USD"), ("c", "EUR"))]
    book = dal.ScenarioPortfolio_New(market, options)
    shifts = [dal.SpotShift_New(name, 1.0, 1.e308) for name in ("a", "b", "c")]
    result = operation(book, shifts)
    first, overflow, other = result["trades"]
    assert first["change"] > 0.0
    assert overflow["change"] is None and overflow["error"]
    assert other["change"] == pytest.approx(1.e308)
    assert result["changes_by_currency"] == {"EUR": other["change"]}


def test_scenarios_replay_order_and_withhold_partial_totals():
    book = portfolio(dal.Date_(2026, 10, 1))
    add = dal.SpotShift_New("put", 1.0, 10.0)
    scale = dal.SpotShift_New("put", 0.8, 0.0)
    result = dal.RevaluePortfolio(book, [add, scale])
    assert not result["first_order"]
    assert not result["recalibrated"] and not result["retrained"]
    assert result["steps"][1]["after"] == 88.0
    assert dal.RevaluePortfolio(result["base"], [scale, add])["steps"][1]["after"] == 90.0
    small = [dal.LogDiscountShift_New("usd", END, -1e-7), dal.SpotShift_New("put", 1.0, 1e-5)]
    estimate = dal.EstimatePortfolioChange(book, small)
    assert estimate["first_order"]
    full = dal.RevaluePortfolio(book, small)
    assert [r["id"] for r in full["trades"]] == ["swap", "put"]
    assert full["trades"][0]["change"] != 0.0
    assert estimate["changes_by_currency"]["USD"] == pytest.approx(full["changes_by_currency"]["USD"], abs=1e-8)
    failure = dal.RevaluePortfolio(portfolio(dal.Date_(2026, 9, 1)), [add])
    assert failure["trades"][0]["change"] is None
    assert failure["trades"][0]["error"]
    assert failure["trades"][1]["change"] is not None
    assert failure["changes_by_currency"] == {}
    with pytest.raises(RuntimeError):
        dal.RevaluePortfolio(book, [dal.SpotShift_New("missing", 1.0, 1.0)])


def test_batch_scenarios_matrix_buffer_and_jit_cache_controls():
    book = portfolio(dal.Date_(2026, 10, 1))
    scenarios = [
        [dal.SpotShift_New("put", 0.95, 0.0)],
        [dal.LogDiscountShift_New("usd", END, -0.005)],
        [dal.SpotShift_New("put", 1.05, 0.0), dal.LogDiscountShift_New("usd", END, 0.005)],
        [],
    ]
    batch_full = dal.RevaluePortfolioBatch(book, scenarios)
    batch_first = dal.EstimatePortfolioChangeBatch(book, scenarios)
    assert len(batch_full) == len(scenarios)
    assert len(batch_first) == len(scenarios)
    for idx, shifts in enumerate(scenarios):
        ref = dal.RevaluePortfolio(book, shifts)
        assert batch_full[idx]["changes_by_currency"]["USD"] == pytest.approx(ref["changes_by_currency"]["USD"], abs=1e-12)

    mat = dal.RevaluePortfolioBatchMatrix(book, scenarios)
    assert mat["trade_ids"] == ["swap", "put"]
    assert mat["currencies"] == ["USD", "USD"]
    assert mat["values"].shape == (4, 2)
    assert mat["changes"].shape == (4, 2)
    assert mat["base"].shape == (2,)
    mv = memoryview(mat["changes"])
    assert mv.format == "d"
    assert mv.shape == (4, 2)
    assert mv.c_contiguous
    arr = np.asarray(mat["changes"], copy=False)
    assert arr.dtype == np.float64 and arr.shape == (4, 2) and arr.flags["C_CONTIGUOUS"]
    assert arr.__array_interface__["data"][0] == mat["changes"].data_ptr
    for s in range(4):
        for t in range(2):
            assert mv[s, t] == pytest.approx(batch_full[s]["trades"][t]["change"], abs=1e-12)
            assert arr[s, t] == pytest.approx(batch_full[s]["trades"][t]["change"], abs=1e-12)

    prev = dal.Jit_KernelCacheStats()
    assert isinstance(dal.Jit_Available(), bool)
    assert isinstance(dal.Jit_Avx512Available(), bool)
    dal.Jit_ConfigureKernelCache(32, 8 * 1024 * 1024)
    stats = dal.Jit_KernelCacheStats()
    if dal.Jit_Available():
        assert stats["max_entries"] == 32
        assert stats["max_code_bytes"] == 8 * 1024 * 1024
    else:
        assert stats["max_entries"] == 0
        assert stats["max_code_bytes"] == 0
    dal.Jit_ClearKernelCache(True)
    cleared = dal.Jit_KernelCacheStats()
    assert cleared["entries"] == 0 and cleared["hits"] == 0
    dal.Jit_ConfigureKernelCache(prev["max_entries"], prev["max_code_bytes"])

    dal.Jit_ResetExecutionStats()
    reset_exec = dal.Jit_ExecutionStats()
    assert reset_exec["hits"] == 0 and reset_exec["fallbacks"] == 0 and reset_exec["compilations"] == 0
    assert reset_exec["fallbacks_by_reason"] == {}
    mc_req = dal.PricingRequest_New(equity(), model(), TODAY, paths=1024)
    assert dal.ValueByPricingMethod(mc_req, "MonteCarlo")["price"] > 0.0
    exec_stats = dal.Jit_ExecutionStats()
    if dal.Jit_Available():
        assert exec_stats["hits"] >= 1
        assert exec_stats["compilations"] >= 1
        assert exec_stats["total_compile_seconds"] >= 0.0
    dal.Jit_ResetExecutionStats()
    assert dal.Jit_ExecutionStats()["hits"] == 0


def test_quote_scenario_refit_batch_and_zero_copy_matrix():
    today = dal.Date_(2026, 10, 1)
    book = portfolio(today)
    qbook = dal.QuoteScenarioPortfolio_New(book, [], [], [], 1024)
    scenarios = [
        [dal.SpotShift_New("put", 0.95, 0.0)],
        [dal.VolatilityShift_New("put", 0.02)],
        [dal.SpotShift_New("put", 1.05, 0.0), dal.VolatilityShift_New("put", -0.01)],
        [],
    ]
    batch = dal.RevaluePortfolioWithRefitBatch(qbook, scenarios)
    assert len(batch) == len(scenarios)
    for idx, shifts in enumerate(scenarios):
        ref = dal.RevaluePortfolioWithRefit(qbook, shifts)
        assert batch[idx]["changes_by_currency"]["USD"] == pytest.approx(ref["changes_by_currency"]["USD"], abs=1e-12)
    mat = dal.RevaluePortfolioWithRefitBatchMatrix(qbook, scenarios)
    assert mat["values"].shape == (4, 2)
    assert mat["changes"].shape == (4, 2)
    mv = memoryview(mat["changes"])
    assert mv.format == "d" and mv.c_contiguous
    arr = np.asarray(mat["changes"], copy=False)
    assert arr.dtype == np.float64 and arr.shape == (4, 2) and arr.flags["C_CONTIGUOUS"]
    assert arr.__array_interface__["data"][0] == mat["changes"].data_ptr
    for s in range(4):
        for t in range(2):
            assert mv[s, t] == pytest.approx(batch[s]["trades"][t]["change"], abs=1e-12)
            assert arr[s, t] == pytest.approx(batch[s]["trades"][t]["change"], abs=1e-12)
