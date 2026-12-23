#!/usr/bin/env python3
"""
006.xccy_calibration.py — Cross-currency basis calibration

Mirrors dal-cpp/examples/curves/xccy_curve_calibration/xccy_curve_calibration.cpp.

Demonstrates:
  - Building USD and EUR OIS discount curves
  - Creating cross-currency basis swaps at various maturities
  - Calibrating the cross-currency basis curve
  - Printing market vs model spreads
"""

import sys
import os

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

import dal as _dal
from float_format import format_float
from table_format import measure_median_ms, print_performance_table, print_table


def make_flat_curve(ccy, today, rate):
    """Build a flat discount curve."""
    knot_dates = [
        today.AddDays(365),
        today.AddDays(730),
        today.AddDays(1095),
        today.AddDays(1825),
        today.AddDays(3650),
        today.AddDays(7300),
        today.AddDays(10950),
    ]
    fwd_rates = [rate] * len(knot_dates)
    return _dal.DiscountPWLF_New(ccy, ccy, knot_dates, fwd_rates)


def make_xccy_block(ccy, today, rate):
    """Build a CurveBlock_ from a single discount curve."""
    curve = make_flat_curve(ccy, today, rate)
    return _dal.CurveBlock_New(curve)


def make_xccy_index():
    """Build a 12M float index convention for cross-currency swaps."""
    return _dal.RateIndexConvention_New(
        _dal.PeriodLength_("12M"),
        _dal.DayBasis_("ACT_365F"),
        _dal.CollateralType_OIS(),
        True)


def make_xccy_leg():
    """Build a 12M payment leg convention for cross-currency swaps."""
    return _dal.RateLegConvention_New(
        _dal.PeriodLength_("12M"),
        _dal.DayBasis_("ACT_365F"))


def main():
    _dal.EvaluationDate_Set(_dal.Date_(2024, 1, 15))
    today = _dal.Date_(2024, 1, 15)

    print("=" * 70)
    print("  Cross-currency basis calibration example")
    print("=" * 70)

    # ------------------------------------------------------------------
    # Build USD and EUR OIS curve blocks
    # ------------------------------------------------------------------
    usd_rate = 0.02   # 2% USD OIS
    eur_rate = 0.01   # 1% EUR OIS
    fx_spot = 1.10    # EURUSD = 1.10

    usd_block = make_xccy_block("USD", today, usd_rate)
    eur_block = make_xccy_block("EUR", today, eur_rate)

    print(f"\n  USD OIS rate: {format_float(usd_rate * 100)}%")
    print(f"  EUR OIS rate: {format_float(eur_rate * 100)}%")
    print(f"  FX spot (EURUSD): {format_float(fx_spot)}")

    # ------------------------------------------------------------------
    # Build cross-currency basis swap conventions
    # ------------------------------------------------------------------
    domestic_index = make_xccy_index()
    domestic_leg = make_xccy_leg()
    foreign_index = make_xccy_index()
    foreign_leg = make_xccy_leg()

    currencies = _dal.CurrencyPair_New("USD", "EUR")

    # ------------------------------------------------------------------
    # Create cross-currency swaps at selected maturities
    # Note: market-consistent spreads require Precompute(), which is not
    # exposed in the Python bindings. For this demonstration we calibrate
    # a single instrument at zero spread with 2 knots (square system).
    # ------------------------------------------------------------------
    maturities_months = [24]  # single 2Y instrument
    basis_rate = 0.0

    instruments = []
    for m in maturities_months:
        maturity = today.AddDays(m * 30)
        inst = _dal.CrossCurrencySwap_New(
            today, today, maturity,
            basis_rate,
            currencies,
            110.0, 100.0,  # domestic/foreign notional
            domestic_leg, domestic_index,
            foreign_leg, foreign_index)
        instruments.append(inst)

    print(f"\n  Instruments: {len(instruments)} cross-currency swap ({maturities_months[0]}M)")
    print(f"  Market basis spread: {format_float(basis_rate * 10000)} bp")

    # ------------------------------------------------------------------
    # Build calibration spec
    # ------------------------------------------------------------------
    knot_dates = [
        today.AddDays(365),   #  1Y
        today.AddDays(730),   #  2Y
    ]

    xccy_builder = _dal.CrossCurrencyCalibrationSpecBuilder_()
    xccy_builder.today_ = today
    xccy_builder.basisPair_ = currencies
    xccy_builder.fxSpot_ = fx_spot
    xccy_builder.domesticCurveBlock_ = usd_block
    xccy_builder.foreignCurveBlock_ = eur_block
    xccy_builder.instruments_ = instruments
    xccy_builder.knotDates_ = knot_dates
    xccy_builder.smoothingWeight_ = 1.0
    xccy_builder.tolerance_ = 1e-10
    xccy_builder.fitTolerance_ = 1e-6
    xccy_spec = xccy_builder.Build()

    # ------------------------------------------------------------------
    # Run cross-currency calibration
    # ------------------------------------------------------------------
    result, cal_ms = measure_median_ms(lambda: _dal.CalibrateXccyMarket(xccy_spec), warmup=1, rounds=5)
    diag = result.diagnostics_

    print_table(
        "Calibration residuals",
        ["Instrument", "Market (bp)", "Model (bp)", "Error (bp)"],
        [
            [
                f"XCCY Swap {m}M",
                f"{diag.marketRates_[i] * 10000:.4f}",
                f"{diag.modelRates_[i] * 10000:.4f}",
                format_float(diag.residuals_[i] * 10000, 6),
            ]
            for i, m in enumerate(maturities_months)
        ],
        alignments=["<", ">", ">", ">"],
        min_widths=[18, 12, 12, 18],
        banner=True,
    )
    print(f"FX spot: {format_float(fx_spot)}  |  max residual: {format_float(diag.maxAbsResidual_ * 10000, 6)} bp  |  "
          f"RMS: {format_float(diag.rmsResidual_ * 10000, 6)} bp")

    fxfwd = result.fxForwardCurve_
    print_table(
        "FX Forward Curve",
        ["Date", "Forward"],
        [[str(fxfwd.dates_[i]), f"{fxfwd.forwards_[i]:.6f}"] for i in range(len(fxfwd.dates_))],
        alignments=["<", ">"],
        min_widths=[14, 12],
    )
    print_performance_table(
        [("XCCY basis calibration", "Native C++", f"{len(instruments)} swap, {len(knot_dates)} knots", cal_ms, "median of 5")]
    )


if __name__ == "__main__":
    main()
