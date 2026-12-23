"""Frozen /2 observations, EXACT calibration and fixed-contract quote DV01."""

import gc

import dal
from float_format import format_float
from table_format import current_aad_engine, measure_median_ms, print_performance_table, print_table


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def contract(mode):
    today, start, end, pay = [dal.Date_(2024, 3, day) for day in (1, 5, 8, 12)]
    counts = ({"lookback_business_days": 1} if mode in ("Lookback", "ObservationShift")
              else {"lockout_business_days": 1} if mode == "Lockout" else {})
    trade = dal.CompoundedOisScriptSpec_(instrument_id=f"python-{mode}", direction="PayFixed", notional=100.0, coupon=0.02,
        currency="USD", collateral_currency="USD", collateral_type="OIS", discount_route="USD.OIS", projection_route="USD.SOFR",
        fixing_index="USD-SOFR", observation_basis="ACT_360", fixed_basis="ACT_365F", rule_id="dal.compounded-ois-cashflows/2",
        observation_convention=dal.CompoundedOisObservationConvention_(mode, **counts),
        calendar=dal.HolidayCenterData_(center="explicit", holidays=[dal.Date_(2024, 3, 4)], work_weekends=[dal.Date_(2024, 3, 9)]),
        fixed_leg=[dal.CompoundedOisFixedRow_(start=start, end=end, payment=pay, accrual=3 / 365)],
        coupons=[dal.CompoundedOisCouponRow_(coupon_id="coupon", start=start, end=end, payment=pay)])
    valuation = dal.ScriptValuationSettings_(evaluation_date=today, today_fixing="Model", fixings=dal.MarketFixingSnapshot_New({}))
    prepared = dal.CompoundedOis_Prepare(trade, valuation)
    instrument = dal.CompoundedOisScriptInstrument_New(prepared)
    geometry = dal.CurveInstrumentGeometry_(today=today, currency="USD", knot_dates=[today, dal.Date_(2024, 3, 21)],
        parameterization="LOG_DISCOUNT", calibrate_discount_curve=False, target_overnight_route="USD.SOFR")
    market = dal.CurveInstrumentMarket_(routes=[dal.CurveScriptRoute_(id="USD.OIS", use_target_curve=True),
        dal.CurveScriptRoute_(id="USD.SOFR", projection=True, overnight=True)])
    return instrument, prepared, geometry, market, valuation


def run(mode, perf):
    instrument, prepared, geometry, market, valuation = contract(mode)
    audit = dal.CompoundedOis_Get_ObservationSchedule(prepared)
    require(len(audit) == 4 and len(audit[0]) == 22, "Expected three observations in a 22-column prepared audit")
    print(f"\nObservation mode: {mode}")
    print_table(
        "Frozen schedule (zero-based rows, ACT/360 weights)",
        ["Row", "Actual start", "Rate start", "Weight", "Source key"],
        [
            [row.row, str(row.accrual_start), str(row.rate_start), format_float(row.compounding_accrual, 10), row.source_key]
            for row in prepared.observation_schedule
        ],
        alignments=[">", "<", "<", ">", "<"],
        min_widths=[4, 12, 12, 14, 28],
    )

    def fit(quote):
        observation = dal.CalibrationObservation_New("par", instrument, "ParRate",
            dal.CalibrationMarketQuote_New("q", quote, dal.CalibrationValueUnit_(kind="Rate")), 1e-10)
        spec = dal.CurveInstrumentCalibrationSpec_(geometry=geometry, market=market, valuation=valuation,
            compounded_ois=[prepared], observations=[observation])
        result = dal.Calibrate_CurveInstruments(spec, options=dal.CurveInstrumentCalibrationOptions_(jacobian_mode="AAD"))
        require(abs(result.raw_residuals[0]) <= 1e-12, "Calibration residual exceeds 1e-12")
        return spec, result

    def price(parameters):
        request = dal.CurveScriptEvaluationRequest_(geometry=geometry, market=market, valuation=valuation, parameters=parameters,
            compounded_ois=prepared, measure_ids=["Price"])
        result = dal.CurveScriptInstrument_Evaluate(instrument, request)
        require(len(dal.CurveScriptEvaluation_Get_Table(result, "observation_schedule")[0]) == 26,
                "Expected a 26-column evaluated observation audit")
        return result.values[0]

    (spec, calibrated), fit_ms = measure_median_ms(lambda: fit(0.025), warmup=1, rounds=3)
    results = []
    risk_ms = 0.0
    for pv_only in (False, True):
        accuracy = dal.ScriptCurveQuoteRiskAccuracy_(residual_absolute_limits=[1e-12], min_reciprocal_condition=1e-10,
            response_backward_error_limit=1e-12, pv_only=pv_only)
        snapshot = dal.ScriptCurveQuoteRiskSnapshot_New(calibrated, accuracy)
        require(snapshot.risk_available and snapshot.mapping_available != pv_only,
                "Quote-risk snapshot availability or mapping mode mismatch")
        if not pv_only:
            result, risk_ms = measure_median_ms(
                lambda: dal.CalibrationInstrument_ValueWithQuoteRisk(instrument, snapshot, spec),
                warmup=1,
                rounds=3,
            )
        else:
            result = dal.CalibrationInstrument_ValueWithQuoteRisk(instrument, snapshot, spec)
        require(result.available, "Quote-risk valuation is unavailable")
        results.append(result)
    require(results[0].raw_sensitivity == results[1].raw_sensitivity, "Full and PV-only raw sensitivities differ")
    reference = 0.0
    for step in (1e-4, 5e-5):
        _, up = fit(0.025 + step)
        _, down = fit(0.025 - step)
        reference = (price(up.parameters) - price(down.parameters)) / (2 * step)
        require(abs(results[0].raw_sensitivity[0] - reference) / 100 <= 1e-7 + 1e-5 * abs(reference / 100),
                "Quote sensitivity differs from complete recalibration FD")
    require(results[0].dv01 == [value * 1e-4 for value in results[0].raw_sensitivity],
            "Signed DV01 must equal raw sensitivity times 1e-4")
    print("EXACT calibration: q=0.025, fixed K=0.02, N=100 USD")
    print(f"Fitted ParRate={format_float(calibrated.model_measures[0], 10)}  "
          f"residual={format_float(calibrated.raw_residuals[0])}  theta={format_float(calibrated.parameters[0], 10)}")
    rejected = dal.CalibrationInstrument_ValueWithQuoteRisk(instrument, snapshot, spec,
        request=dal.ScriptCurveQuoteRiskRequest_(live_quote_payoff=True))
    require(not rejected.available, "Live-quote payoff must be rejected")
    require(rejected.diagnostics[0].code == "ScriptCurveQuoteRiskLiveQuoteUnsupported", "Unexpected live-quote rejection diagnostic")
    perf.append((f"{mode} calibration", current_aad_engine(), "1 OIS quote", fit_ms, "median of 3"))
    perf.append((f"{mode} quote risk", current_aad_engine(), "1 OIS quote", risk_ms, "median of 3"))
    return results[0], rejected, reference


def main():
    perf = []
    for mode in ("None", "Lookback", "ObservationShift", "Lockout"):
        result, rejected, reference = run(mode, perf)
        gc.collect()
        print_table(
            "Owning results after calibration inputs leave scope",
            ["PV (USD)", "Raw USD/decimal rate", "Signed DV01 USD/+1bp", "Recalibration FD"],
            [[
                format_float(result.pv, 10),
                format_float(result.raw_sensitivity[0], 10),
                format_float(result.dv01[0], 10),
                format_float(reference, 10),
            ]],
            alignments=[">", ">", ">", ">"],
            min_widths=[16, 20, 20, 20],
        )
        for diagnostic in rejected.diagnostics:
            print(f"{diagnostic.code} / {diagnostic.field} / {diagnostic.message}")
    print_performance_table(perf)


if __name__ == "__main__":
    main()
