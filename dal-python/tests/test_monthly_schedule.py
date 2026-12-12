"""Month-end IRS pricing against dated cash flows independent of DAL schedules."""

import math

import dal
import pytest


def _monthly_terms():
    today, start, end = dal.Date_(2025, 1, 15), dal.Date_(2025, 1, 30), dal.Date_(2025, 4, 30)
    monthly = dal.PeriodLength_New("1M")
    basis = dal.DayBasis_New("ACT_365F")
    leg = dal.RateLegConvention_New(monthly, basis)
    leg.payment_lag = 0
    leg.end_of_month = False
    leg.business_day_convention = leg.payment_convention = dal.BizDayConvention_.UNADJUSTED
    index = dal.RateIndexConvention_New(monthly, basis, dal.CollateralType_OIS(), True)
    index.fixing_lag = index.spot_lag = 0
    index.business_day_convention = dal.BizDayConvention_.UNADJUSTED
    return today, start, end, basis, leg, index


def _cashflows(zero_rate):
    # Day offsets for Jan 30, Feb 28, Mar 30 and Apr 30 from Jan 15.
    dates = (15, 44, 74, 105)
    discounts = [math.exp(-zero_rate * day / 365) for day in dates]
    annuity = math.fsum((b - a) * df / 365 for a, b, df in zip(dates, dates[1:], discounts[1:]))
    return discounts[0] - discounts[-1], annuity, discounts[-1]


def _monthly_irs(today, start, end, leg, index, notional, rate, **schedule):
    identity = dal.FixingIdentity_()
    identity.index_name = "USD-1M"
    identity.fixing_hour, identity.fixing_minute = 11, 0
    terms = dal.FixedFloatTradeTerms_(
        notional=notional, contract_rate=rate, pay_fixed=True,
        fixed_leg=leg, float_leg=leg, float_index=index, fixing_identity=identity,
        forecast_component_key="curve", discount_component_key="curve",
    )
    return dal.RateTradeDefinition_(
        instrument_id="monthly", instrument_type=dal.RateInstrumentType.IRS,
        trade_date=today, start_date=start, maturity_date=end, currency="USD",
        terms=dal.IrsTradeTerms_(value=terms, **schedule),
    )


def test_monthly_irs_recovers_roll_day_after_february():
    today, start, end, basis, leg, index = _monthly_terms()
    notional, rate = 100_000_000.0, 0.05
    trade = _monthly_irs(today, start, end, leg, index, notional, rate)
    prepared = dal.PreparedRateTrades_New(trades=[trade])
    for zero_rate in (0.0205, 0.0305):
        curve = dal.DiscountLogDF_New(
            "usd", "USD", [today, dal.Date_(2026, 1, 15)], [0.0, -zero_rate],
            day_count=basis, log_df_scheme=dal.LogDfScheme.LOG_LINEAR,
        )
        market = dal.RatePricingMarket_(
            valuation_time=dal.DateTime_(today, 9, 0), result_currency="USD",
            curve_components={"curve": curve}, fixings=dal.MarketFixingSnapshot_New({}),
        )

        floating, annuity, _ = _cashflows(zero_rate)
        expected = notional * (floating - rate * annuity)
        coupons = dal.ExplainIrsCashflows(trade=trade, market=market)
        assert isinstance(coupons, tuple) and len(coupons) == 6  # nosec B101
        ends = [dal.Date_(2025, 2, 28), dal.Date_(2025, 3, 30), end]
        assert [c.payment_date for c in coupons] == ends * 2  # nosec B101
        assert all(c.currency == "USD" and not c.is_stub for c in coupons)  # nosec B101
        assert all(c.leg == "FIXED" and c.amount < 0 and c.fixing_time is None for c in coupons[:3])  # nosec B101
        assert all(c.leg == "FLOAT" and c.amount > 0 and c.rate_source == "PROJECTED" for c in coupons[3:])  # nosec B101
        assert math.fsum(c.pv for c in coupons[:3]) == pytest.approx(-notional * rate * annuity, abs=1e-7)  # nosec B101
        assert math.fsum(c.pv for c in coupons[3:]) == pytest.approx(notional * floating, abs=1e-7)  # nosec B101
        with pytest.raises(AttributeError):
            coupons[0].amount = 0
        for row in (
            dal.PriceRateTrades(trades=[trade], market=market)[0],
            dal.PreparedRateTrades_Get_Prices(prepared=prepared, market=market)[0],
        ):
            assert row.succeeded, row.error  # nosec B101
            assert row.pv == pytest.approx(expected, abs=1e-6)  # nosec B101
            assert math.fsum(c.pv for c in coupons) == pytest.approx(row.pv, abs=1e-8)  # nosec B101


def test_irs_front_stub_and_missing_fixing_are_distinct_from_zero():
    today, start, _, _, leg, index = _monthly_terms()
    end = dal.Date_(2025, 4, 17)
    trade = _monthly_irs(today, start, end, leg, index, 100_000_000, 0.05, generation="Backward")
    curve = dal.DiscountPWC_New("usd", "USD", [end], [0.0205])
    for observed in (None, 0.0, -0.01):
        snapshot = {} if observed is None else {"USD-1M": {dal.DateTime_(start, 11): observed}}
        market = dal.RatePricingMarket_(
            valuation_time=dal.DateTime_(start, 12), result_currency="EUR",
            curve_components={"curve": curve}, fixings=dal.MarketFixingSnapshot_New(snapshot),
        )
        coupon = dal.ExplainIrsCashflows(trade, market)[3]
        assert coupon.is_stub and coupon.unadjusted_end == dal.Date_(2025, 2, 17)  # nosec B101
        assert coupon.period == 1 and coupon.index_name == "USD-1M" and coupon.currency == "USD"  # nosec B101
        assert coupon.fixing_time.date == start and coupon.fixing_time.fraction == pytest.approx(11 / 24)  # nosec B101
        assert coupon.rate == observed  # nosec B101
        if observed is None:
            assert coupon.rate_source == "MISSING_HISTORICAL_FIXING"  # nosec B101
            assert coupon.amount is None and coupon.pv is None  # nosec B101
        else:
            assert coupon.rate_source == "FIXING"  # nosec B101
            assert coupon.amount == pytest.approx(100_000_000 * observed * 18 / 365)  # nosec B101
            assert coupon.pv == pytest.approx(coupon.amount * coupon.discount_factor)  # nosec B101


def test_monthly_irs_par_quote_recovers_discount_factor_after_february():
    today, start, end, _, leg, index = _monthly_terms()
    floating, annuity, discount = _cashflows(0.0205)
    builder = dal.CurveCalibrationSpecBuilder_()
    builder.today_ = today
    builder.ccy_ = dal.String_("USD")
    builder.curveName_ = dal.String_("curve")
    builder.calibrateDiscountCurve_ = True
    builder.parameterization_ = dal.CurveParameterization.LOG_DISCOUNT
    builder.logDfScheme_ = dal.LogDfScheme.LOG_LINEAR
    builder.knotDates_ = [today, end]
    builder.instruments_ = [dal.Swap_New(today, start, end, floating / annuity, leg, index, leg)]
    builder.tolerance_ = 1e-11
    calibrated = dal.CalibrateSingleCurve(builder.Build(), dal.CurveJacobianMode.ANALYTIC)
    assert calibrated.curve_(today, end) == pytest.approx(discount, abs=1e-11)  # nosec B101
