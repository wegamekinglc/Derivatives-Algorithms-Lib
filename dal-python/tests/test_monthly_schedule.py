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


def test_monthly_irs_recovers_roll_day_after_february():
    today, start, end, basis, leg, index = _monthly_terms()
    identity = dal.FixingIdentity_()
    identity.index_name = "USD-1M"
    identity.fixing_hour, identity.fixing_minute = 11, 0
    notional, rate = 100_000_000.0, 0.05
    terms = dal.FixedFloatTradeTerms_(
        notional=notional, contract_rate=rate, pay_fixed=True,
        fixed_leg=leg, float_leg=leg, float_index=index, fixing_identity=identity,
        forecast_component_key="curve", discount_component_key="curve",
    )
    trade = dal.RateTradeDefinition_(
        instrument_id="monthly", instrument_type=dal.RateInstrumentType.IRS,
        trade_date=today, start_date=start, maturity_date=end, currency="USD",
        terms=dal.IrsTradeTerms_(value=terms),
    )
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
        for row in (
            dal.PriceRateTrades(trades=[trade], market=market)[0],
            dal.PreparedRateTrades_Get_Prices(prepared=prepared, market=market)[0],
        ):
            assert row.succeeded, row.error  # nosec B101
            assert row.pv == pytest.approx(expected, abs=1e-6)  # nosec B101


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
