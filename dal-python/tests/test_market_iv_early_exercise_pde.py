import copy
import math

import pytest

import dal


def request(*, max_work_units=100_000_000):
    today = dal.Date_(2026, 11, 16)
    maturity = today.AddDays(365)
    market = dal.MarketIvMarket_(today, 100., [dal.MarketIvTerm_(maturity, 100. * math.exp(.04), math.exp(-.05))])
    quote = dal.MarketIvQuote_(
        id="atm", expiry=maturity, strike=100. * math.exp(.04), option_type="CALL", quote_type="DECIMAL_IV", mid=.2
    )
    fit = dal.MarketIvFitResult_New(dal.MarketIvFitRequest_(market, [quote]))
    assert fit.is_success, fit.failure
    grid = dal.MarketIvDupireResult_New(fit.snapshot, dal.MarketIvDupireRequest_([80., 100., 120.], [1.]))
    assert grid.is_success, grid.failure
    contract = dal.EarlyExercisePdeContract_(today, maturity, 100., "PUT", "AMERICAN")
    settings = dal.EarlyExercisePdeSettings_(grid_points=101, ordinary_steps=80, max_work_units=max_work_units)
    return dal.MarketIvEarlyExercisePdeRequest_(contract, grid, settings=settings)


def test_market_grid_price_and_owning_diagnostics():
    data = request()
    market = dal.EarlyExercisePdeMarket_(100., .2, [dal.EarlyExercisePdeCarrySegment_(data.contract.maturity_date, .05, .01)])
    expected = dal.EarlyExercisePdeResult_New(dal.EarlyExercisePdeRequest_(data.contract, market, settings=data.settings))
    value = dal.MarketIvEarlyExercisePdeResult_New(data)
    del data
    assert value.price == pytest.approx(expected.price, abs=1e-10)
    assert value.method == "MarketIvAmericanThetaPenalty"
    assert value.coefficient_evaluations == value.planned_coefficient_evaluations == 7920
    assert value.extends_vol_to_time_zero
    assert value.extends_vol_below_grid
    assert value.extends_vol_above_grid
    released_grid = value.grid
    released_grid[0] = -1.
    assert value.grid[0] == 0.
    assert copy.deepcopy(value).request.grid.is_success


def test_failure_and_strict_coefficient_budget():
    data = request(max_work_units=0)
    failed = dal.MarketIvEarlyExercisePdeResult_New(data)
    assert failed.status == "WORK_LIMIT"
    assert failed.failure is not None
    with pytest.raises(RuntimeError, match="WORK_LIMIT"):
        _ = failed.price
    with pytest.raises((RuntimeError, TypeError)):
        dal.MarketIvEarlyExercisePdeRequest_(data.contract, data.grid, max_coefficient_evaluations=True)
    narrow = dal.MarketIvEarlyExercisePdeRequest_(data.contract, data.grid, settings=data.settings,
                                                max_coefficient_evaluations=7919)
    with pytest.raises(RuntimeError, match="max_coefficient_evaluations"):
        dal.MarketIvEarlyExercisePdeResult_New(narrow)


def test_quote_risk_owns_input_and_preserves_missing_sides():
    data = request()
    budget = dal.MarketIvEarlyExercisePdeQuoteRiskBudget_(
        max_refits=4, max_rollbacks=5, max_model_row_evaluations=20_000_000,
        max_grid_work_units=10_000_000, max_peak_numeric_bytes=100_000_000
    )
    args = data.contract, data.grid.snapshot, data.grid.request
    owning = dal.MarketIvEarlyExercisePdeQuoteRiskRequest_(*args, ["atm"], [.25], budget=budget, settings=data.settings)
    value = dal.MarketIvEarlyExercisePdeQuoteRiskResult_New(owning)
    assert value.base.pv == dal.MarketIvEarlyExercisePdeResult_New(data).price
    del data, owning
    assert value.status == "PARTIAL"
    bucket, = value.buckets
    assert (bucket.quote_index, bucket.id, bucket.input_unit) == (0, "atm", "decimal_iv")
    assert bucket.full_step.plus.pv > value.base.pv
    assert bucket.full_step.minus.failure_stage == "BUMP"
    assert bucket.full_step.minus.pv is None
    assert bucket.full_step.slope is None
    assert bucket.half_step.slope is not None
    assert value.execution.actual.refits == 3
    assert value.execution.actual.rollbacks == 4
    assert len(value.common_time_grid) == value.execution.common_steps + 1
    with pytest.raises(RuntimeError, match="InvalidMarketIvEarlyExercisePdeQuoteRiskRequest"):
        dal.MarketIvEarlyExercisePdeQuoteRiskRequest_(*args, ["unknown"], [.25], budget=budget)
    with pytest.raises(TypeError, match="steps"):
        dal.MarketIvEarlyExercisePdeQuoteRiskRequest_(*args, ["atm"], [True], budget=budget)
