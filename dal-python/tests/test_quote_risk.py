"""Public Python quote-risk contracts."""

import gc
import math

import dal
import pytest


def _single_quote_risk_inputs(*, compute_inverse=True):
    today = dal.Date_(2025, 6, 20)
    spot = today.AddDays(2)
    maturities = [spot.AddDays(years * 365) for years in (2, 5, 10)]
    fixed_leg = dal.RateLegConvention_New(dal.PeriodLength_New("6M"), dal.DayBasis_New("ACT_365F"))
    float_leg = dal.RateLegConvention_New(dal.PeriodLength_New("3M"), dal.DayBasis_New("ACT_360"))
    overnight_index = dal.RateIndexConvention_New(
        dal.PeriodLength_New("12M"), dal.DayBasis_New("ACT_360"), dal.CollateralType_OIS()
    )
    index = dal.RateIndexConvention_New(
        dal.PeriodLength_New("3M"), dal.DayBasis_New("ACT_365F"), dal.CollateralType_OIS()
    )
    builder = dal.CurveCalibrationSpecBuilder_()
    builder.today_ = today
    builder.ccy_ = dal.String_("USD")
    builder.curveName_ = dal.String_("python_quote_risk")
    builder.calibrateDiscountCurve_ = True
    builder.initialGuess_ = 0.04
    builder.instruments_ = [
        dal.OISSwap_New(today, spot, maturity, 0.04, fixed_leg, overnight_index, float_leg) for maturity in maturities
    ]
    builder.knotDates_ = maturities
    spec = builder.Build()
    options = dal.CurveCalibrationOptions_()
    options.compute_eff_jacobian_inverse = compute_inverse
    calibrated = dal.CalibrateSingleCurve(spec, options)
    fixings = dal.MarketFixingSnapshot_New({})
    market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(today, 9, 0),
        result_currency="USD",
        curve_components={"discount": calibrated.curve_},
        fixings=fixings,
    )
    config = dal.RateQuoteRiskProvenanceConfig_(
        calibration_id="python-calibration",
        component_key_by_parameter_block={"python_quote_risk": "discount"},
    )
    provenance = dal.BuildSingleCurveQuoteRiskProvenance(
        spec=spec,
        result=calibrated,
        options=options,
        bound_market=market,
        config=config,
    )
    terms = dal.DepositTradeTerms_(
        notional=1_000_000.0,
        contract_rate=0.022,
        lend=True,
        index=index,
        discount_component_key="discount",
    )
    trade = dal.RateTradeDefinition_(
        instrument_id="python-deposit",
        instrument_type=dal.RateInstrumentType.DEPOSIT,
        trade_date=today,
        start_date=today,
        maturity_date=maturities[0],
        currency="USD",
        terms=terms,
    )
    return spec, options, calibrated, fixings, market, config, provenance, trade


def _run_with_quote_risk_gil_heartbeat(operation, *, barrier=None):
    import sys
    import time
    import threading

    started = threading.Event()
    ready = threading.Event()
    stopped = threading.Event()
    heartbeat_count = [0]
    heartbeat_errors = []

    def heartbeat() -> None:
        # Failures inside the worker would otherwise surface only as a zero heartbeat
        # count on the main thread; capture and re-raise them where the test asserts.
        ready.set()
        try:
            assert started.wait(timeout=5.0)  # nosec B101
            while not stopped.is_set():
                heartbeat_count[0] += 1
                time.sleep(0)
        except BaseException as error:
            heartbeat_errors.append(error)

    previous_interval = sys.getswitchinterval()
    sys.setswitchinterval(1.0)
    try:
        # Non-daemon by design: `stopped` is always set in the finally below, so the
        # worker cannot outlive the test even when an assertion aborts the operation.
        thread = threading.Thread(target=heartbeat)
        thread.start()
        assert ready.wait(timeout=5.0)  # nosec B101
        enable_barrier = barrier or dal._dal._QuoteRiskGilBarrier_EnableForTesting
        enable_barrier(75)
        started.set()
        result = operation()
    finally:
        stopped.set()
        sys.setswitchinterval(previous_interval)
        thread.join(timeout=5.0)
    assert not thread.is_alive()  # nosec B101
    if heartbeat_errors:
        raise heartbeat_errors[0]
    assert heartbeat_count[0] > 0  # nosec B101
    return result


def _run_with_gil_mutation(operation, mutation, barrier):
    import sys
    import threading

    ready, started, mutated = threading.Event(), threading.Event(), threading.Event()
    errors = []

    def mutate():
        ready.set()
        try:
            assert started.wait(5.)
            mutation()
            mutated.set()
        except BaseException as error:
            errors.append(error)

    previous = sys.getswitchinterval()
    sys.setswitchinterval(1.)
    worker = threading.Thread(target=mutate)
    worker.start()
    try:
        assert ready.wait(5.)
        barrier(250)
        started.set()
        result = operation()
        assert mutated.is_set()
    finally:
        started.set()
        sys.setswitchinterval(previous)
        worker.join(5.)
    assert not worker.is_alive()
    if errors:
        raise errors[0]
    return result


@pytest.mark.parametrize("changed", ["options", "result_matrix"])
def test_single_provenance_snapshots_mutable_inputs(changed):
    spec, options, calibrated, _, market, config, baseline, _ = _single_quote_risk_inputs()

    def mutate():
        if changed == "options":
            options.compute_eff_jacobian_inverse = False
        else:
            calibrated.diagnostics_.eff_jacobian_inverse[0, 0] = 0.

    result = _run_with_gil_mutation(
        lambda: dal.BuildSingleCurveQuoteRiskProvenance(
            spec=spec, result=calibrated, options=options, bound_market=market, config=config,
        ), mutate, dal._dal._QuoteRiskGilBarrier_EnableForTesting,
    )
    assert result.available == baseline.available
    assert result.reason == baseline.reason
    assert result.effective_inverse.to_rows() == baseline.effective_inverse.to_rows()
    assert result.axis.fingerprint == baseline.axis.fingerprint
    assert result.state.fingerprint == baseline.state.fingerprint


def test_quote_risk_factories_and_aggregate_are_keyword_only():
    signatures = {
        "BuildSingleCurveQuoteRiskProvenance": ("spec", "result", "options", "bound_market", "config"),
        "BuildJointXccyQuoteRiskProvenance": ("spec", "result", "options", "bound_market", "config"),
        "BuildJointMultiCurveQuoteRiskProvenance": ("spec", "result", "options", "bound_market", "config"),
        "BuildStagedMultiCurveQuoteRiskProvenance": ("result", "bound_market", "config"),
        "BuildStagedXccyBasisQuoteRiskProvenance": ("spec", "result", "options", "bound_market", "config"),
        "AggregateRatePortfolioQuoteRisk": ("trades", "market", "provenances"),
    }

    for name, arguments in signatures.items():
        signature = getattr(dal, name).__doc__.splitlines()[0]
        assert signature.startswith(f"{name}(*, ")  # nosec B101
        positions = []
        for argument in arguments:
            assert f"{argument}: " in signature, f"{name} is missing argument {argument}"  # nosec B101
            positions.append(signature.index(f"{argument}: "))
        assert positions == sorted(positions)  # nosec B101

    assert not hasattr(dal, "BuildMultiCurveQuoteRiskProvenance")  # nosec B101

    with pytest.raises(TypeError):
        dal.RateQuoteRiskProvenanceConfig_("calibration", {"curve": "discount"})


def _staged_portfolio(*, shared_discount=False):
    today = dal.Date_(2024, 1, 15)
    tenor = dal.PeriodLength_New("6M")
    basis = dal.DayBasis_New("ACT_365F")
    leg = dal.RateLegConvention_New(tenor, basis)
    index = dal.RateIndexConvention_New(tenor, basis, dal.CollateralType_OIS(), True)
    disc_index = dal.RateIndexConvention_New(tenor, basis, dal.CollateralType_OIS())
    maturities = (dal.Date_(2026, 1, 15), dal.Date_(2024, 7, 15))
    builder = dal.CurveCalibrationSpecBuilder_()
    builder.today_, builder.ccy_ = today, dal.String_("EUR")
    builder.parameterization_ = dal.CurveParameterization.ZERO_RATE
    builder.knot_policy = dal.CurveKnotPolicy.INSTRUMENTS
    builder.curveName_, builder.initialGuess_, builder.tolerance_ = dal.String_("ESTR"), .02, 1e-13
    builder.instruments_ = [dal.Deposit_New(today, today, date, rate, disc_index)
                            for date, rate in zip(maturities, (.035, .021))]
    discount = builder.Build()
    builder.calibrateDiscountCurve_, builder.targetTenor_ = False, tenor
    builder.curveName_, builder.initialGuess_, builder.tolerance_ = dal.String_("Euribor6M"), .01, 5e-13
    builder.instruments_ = [dal.Swap_New(today, today, date, rate, leg, index, leg)
                            for date, rate in zip(maturities, (.042, .028))]
    stages = [discount, builder.Build()]
    quarterly = dal.PeriodLength_New("3M")
    quarterly_leg = dal.RateLegConvention_New(quarterly, basis)
    quarterly_index = dal.RateIndexConvention_New(quarterly, basis, dal.CollateralType_OIS(), True)
    if shared_discount:
        builder.targetTenor_ = quarterly
        builder.curveName_ = dal.String_("Euribor3M")
        builder.instruments_ = [dal.Swap_New(today, today, date, rate, quarterly_leg, quarterly_index, quarterly_leg)
                                for date, rate in zip(maturities, (.049, .035))]
        stages.append(builder.Build())
    spec = dal.MultiCurveCalibrationSpec_()
    spec.ccy_, spec.stages_ = builder.ccy_, stages

    trades = []
    for name, notional, rate, maturity in (
        ("payer", 1_000_000., .031, dal.Date_(2025, 8, 15)),
        ("receiver", 400_000., .048, dal.Date_(2025, 2, 15)),
    ):
        three_months = shared_discount and name == "receiver"
        forecast = "Euribor3M" if three_months else "Euribor6M"
        identity = dal.FixingIdentity_()
        identity.index_name, identity.fixing_hour, identity.fixing_minute = forecast, 11, 0
        terms = dal.FixedFloatTradeTerms_(notional=notional, contract_rate=rate, pay_fixed=name == "payer",
                                         fixed_leg=leg, float_leg=quarterly_leg if three_months else leg,
                                         float_index=quarterly_index if three_months else index, fixing_identity=identity,
                                         forecast_component_key=forecast, discount_component_key="ESTR")
        trades.append(dal.RateTradeDefinition_(instrument_id=name, instrument_type=dal.RateInstrumentType.IRS,
                                              trade_date=today, start_date=dal.Date_(2024, 2, 15), maturity_date=maturity,
                                              currency="EUR", terms=dal.IrsTradeTerms_(value=terms)))
    return spec, trades


def test_staged_portfolio_quote_risk_matches_the_four_eur_buckets():
    spec, trades = _staged_portfolio()
    fit = dal.CalibrateMultiCurveBundle(spec=spec, record_quote_risk=True)
    components = {"ESTR": next(iter(fit.discountCurves_.values())), "Euribor6M": next(iter(fit.forwardCurves_.values()))}
    market = dal.RatePricingMarket_(valuation_time=dal.DateTime_(dal.Date_(2024, 1, 15), 10, 0),
                                    result_currency="USD", curve_components=components)
    config = dal.RateQuoteRiskProvenanceConfig_(calibration_id="EUR-calibration",
                                               component_key_by_parameter_block={"stage:0": "ESTR", "stage:1": "Euribor6M"})
    source = dal.BuildStagedMultiCurveQuoteRiskProvenance(result=fit, bound_market=market, config=config)
    assert fit.risk_record.unavailable_reason == ""
    with pytest.raises(AttributeError):
        fit.risk_record = None
    with pytest.raises(AttributeError):
        fit.risk_record.unavailable_reason = "changed"
    with pytest.raises(TypeError):
        dal.CalibrateMultiCurveBundle(spec, True)
    del fit, spec
    risk = dal.AggregateRatePortfolioQuoteRisk(trades=trades, market=market, provenances=[source])
    assert risk.provenance_failures == ()
    assert tuple(row.eligible for row in risk.meta) == (True, True)
    expected = (-1.13929254, -.62725918, 109.06027558, -3.41379201)
    assert tuple(b.quote_key for b in risk.buckets) == ("stage:0:0", "stage:0:1", "stage:1:0", "stage:1:1")
    for bucket, dv01 in zip(risk.buckets, expected):
        assert bucket.actual_pv_ccy == "EUR"
        assert bucket.d_pv_d_decimal_quote == pytest.approx(dv01 * 1e4, abs=1e-4, rel=0)
        assert bucket.dv01 == pytest.approx(dv01, abs=1e-8, rel=0)
    stale = dal.RatePricingMarket_(valuation_time=dal.DateTime_(dal.Date_(2024, 1, 15), 10, 1),
                                   result_currency="USD", curve_components=components)
    rejected = dal.AggregateRatePortfolioQuoteRisk(trades=trades, market=stale, provenances=[source])
    assert rejected.buckets == ()
    failure, = rejected.provenance_failures
    assert (failure.calibration_id, failure.reason) == ("EUR-calibration", "QUOTE_RISK_CALIBRATION_STATE_MISMATCH")


def test_staged_unavailable_record_keeps_fit_and_reports_stage():
    spec, _ = _staged_portfolio()
    spec.stages_ = spec.stages_[:1]
    plain = dal.CalibrateMultiCurveBundle(spec)
    fitted = dal.CalibrateMultiCurveBundle(spec, record_quote_risk=True)
    assert plain.risk_record is None
    assert len(fitted.discountCurves_) == len(plain.discountCurves_) == 1
    assert fitted.risk_record.unavailable_stage == "bundle"
    assert "exactly two stages" in fitted.risk_record.unavailable_reason
    market = dal.RatePricingMarket_(valuation_time=dal.DateTime_(dal.Date_(2024, 1, 15), 10, 0), result_currency="USD",
                                    curve_components={"ESTR": next(iter(fitted.discountCurves_.values()))})
    config = dal.RateQuoteRiskProvenanceConfig_(calibration_id="incomplete", component_key_by_parameter_block={})
    for result, reason in ((plain, "bundle QUOTE_RISK_STAGED_RECORD_NOT_REQUESTED"),
                           (fitted, "bundle " + fitted.risk_record.unavailable_reason)):
        source = dal.BuildStagedMultiCurveQuoteRiskProvenance(result=result, bound_market=market, config=config)
        risk = dal.AggregateRatePortfolioQuoteRisk(trades=[], market=market, provenances=[source])
        assert source.available is False
        assert risk.buckets == ()
        assert risk.provenance_failures[0].reason == reason


def test_shared_discount_portfolio_quote_risk_is_explicit_and_matches_six_buckets():
    spec, trades = _staged_portfolio(shared_discount=True)
    mode = dal.StagedQuoteRiskMode.SHARED_OIS_DISCOUNT
    with pytest.raises(TypeError):
        dal.CalibrateMultiCurveBundle(spec, mode)
    with pytest.raises(TypeError):
        dal.CalibrateMultiCurveBundle(spec, record_quote_risk=True, quote_risk_mode=mode)
    legacy = dal.CalibrateMultiCurveBundle(spec, record_quote_risk=True)
    assert "exactly two stages" in legacy.risk_record.unavailable_reason
    fit = dal.CalibrateMultiCurveBundle(spec, quote_risk_mode=mode)
    assert not fit.risk_record.unavailable_reason
    components = {"ESTR": next(iter(fit.discountCurves_.values()))}
    forecast_names = {"SEMIANNUAL": "Euribor6M", "QUARTERLY": "Euribor3M"}
    components.update({forecast_names[str(tenor)]: curve for tenor, curve in fit.forwardCurves_.items()})
    market = dal.RatePricingMarket_(valuation_time=dal.DateTime_(dal.Date_(2024, 1, 15), 10, 0),
                                    result_currency="USD", curve_components=components)
    config = dal.RateQuoteRiskProvenanceConfig_(calibration_id="EUR-calibration", component_key_by_parameter_block={
        "stage:0": "ESTR", "stage:1": "Euribor6M", "stage:2": "Euribor3M",
    })
    source = dal.BuildStagedMultiCurveQuoteRiskProvenance(result=fit, bound_market=market, config=config)
    del fit, spec
    risk = dal.AggregateRatePortfolioQuoteRisk(trades=trades, market=market, provenances=[source])
    assert not risk.provenance_failures
    assert all(row.eligible for row in risk.meta)
    assert tuple(b.quote_key for b in risk.buckets) == tuple(f"stage:{stage}:{quote}" for stage in range(3) for quote in range(2))
    assert all(b.actual_pv_ccy == "EUR" for b in risk.buckets)
    expected = (-1.207708627986019, -.5400027385358659, 140.0525017071242, 4.99621740507568, -31.12121928897058, -8.440072407413636)
    assert tuple(b.dv01 for b in risk.buckets) == pytest.approx(expected, abs=1e-8, rel=0)


def test_single_curve_quote_risk_exposes_immutable_provenance_and_unit_bearing_results():
    _, _, _, _, market, config, provenance, trade = _single_quote_risk_inputs()

    assert config.calibration_id == "python-calibration"  # nosec B101
    assert config.component_key_by_parameter_block == {"python_quote_risk": "discount"}  # nosec B101
    assert provenance.kind == "SINGLE_CURVE"  # nosec B101
    assert provenance.available is True  # nosec B101
    assert provenance.reason == ""  # nosec B101
    assert provenance.axis.scheme == dal.RateQuoteRiskAxisFingerprintScheme()  # nosec B101
    assert provenance.state.scheme == "dal.quote-risk-state/3+jcs+sha256"  # nosec B101
    assert dal.RateQuoteRiskStateFingerprintScheme() == "dal.quote-risk-state/1+jcs+sha256"  # nosec B101
    assert provenance.axis.fingerprint.startswith("sha256:")  # nosec B101
    assert provenance.state.fingerprint.startswith("sha256:")  # nosec B101
    assert len(provenance.axis.parameter_ranges) == 1  # nosec B101
    assert len(provenance.axis.residual_ranges) == 1  # nosec B101
    assert all(quote.unit == "DECIMAL_QUOTE" for quote in provenance.axis.quotes)  # nosec B101

    aggregate = dal.AggregateRatePortfolioQuoteRisk(trades=[trade], market=market, provenances=[provenance])

    assert aggregate.policy == "UnconvertedByActualPvCcy"  # nosec B101
    assert set(aggregate.pv_by_actual_pv_ccy) == {"USD"}  # nosec B101
    assert aggregate.provenance_failures == ()  # nosec B101
    assert len(aggregate.meta) == 1  # nosec B101
    assert aggregate.meta[0].eligible is True  # nosec B101
    assert len(aggregate.buckets) == len(provenance.axis.quotes)  # nosec B101
    for bucket in aggregate.buckets:
        assert bucket.calibration_id == provenance.calibration_id  # nosec B101
        assert bucket.axis_fingerprint == provenance.axis.fingerprint  # nosec B101
        assert bucket.actual_pv_ccy == "USD"  # nosec B101
        assert math.isfinite(bucket.d_pv_d_decimal_quote)  # nosec B101
        assert bucket.dv01 == pytest.approx(bucket.d_pv_d_decimal_quote * 1.0e-4, abs=1.0e-12)  # nosec B101

    original_inverse = provenance.effective_inverse[0, 0]
    detached_inverse = provenance.effective_inverse
    detached_inverse[0, 0] = original_inverse + 1.0
    assert provenance.effective_inverse[0, 0] == original_inverse  # nosec B101
    with pytest.raises(AttributeError):
        config.calibration_id = "changed"
    with pytest.raises(AttributeError):
        provenance.available = False
    with pytest.raises(AttributeError):
        provenance.axis.fingerprint = "changed"
    with pytest.raises(AttributeError):
        aggregate.buckets[0].dv01 = 0.0


def test_single_curve_quote_risk_reports_inverse_unavailable_without_buckets():
    _, _, _, _, market, _, provenance, trade = _single_quote_risk_inputs(compute_inverse=False)

    assert provenance.available is False  # nosec B101
    assert provenance.reason == "QUOTE_RISK_INVERSE_NOT_REQUESTED"  # nosec B101
    assert provenance.effective_inverse.rows() == 0  # nosec B101
    result = dal.AggregateRatePortfolioQuoteRisk(trades=[trade], market=market, provenances=[provenance])
    assert result.buckets == ()  # nosec B101
    assert result.meta == ()  # nosec B101
    assert len(result.provenance_failures) == 1  # nosec B101
    assert result.provenance_failures[0].reason == "QUOTE_RISK_INVERSE_NOT_REQUESTED"  # nosec B101


def test_quote_risk_provenance_survives_intermediate_result_and_market_gc():
    _, _, calibrated, fixings, market, _, provenance, trade = _single_quote_risk_inputs()
    curve = calibrated.curve_
    fingerprint = provenance.state.fingerprint
    del calibrated
    del market
    gc.collect()

    replacement_market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(dal.Date_(2025, 6, 20), 9, 0),
        result_currency="USD",
        curve_components={"discount": curve},
        fixings=fixings,
    )
    result = dal.AggregateRatePortfolioQuoteRisk(trades=[trade], market=replacement_market, provenances=[provenance])
    assert provenance.state.fingerprint == fingerprint  # nosec B101
    assert len(result.buckets) == 3  # nosec B101


def test_quote_risk_aggregate_and_single_factory_release_gil_for_the_complete_native_operation():
    spec, options, calibrated, _, market, config, provenance, trade = _single_quote_risk_inputs()
    _run_with_quote_risk_gil_heartbeat(
        lambda: dal.AggregateRatePortfolioQuoteRisk(trades=[trade], market=market, provenances=[provenance])
    )
    _run_with_quote_risk_gil_heartbeat(
        lambda: dal.BuildSingleCurveQuoteRiskProvenance(
            spec=spec,
            result=calibrated,
            options=options,
            bound_market=market,
            config=config,
        )
    )


def test_joint_and_staged_xccy_factories_release_gil_and_expose_the_native_domain_shapes():
    from test_xccy_calibration import _make_xccy_spec, _today as staged_today
    from test_xccy_joint import _joint_spec, _today as joint_today

    joint_spec = _joint_spec()
    joint_options = dal.JointXccyCalibrationOptions_()
    joint_result = dal.CalibrateJointXccyMarket(joint_spec, joint_options)
    joint_curves = {
        "domestic:usd_ois": next(iter(joint_result.domestic_curve_block.discount_curves.values())),
        "foreign:eur_ois": next(iter(joint_result.foreign_curve_block.discount_curves.values())),
        "basis:usd_eur_basis": joint_result.basis_curve,
    }
    joint_bindings = {item.name: f"joint-component-{index}" for index, item in enumerate(joint_result.parameter_ranges)}
    joint_components = {joint_bindings[name]: curve for name, curve in joint_curves.items()}
    joint_fixings = joint_result.fixings
    joint_xccy_market = dal.CrossCurrencyMarket_New(
        domestic_block=joint_result.domestic_curve_block,
        foreign_block=joint_result.foreign_curve_block,
        fx_spot=1.10,
        valuation_time=dal.DateTime_(joint_today(), 0, 0),
        collateral_currency="USD",
        fixings=joint_fixings,
        basis_curve=joint_result.basis_curve,
    )
    joint_market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(joint_today(), 0, 0),
        result_currency="USD",
        curve_components=joint_components,
        xccy_market=joint_xccy_market,
        fixings=joint_fixings,
    )
    joint_provenance = _run_with_quote_risk_gil_heartbeat(
        lambda: dal.BuildJointXccyQuoteRiskProvenance(
            spec=joint_spec,
            result=joint_result,
            options=joint_options,
            bound_market=joint_market,
            config=dal.RateQuoteRiskProvenanceConfig_(
                calibration_id="python-joint-xccy",
                component_key_by_parameter_block=joint_bindings,
            ),
        )
    )

    assert joint_provenance.available is True  # nosec B101
    assert joint_provenance.kind == "JOINT_XCCY"  # nosec B101
    assert tuple(item.block_key for item in joint_provenance.axis.parameter_ranges) == tuple(  # nosec B101
        item.name for item in joint_result.parameter_ranges
    )
    assert tuple(item.block_key for item in joint_provenance.axis.residual_ranges) == tuple(  # nosec B101
        item.name for item in joint_result.residual_ranges
    )

    staged_spec, _ = _make_xccy_spec(dal.CurveSolveMode.EXACT, years=(2,))
    staged_options = dal.CrossCurrencyCalibrationOptions_()
    staged_result = dal.CalibrateXccyMarket(staged_spec, staged_options)
    staged_market = dal.RatePricingMarket_(
        valuation_time=dal.DateTime_(staged_today(), 0, 0),
        result_currency="USD",
        curve_components={"staged-basis": staged_result.basis_curve},
        xccy_market=staged_result.market,
    )
    staged_provenance = _run_with_quote_risk_gil_heartbeat(
        lambda: dal.BuildStagedXccyBasisQuoteRiskProvenance(
            spec=staged_spec,
            result=staged_result,
            options=staged_options,
            bound_market=staged_market,
            config=dal.RateQuoteRiskProvenanceConfig_(
                calibration_id="python-staged-xccy",
                component_key_by_parameter_block={"basis:xccy_basis_USD": "staged-basis"},
            ),
        )
    )

    assert staged_provenance.available is True  # nosec B101
    assert staged_provenance.kind == "STAGED_XCCY_BASIS"  # nosec B101
    assert len(staged_provenance.axis.parameter_ranges) == 1  # nosec B101
    assert len(staged_provenance.axis.residual_ranges) == 1  # nosec B101
    assert staged_provenance.component_key_by_parameter_block == {  # nosec B101
        "basis:xccy_basis_USD": "staged-basis"
    }

    for factory, spec, calibrated, options, market, config, baseline, matrix in (
        (dal.BuildJointXccyQuoteRiskProvenance, joint_spec, joint_result, joint_options, joint_market,
         dal.RateQuoteRiskProvenanceConfig_(calibration_id="python-joint-xccy",
                                          component_key_by_parameter_block=joint_bindings),
         joint_provenance, joint_result.eff_jacobian_inverse),
        (dal.BuildStagedXccyBasisQuoteRiskProvenance, staged_spec, staged_result, staged_options, staged_market,
         dal.RateQuoteRiskProvenanceConfig_(calibration_id="python-staged-xccy",
                                          component_key_by_parameter_block={"basis:xccy_basis_USD": "staged-basis"}),
         staged_provenance, staged_result.diagnostics.eff_jacobian_inverse),
    ):
        for changed in ("options", "result_matrix"):
            original = matrix[0, 0]

            def mutate():
                if changed == "options":
                    options.compute_eff_jacobian_inverse = False
                else:
                    matrix[0, 0] = 0.

            try:
                snapshot = _run_with_gil_mutation(
                    lambda: factory(spec=spec, result=calibrated, options=options, bound_market=market, config=config),
                    mutate, dal._dal._QuoteRiskGilBarrier_EnableForTesting,
                )
            finally:
                options.compute_eff_jacobian_inverse = True
                matrix[0, 0] = original
            assert snapshot.available == baseline.available  # nosec B101
            assert snapshot.reason == baseline.reason  # nosec B101
            assert snapshot.effective_inverse.to_rows() == baseline.effective_inverse.to_rows()  # nosec B101
