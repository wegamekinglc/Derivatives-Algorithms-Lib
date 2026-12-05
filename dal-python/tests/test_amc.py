"""Physical swaption and conditional cash-flow PV bindings."""

import math

import dal
import pytest


TODAY = dal.Date_(2026, 9, 28)
FIRST_EXERCISE = dal.Date_(2027, 9, 28)
SECOND_EXERCISE = dal.Date_(2028, 9, 28)
MATURITY = dal.Date_(2029, 9, 28)
RATE = 0.03


def gsr_model(anchor=TODAY):
    horizon = dal.Date_(2031, 9, 28)
    curve = dal.GSRCurveData_New(
        "curve", anchor, "USD", [anchor, horizon],
        [0.0, -RATE * (horizon - anchor) / 365.0], [], dal.DoubleMatrix_([]),
    )
    vol = dal.GSRVolData_New("vol", [anchor], [0.0], [anchor], [1.0])
    return dal.GSRModelData_New("gsr", curve, vol)


def discount(date, origin=TODAY):
    return math.exp(-RATE * (date - origin) / 365.0)


def test_two_row_swap_template_decodes_and_prices():
    product = dal.Product_New(
        ["STREAM Swap2Y", FIRST_EXERCISE],
        ["SWAP USD 2027-09-28 2029-09-28 PAYER 1 0.02", "EXERCISE INTO Swap2Y"],
    )
    description = dal.Product_Describe(product)
    assert description["schema"] == "dal.script-amc-product/1"
    assert description["streams"] == [{"name": "Swap2Y", "currency": "USD", "source_row": 1}]
    assert len(description["coupons"]) == 12
    assert any(
        coupon["amount_date"] < "2027-09-28" < coupon["payment_date"]
        for coupon in description["coupons"]
    )
    assert description["exercises"][0]["date"] == "2027-09-28"
    valuation = dal.ScriptValuationSettings_(evaluation_date=TODAY)
    result = dal.MonteCarlo_ValueWithSettings(product, gsr_model(), 64, valuation=valuation)
    assert result["PV"] > 0.0


def test_simulation_reports_conditional_pv_of_only_unpaid_cashflows():
    product = dal.Product_New(
        ["STREAM swap", FIRST_EXERCISE, SECOND_EXERCISE, SECOND_EXERCISE, MATURITY],
        ["USD", "EXERCISE INTO swap", "swap PAYS 0.05", "PV(swap)", "swap PAYS -0.02"],
    )
    valuation = dal.ScriptValuationSettings_(evaluation_date=TODAY)
    result = dal.ScriptSimulation_Explain(product, gsr_model(), 64, valuation=valuation)
    query, = result["cashflow_pv_queries"]
    expected = -0.02 * discount(MATURITY, SECOND_EXERCISE)
    assert query["date"] == "2028-09-28"
    assert query["stream"] == "swap"
    assert query["estimated_mean_at_date"] == pytest.approx(expected, abs=1e-12)
    assert query["realized_mean_at_date"] == pytest.approx(expected, abs=1e-12)
    assert query["rmse_at_date"] == pytest.approx(0.0, abs=1e-12)


def test_historical_election_preserves_selected_cashflow_risk_projection():
    anchor = FIRST_EXERCISE.AddDays(1)
    model = gsr_model(anchor)
    product = dal.Product_New(
        ["K", "STREAM swap", FIRST_EXERCISE, MATURITY],
        ["0.03", "USD", "EXERCISE INTO swap", "swap PAYS -K"],
    )
    with pytest.raises(RuntimeError, match="MissingAmcExerciseHistory"):
        dal.MonteCarlo_ValueWithSettings(
            product, model, 64, valuation=dal.ScriptValuationSettings_(evaluation_date=anchor)
        )

    valuation = dal.ScriptValuationSettings_(
        evaluation_date=anchor,
        amc_exercise_history_through=FIRST_EXERCISE,
        amc_exercised_stream="swap",
    )
    assert valuation.amc_exercised_stream == "swap"
    assert valuation.amc_exercise_history_through == FIRST_EXERCISE
    result = dal.MonteCarlo_ValueWithRisk(
        product, model, 64, valuation=valuation,
        simulation=dal.MonteCarloSettings_(enable_aad=True),
        request=dal.RiskRequest_(inputs=["constant:0"], report_factors=[0.25]),
    )
    df = discount(MATURITY, anchor)
    assert result.values == pytest.approx([-0.03 * df], abs=1e-12)
    assert result.legacy_values["d_K"] == pytest.approx(-df, abs=1e-12)
    assert result.input_axis[0].id == "constant:0"
    assert result.jacobian[0, 0] == pytest.approx(-df, abs=1e-12)
    assert result.reported_jacobian[0, 0] == pytest.approx(-0.25 * df, abs=1e-12)


@pytest.mark.parametrize("rho", [-1.0, 0.35, 1.0])
def test_named_two_factor_american_cashflow_uses_existing_price_and_risk_bindings(rho):
    horizon = dal.Date_(2031, 9, 28)
    curve = dal.GSRCurveData_New(
        "curve", TODAY, "USD", [TODAY, horizon],
        [0.0, -RATE * (horizon - TODAY) / 365.0], [], dal.DoubleMatrix_([]),
    )
    vol = dal.MultiFactorGSRVolData_New(
        "vol", ["level", "slope"], [TODAY], dal.DoubleMatrix_([[0.02], [0.013]]),
        [TODAY], dal.DoubleMatrix_([[1.0], [-0.4]]), dal.DoubleMatrix_([[1.0, rho], [rho, 1.0]]),
    )
    model = dal.MultiFactorGSRModelData_New("named rates", curve, vol)
    product = dal.Product_New(
        ["K", "STREAM Early", "STREAM Late", FIRST_EXERCISE, SECOND_EXERCISE, MATURITY, MATURITY],
        ["0.04", "USD", "USD", "EXERCISE INTO Early", "EXERCISE INTO Late", "Early PAYS K", "Late PAYS 0.02"],
    )
    valuation = dal.ScriptValuationSettings_(evaluation_date=TODAY)
    simulation = dal.MonteCarloSettings_(enable_aad=True)
    request = dal.RiskRequest_(inputs=["model:0"])
    pv = dal.MonteCarlo_ValueWithSettings(product, model, 1024, valuation=valuation)["PV"]
    assert pv == pytest.approx(0.04 * discount(MATURITY), abs=8e-5)
    diagnostic = dal.ScriptSimulation_Explain(product, model, 1024, valuation=valuation)
    early, late = diagnostic["exercise_events"]
    assert early["regression_features"] == ["GSR state level", "GSR state slope"]
    assert "continuation_effective_rank" not in late
    if abs(rho) == 1.0:
        assert early["continuation_effective_rank"] < early["num_coefficients"]
        with pytest.raises(RuntimeError, match="UnsupportedAmcSingularStepRisk"):
            dal.MonteCarlo_ValueWithRisk(product, model, 1024, valuation=valuation, simulation=simulation, request=request)
    else:
        result = dal.MonteCarlo_ValueWithRisk(product, model, 1024, valuation=valuation, simulation=simulation, request=request)
        assert result.input_axis[0].label == "logdf:OIS:2031-09-28"
        assert result.values == pytest.approx([pv], abs=1e-10)
        assert result.jacobian[0, 0] == pytest.approx(pv * (MATURITY - TODAY) / (horizon - TODAY), abs=1e-10)
