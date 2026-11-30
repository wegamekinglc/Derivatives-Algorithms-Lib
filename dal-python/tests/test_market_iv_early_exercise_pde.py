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
