"""Typed native rate cashflow pricing surface."""

import gc
import weakref
from types import MappingProxyType

import dal
import pytest


def _deposit_inputs(*, notional=100.0, contract_rate=0.05):
    today = dal.Date_(2026, 1, 15)
    maturity = dal.Date_(2027, 1, 15)
    curve = dal.DiscountPWC_New("usd", "USD", [maturity], [0.04])
    index = dal.RateIndexConvention_New(
        dal.PeriodLength_New("3M"),
        dal.DayBasis_New("ACT_365F"),
        dal.CollateralType_OIS(),
    )
    terms = dal.DepositTradeTerms_(
        notional=notional,
        contract_rate=contract_rate,
        lend=True,
        index=index,
        discount_component_key="discount",
    )
    trade = dal.RateTradeDefinition_(
        instrument_id="deposit-1",
        instrument_type=dal.RateInstrumentType.DEPOSIT,
        trade_date=today,
        start_date=today,
        maturity_date=maturity,
        currency="USD",
        terms=terms,
    )
    market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(today, 10, 30),
        result_currency="USD",
        curve_components={"discount": curve},
        fixings=dal.MarketFixingSnapshot_New({}),
    )
    return trade, market


@pytest.mark.parametrize(
    "names", [("DISCOUNT", "discount"), ("discount", "DISCOUNT"), ("discount", b"discount"), (b"discount", "discount")]
)
def test_market_rejects_ambiguous_curve_names_but_accepts_case_insensitive_lookup(names):
    trade, _ = _deposit_inputs()
    curves = [dal.DiscountPWC_New("usd", "USD", [dal.Date_(2027, 1, 15)], [r]) for r in (0.04, 0.05)]

    def market(components):
        return dal.RatePricingMarket_(
            valuation_time=dal.DateTime_(dal.Date_(2026, 1, 15), 10, 30),
            result_currency="USD",
            curve_components=components,
            fixings=dal.MarketFixingSnapshot_New({}),
        )

    with pytest.raises(ValueError, match="curve_components") as error:
        market(dict(zip(names, curves)))
    for name in names:
        assert repr(name) in str(error.value)  # nosec B101
    assert dal.PriceRateTrades(trades=[trade], market=market({names[0]: curves[0]}))[0].succeeded  # nosec B101
    readonly = MappingProxyType({names[0]: curves[0]})
    assert dal.PriceRateTrades(trades=[trade], market=market(readonly))[0].succeeded  # nosec B101
    with pytest.raises(TypeError):
        market([("discount", curves[0])])


def test_fixing_snapshot_combines_compatible_histories_and_rejects_conflicting_values():
    first = dal.DateTime_(dal.Date_(2026, 1, 15), 10, 30)
    second = dal.DateTime_(dal.Date_(2026, 1, 16), 10, 30)
    snapshot = dal.MarketFixingSnapshot_New({"USD": {first: 0.04}, "usd": {first: 0.04, second: 0.05}})
    assert snapshot.find("USD", first) == 0.04  # nosec B101
    assert snapshot.find("USD", second) == 0.05  # nosec B101
    with pytest.raises(ValueError, match="Conflicting fixing"):
        dal.MarketFixingSnapshot_New({"USD": {first: 0.04}, "usd": {first: 0.05}})


def test_keyword_only_deposit_pricing_calls_native_cashflow_kernel():
    trade, market = _deposit_inputs()

    result = dal.PriceRateTrades(trades=[trade], market=market)
    aad = dal.RateTradeNodeSensitivities(
        trade=trade,
        market=market,
        component_key="discount",
    )

    assert len(result) == 1  # nosec B101
    assert result[0].instrument_id == "deposit-1"  # nosec B101
    assert result[0].instrument_type == dal.RateInstrumentType.DEPOSIT  # nosec B101
    assert result[0].succeeded is True  # nosec B101
    assert result[0].currency == "USD"  # nosec B101
    assert result[0].dependency_component_keys == ("discount",)  # nosec B101
    assert aad.eligible is True  # nosec B101
    assert len(aad.gradient) == 1  # nosec B101
    assert aad.reason == ""  # nosec B101


def test_xccy_fx_spot_delta_single_and_batch_contract():
    today, start, maturity = (dal.Date_(2026, 1, 15), dal.Date_(2026, 4, 15), dal.Date_(2027, 4, 15))
    valuation_time = dal.DateTime_(today, 10, 30)
    basis = dal.DayBasis_New("ACT_365F")
    ois = dal.CollateralType_OIS()

    def block(currency, rate):
        curve = dal.DiscountPWC_New(currency, currency, [maturity], [rate])
        return dal.CurveBlock_New(currency, currency, {ois: curve}, {}, basis)

    domestic, foreign = block("USD", 0.03), block("EUR", 0.02)

    def market_at(spot):
        xccy = dal.CrossCurrencyMarket_New(
            domestic_block=domestic, foreign_block=foreign, fx_spot=spot,
            valuation_time=valuation_time, collateral_currency="USD",
        )
        return dal.RatePricingMarket_(
            valuation_time=valuation_time, result_currency="GBP", curve_components={}, xccy_market=xccy,
        )

    convention = dal.CrossCurrencyConvention_()
    convention.domestic_index = convention.foreign_index = dal.RateIndexConvention_New(dal.PeriodLength_New("3M"), basis, ois)
    convention.domestic_leg = convention.foreign_leg = dal.RateLegConvention_New(dal.PeriodLength_New("12M"), basis)
    convention.final_notional_exchange = True
    config = dal.CrossCurrencySwapConfig_()
    config.pair = dal.CurrencyPair_New("USD", "EUR")
    config.convention = convention
    terms = dal.XccyTradeTerms_(
        position_count=1.0, contract_spread=0.001, spread_on_foreign_leg=True, receive_non_spread_pay_spread=True, config=config,
    )
    trade = dal.RateTradeDefinition_(
        instrument_id="xccy", instrument_type=dal.RateInstrumentType.XCCY, trade_date=today, start_date=start,
        maturity_date=maturity, currency="USD", terms=terms,
    )
    market = market_at(1.2)
    result = dal.XccyFxSpotDelta(trade, market)
    assert result.status == "OK", result.error  # nosec B101
    assert result.error == ""  # nosec B101
    assert result.instrument_id == "xccy"  # nosec B101
    assert (str(result.pair.domestic), str(result.pair.foreign)) == ("USD", "EUR")  # nosec B101
    assert (result.pv_currency, result.spot_unit, result.delta_unit) == ("USD", "USD/EUR", "EUR")  # nosec B101
    prices = [
        dal.PriceRateTrades(trades=[trade], market=market_at(spot))[0]
        for spot in (1.2, 1.2001, 1.1999)
    ]
    assert all(row.succeeded for row in prices)  # nosec B101
    assert result.pv == pytest.approx(prices[0].pv)  # nosec B101
    assert result.delta == pytest.approx((prices[1].pv - prices[2].pv) / 0.0002)  # nosec B101
    with pytest.raises(AttributeError):
        result.delta = 0.0

    deposit, _ = _deposit_inputs()
    batch = dal.XccyFxSpotDeltaBatch([trade, deposit, trade], market)
    assert [row.instrument_id for row in batch] == ["xccy", "deposit-1", "xccy"]  # nosec B101
    assert [row.status for row in batch] == ["OK", "UNSUPPORTED_TRADE_TYPE", "OK"]  # nosec B101
    assert batch[0].delta == batch[2].delta == result.delta  # nosec B101
    assert batch[1].pv is None and batch[1].delta is None and batch[1].pair is None  # nosec B101
    assert batch[1].error  # nosec B101
    assert dal.XccyFxSpotDeltaBatch([], market) == []  # nosec B101
    with pytest.raises(TypeError):
        dal.XccyFxSpotDeltaBatch([trade, "not a trade"], market)


def _refit_trade():
    from test_xccy_calibration import _spot, _today

    convention = dal.CrossCurrencyConvention_()
    basis = dal.DayBasis_New("ACT_365F")
    convention.domestic_index = convention.foreign_index = dal.RateIndexConvention_New(
        dal.PeriodLength_New("3M"), basis, dal.CollateralType_OIS()
    )
    convention.domestic_leg = convention.foreign_leg = dal.RateLegConvention_New(dal.PeriodLength_New("6M"), basis)
    convention.final_notional_exchange = True
    config = dal.CrossCurrencySwapConfig_()
    config.pair = dal.CurrencyPair_New("USD", "EUR")
    config.convention = convention
    terms = dal.XccyTradeTerms_(
        position_count=1.0, contract_spread=0.001, spread_on_foreign_leg=True, receive_non_spread_pay_spread=True, config=config,
    )
    trade = dal.RateTradeDefinition_(
        instrument_id="xccy", instrument_type=dal.RateInstrumentType.XCCY, trade_date=_today(), start_date=_spot(),
        maturity_date=_spot().AddDays(730), currency="USD", terms=terms,
    )
    return trade, config


def test_staged_xccy_node_risk_uses_original_curve_handles():
    from test_xccy_calibration import _make_xccy_instruments, _today

    trade, _ = _refit_trade()
    time = dal.DateTime_(_today(), 0, 0)
    instruments, knots = _make_xccy_instruments(1.10, years=(2,))

    def curve(currency, rate):
        return dal.DiscountPWC_New(currency, currency, knots, [rate])

    usd, eur = curve("USD", 0.04), curve("EUR", 0.03)
    builder = dal.CrossCurrencyCalibrationSpecBuilder_()
    builder.today, builder.fx_spot = _today(), 1.10
    builder.basis_pair = dal.CurrencyPair_New("USD", "EUR")
    builder.domestic_curve_block = dal.CurveBlock_New(usd)
    builder.foreign_curve_block = dal.CurveBlock_New(eur)
    builder.instruments, builder.knot_dates = instruments, knots
    result = dal.CalibrateXccyMarket(builder.Build())
    components = {"usd": usd, "eur": eur, "basis": result.basis_curve, "unused": curve("USD", 0.04)}

    def market(xccy):
        return dal.RatePricingMarket_(
            valuation_time=time, result_currency="USD", curve_components=components, xccy_market=xccy,
        )

    def bumped_pv(usd_rate, eur_rate, basis_rate):
        xccy = dal.CrossCurrencyMarket_New(
            domestic_block=dal.CurveBlock_New(curve("USD", usd_rate)),
            foreign_block=dal.CurveBlock_New(curve("EUR", eur_rate)),
            fx_spot=1.10, valuation_time=time, collateral_currency="USD", basis_curve=curve("USD", basis_rate),
        )
        price, = dal.PriceRateTrades(trades=[trade], market=market(xccy))
        assert price.succeeded, price.error  # nosec B101
        return price.pv

    calibrated = market(result.market)
    price, = dal.PriceRateTrades(trades=[trade], market=calibrated)
    assert price.succeeded, price.error  # nosec B101
    assert price.dependency_component_keys == ("usd", "eur", "basis")  # nosec B101
    rates = [0.04, 0.03, result.basis_curve.right_forwards[0]]
    for i, key in enumerate(price.dependency_component_keys):
        risk = dal.RateTradeNodeSensitivities(trade=trade, market=calibrated, component_key=key)
        assert risk.eligible, risk.reason  # nosec B101
        assert risk.pv == pytest.approx(price.pv, abs=1e-10)  # nosec B101
        high, low = rates.copy(), rates.copy()
        high[i] += 1e-6
        low[i] -= 1e-6
        expected = (bumped_pv(*high) - bumped_pv(*low)) / 2e-6
        assert abs(expected) > 1e-6  # nosec B101
        assert risk.gradient == pytest.approx([expected], abs=1e-7)  # nosec B101
    unused = dal.RateTradeNodeSensitivities(trade=trade, market=calibrated, component_key="unused")
    assert not unused.eligible and unused.reason == "TRADE_DOES_NOT_DEPEND_ON_COMPONENT"  # nosec B101


def test_xccy_fx_spot_refit_delta_batch():
    from test_xccy_calibration import _make_xccy_spec

    spec, _ = _make_xccy_spec(dal.CurveSolveMode.EXACT, years=(2,))
    base = dal.CalibrateXccyMarket(spec)
    trade, _ = _refit_trade()
    deposit, _ = _deposit_inputs()
    rows = dal.XccyFxSpotRefitDeltaBatch(trades=[trade, deposit, trade], base=base, step=1e-4)
    assert [row.status for row in rows] == ["OK", "UNSUPPORTED_TRADE_TYPE", "OK"]  # nosec B101
    row = rows[0]
    assert row.fixed.instrument_id == "xccy"  # nosec B101
    assert (row.fixed.spot_unit, row.fixed.delta_unit) == ("USD/EUR", "EUR")  # nosec B101
    assert row.up.status == row.down.status == "OK"  # nosec B101
    assert max(row.up.max_abs_residual, row.down.max_abs_residual) <= 1e-8  # nosec B101
    assert row.refit_delta == pytest.approx((row.up.pv - row.down.pv) / 2e-4)  # nosec B101
    assert row.difference == pytest.approx(row.refit_delta - row.fixed.delta)  # nosec B101
    assert rows[1].refit_delta is None and rows[1].difference is None  # nosec B101
    assert rows[2].refit_delta == row.refit_delta  # nosec B101
    with pytest.raises(AttributeError):
        row.up.pv = 0.0
    with pytest.raises(RuntimeError, match="step"):
        dal.XccyFxSpotRefitDeltaBatch([trade], base, 1.1)
    approximate, _ = _make_xccy_spec(dal.CurveSolveMode.APPROXIMATE)
    with pytest.raises(RuntimeError, match="EXACT"):
        dal.XccyFxSpotRefitDeltaBatch([trade], dal.CalibrateXccyMarket(approximate), 1e-4)


def test_xccy_fx_spot_refit_missing_side_is_none():
    from test_xccy_calibration import _make_baseline_curves, _spot, _today

    trade, config = _refit_trade()
    config.domestic_notional = 110.0
    maturity = _spot().AddDays(730)
    builder = dal.CrossCurrencyCalibrationSpecBuilder_()
    builder.today, builder.basis_pair, builder.fx_spot = _today(), config.pair, 1.1
    builder.domestic_curve_block, builder.foreign_curve_block = _make_baseline_curves()
    builder.instruments = [dal.CrossCurrencySwap_New(_today(), _spot(), maturity, -0.01, config)]
    builder.knot_dates = [maturity]
    builder.tolerance, builder.max_evaluations = 0.015, 1
    base = dal.CalibrateXccyMarket(builder.Build())
    row, = dal.XccyFxSpotRefitDeltaBatch([trade], base, 0.02)
    assert row.status == "REFIT_FAILED" and row.fixed.delta is not None  # nosec B101
    assert row.up.status == "OK" and row.up.pv is not None  # nosec B101
    assert row.down.status == "NOT_CONVERGED" and row.down.error  # nosec B101
    assert row.down.pv is None and row.down.max_abs_residual is None  # nosec B101
    assert row.refit_delta is None and row.difference is None  # nosec B101


def test_prepared_pricing_owns_inputs_and_preserves_price_risk_failures():
    valid, market = _deposit_inputs()
    invalid, _ = _deposit_inputs(notional=float("nan"))
    trades = [valid, invalid, valid]
    prepared = dal.PreparedRateTrades_New(trades=trades)
    expected = dal.PriceRateTrades(trades=trades, market=market)
    expected_risk = dal.RateTradeNodeSensitivitiesBatch(
        trades=trades, market=market, component_keys=["discount", "missing", "discount"]
    )
    sources = (weakref.ref(valid), weakref.ref(invalid))
    trades.clear()
    del trades, valid, invalid
    gc.collect()
    assert all(source() is None for source in sources)
    assert prepared.size == 3
    for _ in range(2):
        actual = dal.PreparedRateTrades_Get_Prices(prepared=prepared, market=market)
        risk = dal.PreparedRateTrades_Get_NodeSensitivities(
            prepared=prepared,
            market=market,
            component_keys=["discount", "missing", "discount"],
        )
        assert [
            (r.succeeded, r.pv, r.error, r.dependency_component_keys) for r in actual
        ] == [
            (r.succeeded, r.pv, r.error, r.dependency_component_keys) for r in expected
        ]
        assert [
            (
                c.component_key,
                c.result.eligible,
                c.result.pv,
                c.result.gradient,
                c.result.reason,
            )
            for c in risk
        ] == [
            (
                c.component_key,
                c.result.eligible,
                c.result.pv,
                c.result.gradient,
                c.result.reason,
            )
            for c in expected_risk
        ]
    with pytest.raises(TypeError):
        dal.PreparedRateTrades_New([])
    with pytest.raises(TypeError):
        dal.PreparedRateTrades_Get_Prices(prepared, market)
    with pytest.raises(TypeError):
        dal.PreparedRateTrades_Get_NodeSensitivities(prepared, market, ["discount"])
    with pytest.raises(TypeError):
        dal.PreparedRateTrades_Get_NodeSensitivities(
            prepared=prepared, market=market, component_keys=("discount",)
        )
    with pytest.raises(AttributeError):
        prepared.size = 0
    empty = dal.PreparedRateTrades_New(trades=[])
    assert empty.size == 0
    assert dal.PreparedRateTrades_Get_Prices(prepared=empty, market=market) == []
    assert (
        dal.PreparedRateTrades_Get_NodeSensitivities(
            prepared=empty, market=market, component_keys=["discount"]
        )
        == []
    )


def test_invalid_deposit_node_sensitivity_is_canonical_and_does_not_raise():
    trade, market = _deposit_inputs(notional=float("nan"))

    priced = dal.PriceRateTrades(trades=[trade], market=market)[0]
    sensitivity = dal.RateTradeNodeSensitivities(
        trade=trade,
        market=market,
        component_key="discount",
    )

    assert priced.succeeded is False  # nosec B101
    assert "Deposit notional must be positive and finite" in priced.error  # nosec B101
    assert sensitivity.eligible is False  # nosec B101
    assert sensitivity.pv == 0.0  # nosec B101
    assert sensitivity.gradient == []  # nosec B101
    assert sensitivity.reason == "TRADE_VALIDATION_FAILED"  # nosec B101


@pytest.mark.parametrize("contract_rate", [0.0, -0.01])
def test_zero_and_negative_deposit_rates_keep_complete_raw_native_parameter_rows(contract_rate):
    trade, market = _deposit_inputs(contract_rate=contract_rate)

    sensitivity = dal.RateTradeNodeSensitivities(
        trade=trade,
        market=market,
        component_key="discount",
    )

    assert sensitivity.eligible is True  # nosec B101
    assert isinstance(sensitivity.gradient, list)  # nosec B101
    assert len(sensitivity.gradient) == 1  # nosec B101
    assert sensitivity.reason == ""  # nosec B101


def test_node_sensitivity_binding_remains_keyword_only_and_read_only():
    signature = dal.RateTradeNodeSensitivities.__doc__.splitlines()[0]
    assert signature == (  # nosec B101
        "RateTradeNodeSensitivities(*, trade: dal._dal.RateTradeDefinition_, "
        "market: dal._dal.RatePricingMarket_, component_key: str) -> dal._dal.RateTradeNodeSensitivityResult_"
    )
    trade, market = _deposit_inputs()
    with pytest.raises(TypeError):
        dal.RateTradeNodeSensitivities(trade, market, "discount")
    with pytest.raises(TypeError):
        dal.RateTradeNodeSensitivities(trade=trade, market=market, component="discount")
    sensitivity = dal.RateTradeNodeSensitivities(trade=trade, market=market, component_key="discount")
    with pytest.raises(AttributeError):
        sensitivity.eligible = False
    with pytest.raises(AttributeError):
        sensitivity.pv = 0.0
    with pytest.raises(AttributeError):
        sensitivity.gradient = []
    with pytest.raises(AttributeError):
        sensitivity.reason = "changed"


def _batch_inputs(*, notional=100.0):
    today = dal.Date_(2026, 1, 15)
    maturity = dal.Date_(2027, 1, 15)
    curve = dal.DiscountPWC_New("usd", "USD", [maturity], [0.04])
    index = dal.RateIndexConvention_New(
        dal.PeriodLength_New("3M"),
        dal.DayBasis_New("ACT_365F"),
        dal.CollateralType_OIS(),
    )
    terms = dal.DepositTradeTerms_(
        notional=notional,
        contract_rate=0.05,
        lend=True,
        index=index,
        discount_component_key="discount",
    )
    trade = dal.RateTradeDefinition_(
        instrument_id="deposit-1",
        instrument_type=dal.RateInstrumentType.DEPOSIT,
        trade_date=today,
        start_date=today,
        maturity_date=maturity,
        currency="USD",
        terms=terms,
    )
    market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(today, 10, 30),
        result_currency="USD",
        curve_components={"discount": curve},
        fixings=dal.MarketFixingSnapshot_New({}),
    )
    return trade, market


def test_batch_node_sensitivities_match_single_trade_calls_in_deterministic_order():
    trade, market = _batch_inputs()

    cells = dal.RateTradeNodeSensitivitiesBatch(trades=[trade], market=market, component_keys=["discount", "forecast"])
    single = dal.RateTradeNodeSensitivities(trade=trade, market=market, component_key="discount")

    assert len(cells) == 2  # nosec B101
    assert cells[0].instrument_id == "deposit-1"  # nosec B101
    assert cells[0].component_key == "discount"  # nosec B101
    assert cells[0].result.eligible is True  # nosec B101
    assert cells[0].result.pv == single.pv  # nosec B101
    assert list(cells[0].result.gradient) == list(single.gradient)  # nosec B101
    assert cells[1].component_key == "forecast"  # nosec B101
    assert cells[1].result.eligible is False  # nosec B101
    assert cells[1].result.reason == "TRADE_DOES_NOT_DEPEND_ON_COMPONENT"  # nosec B101


def test_batch_node_sensitivities_isolate_partial_failure():
    valid, market = _batch_inputs()
    invalid, _ = _batch_inputs(notional=float("nan"))

    cells = dal.RateTradeNodeSensitivitiesBatch(trades=[valid, invalid], market=market, component_keys=["discount"])

    assert len(cells) == 2  # nosec B101
    assert cells[0].result.eligible is True  # nosec B101
    assert cells[1].result.eligible is False  # nosec B101
    assert cells[1].result.reason == "TRADE_VALIDATION_FAILED"  # nosec B101


def test_batch_node_sensitivities_binding_remains_keyword_only_and_read_only():
    # Structure, not spelling: pybind11 renders std::vector parameters as List[...] on the pinned
    # 2.11.1 toolchain and collections.abc.Sequence[...] on newer versions -- both are the same
    # keyword-only surface, so the snapshot pins names, order, and the return type instead.
    signature = dal.RateTradeNodeSensitivitiesBatch.__doc__.splitlines()[0]
    assert signature.startswith("RateTradeNodeSensitivitiesBatch(*, ")  # nosec B101
    trades_at = signature.index("trades: ")
    market_at = signature.index("market: ")
    keys_at = signature.index("component_keys: ")
    assert trades_at < market_at < keys_at  # nosec B101
    assert "dal._dal.RateTradeDefinition_" in signature[trades_at:market_at]  # nosec B101
    assert "dal._dal.RatePricingMarket_" in signature[market_at:keys_at]  # nosec B101
    assert signature[keys_at:].startswith("component_keys: ")  # nosec B101
    assert signature.endswith(") -> list")  # nosec B101
    trade, market = _batch_inputs()
    with pytest.raises(TypeError):
        dal.RateTradeNodeSensitivitiesBatch([trade], market, ["discount"])
    with pytest.raises(TypeError):
        dal.RateTradeNodeSensitivitiesBatch(trades=[trade], market=market, keys=["discount"])
    cells = dal.RateTradeNodeSensitivitiesBatch(trades=[trade], market=market, component_keys=["discount"])
    with pytest.raises(AttributeError):
        cells[0].result = cells[0].result
    with pytest.raises(AttributeError):
        cells[0].result.eligible = False


def test_aggregate_portfolio_node_risk_groups_by_actual_pv_currency():
    trade, market = _batch_inputs()

    aggregate = dal.AggregateRatePortfolioNodeRisk(trades=[trade], market=market, component_keys=["discount"])

    assert aggregate.policy == "UnconvertedByActualPvCcy"  # nosec B101
    assert len(aggregate.components) == 1  # nosec B101
    component = aggregate.components[0]
    assert component.component_key == "discount"  # nosec B101
    assert component.node_count == 1  # nosec B101
    assert component.node_dates == (dal.Date_(2027, 1, 15),)  # nosec B101
    assert component.node_components == ("RIGHT_FORWARD",)  # nosec B101
    single = dal.RateTradeNodeSensitivities(trade=trade, market=market, component_key="discount")
    assert list(component.values) == list(single.gradient)  # nosec B101
    assert set(aggregate.pv_by_actual_pv_ccy) == {"USD"}  # nosec B101
    assert aggregate.pv_by_actual_pv_ccy["USD"] == pytest.approx(single.pv)  # nosec B101
    assert len(aggregate.meta) == 1  # nosec B101
    assert aggregate.meta[0].actual_pv_ccy == "USD"  # nosec B101
    assert aggregate.meta[0].eligible is True  # nosec B101
    assert aggregate.meta[0].reason == ""  # nosec B101


def test_aggregate_portfolio_node_risk_binding_remains_keyword_only_and_read_only():
    # Same structure-not-spelling policy as the batch snapshot (container rendering varies by
    # pybind11 version); names, order, and the return type are the contract.
    signature = dal.AggregateRatePortfolioNodeRisk.__doc__.splitlines()[0]
    assert signature.startswith("AggregateRatePortfolioNodeRisk(*, ")  # nosec B101
    trades_at = signature.index("trades: ")
    market_at = signature.index("market: ")
    keys_at = signature.index("component_keys: ")
    assert trades_at < market_at < keys_at  # nosec B101
    assert "dal._dal.RateTradeDefinition_" in signature[trades_at:market_at]  # nosec B101
    assert "dal._dal.RatePricingMarket_" in signature[market_at:keys_at]  # nosec B101
    assert signature[keys_at:].startswith("component_keys: ")  # nosec B101
    assert signature.endswith(") -> dal._dal.RatePortfolioNodeRisk_")  # nosec B101
    trade, market = _batch_inputs()
    with pytest.raises(TypeError):
        dal.AggregateRatePortfolioNodeRisk([trade], market, ["discount"])
    aggregate = dal.AggregateRatePortfolioNodeRisk(trades=[trade], market=market, component_keys=["discount"])
    with pytest.raises(AttributeError):
        aggregate.policy = "converted"
    with pytest.raises(AttributeError):
        aggregate.meta[0].eligible = False


@pytest.mark.parametrize("use_prepared", [False, True])
def test_rate_risk_batch_releases_gil_for_the_whole_native_execution(use_prepared):
    import sys
    import threading

    started = threading.Event()
    ready = threading.Event()
    stopped = threading.Event()
    heartbeat_count = [0]

    def heartbeat() -> None:
        ready.set()
        assert started.wait(timeout=5.0)  # nosec B101
        while not stopped.is_set():
            heartbeat_count[0] += 1

    trade, market = _batch_inputs()
    prepared = dal.PreparedRateTrades_New(trades=[trade]) if use_prepared else None
    previous_interval = sys.getswitchinterval()
    sys.setswitchinterval(1.0)
    try:
        thread = threading.Thread(target=heartbeat)
        thread.start()
        assert ready.wait(timeout=5.0)  # nosec B101
        dal._dal._RateRiskGilBarrier_EnableForTesting(75)
        started.set()
        if use_prepared:
            dal.PreparedRateTrades_Get_NodeSensitivities(
                prepared=prepared, market=market, component_keys=["discount"]
            )
        else:
            dal.RateTradeNodeSensitivitiesBatch(
                trades=[trade], market=market, component_keys=["discount"]
            )
        count_seen_on_return = heartbeat_count[0]
    finally:
        stopped.set()
        sys.setswitchinterval(previous_interval)
        thread.join(timeout=5.0)
    assert not thread.is_alive()  # nosec B101
    assert count_seen_on_return > 0  # nosec B101


def test_batch_partial_key_lists_stay_canonical_per_cell():
    """Key-list composition discrimination: existing-only, missing-only, mixed, and empty."""
    trade, market = _batch_inputs()

    only_existing = dal.RateTradeNodeSensitivitiesBatch(
        trades=[trade], market=market, component_keys=["discount"]
    )
    assert len(only_existing) == 1  # nosec B101
    assert only_existing[0].result.eligible is True  # nosec B101

    only_missing = dal.RateTradeNodeSensitivitiesBatch(trades=[trade], market=market, component_keys=["forecast"])
    assert len(only_missing) == 1  # nosec B101
    assert only_missing[0].result.eligible is False  # nosec B101
    assert only_missing[0].result.reason == "TRADE_DOES_NOT_DEPEND_ON_COMPONENT"  # nosec B101

    mixed = dal.RateTradeNodeSensitivitiesBatch(trades=[trade], market=market, component_keys=["forecast", "discount"])
    assert len(mixed) == 2  # nosec B101
    assert mixed[0].result.reason == "TRADE_DOES_NOT_DEPEND_ON_COMPONENT"  # nosec B101
    assert mixed[1].result.eligible is True  # nosec B101
    assert mixed[1].result.pv == only_existing[0].result.pv  # nosec B101

    empty = dal.RateTradeNodeSensitivitiesBatch(trades=[trade], market=market, component_keys=[])
    assert empty == []  # nosec B101
