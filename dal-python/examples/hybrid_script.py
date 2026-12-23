"""Price a named two-equity payoff with the deterministic-rate hybrid model."""

import math

import dal
from table_format import current_aad_engine, format_ms, measure_median_ms, print_performance_table, print_table


dal.EvaluationDate_Set(dal.Date_(2026, 9, 27))
correlation = dal.DoubleMatrix_([[1.0, 0.35], [0.35, 1.0]])
components = [
    dal.HybridBSEquityData_New("A", "EQ[A]", "USD", "FA", 100.0, 0.20, 0.0),
    dal.HybridBSEquityData_New("B", "EQ[B]", "USD", "FB", 120.0, 0.30, 0.0),
    dal.HybridDeterministicRateData_New("RATE", "USD", 0.0),
]
provider = dal.HybridConstantCorrelationData_New("joint", ["FA", "FB"], correlation)
model = dal.HybridModelData_New("two-equity", "USD", components, provider)
product = dal.Product_New([dal.Date_(2027, 9, 27)], ["pay PAYS FIX(EQ[A]) * FIX(EQ[B])"])
simulation = dal.MonteCarloSettings_(
    use_bb=True,
    enable_aad=True,
    compiled=True,
    second_order_inputs=["spot:EQ[A]", "spot:EQ[B]", "vol:EQ[A]"],
)
result, cross_ms = measure_median_ms(
    lambda: dal.MonteCarlo_ValueWithSettings(product, model, 16384, simulation=simulation), warmup=1, rounds=3
)
if abs(result["PV"] - 12000.0 * math.exp(0.35 * 0.20 * 0.30)) >= 50.0:
    raise ValueError("hybrid cross-moment price exceeded its Monte Carlo tolerance")

today = dal.Date_(2026, 9, 27)
middle = dal.Date_(2027, 3, 27)
maturity = dal.Date_(2027, 9, 27)
discount_curve = dal.DiscountLogDF_New("usd_discount", "USD", [today, middle, maturity], [0.0, -0.015, -0.06])
term_components = components.copy()
term_components[2] = dal.HybridLogDfRateDataFromCurve_New("RATE_CURVE", discount_curve, today, [today, middle, maturity])
term_model = dal.HybridModelData_New("two-equity-term-rate", "USD", term_components, provider)
term_product = dal.Product_New([maturity], ["pay PAYS FIX(EQ[A]) + 25"])
term_result, term_ms = measure_median_ms(
    lambda: dal.MonteCarlo_ValueWithSettings(term_product, term_model, 16384, simulation=simulation), warmup=1, rounds=3
)

exercise_dates = [dal.Date_(2027, 3, 27), dal.Date_(2027, 9, 27)]
exercise_events = [
    "a = FIX(EQ[A])\nb = FIX(EQ[B])\nEXERCISE MAX(a - b + 60, 0)",
    "EXERCISE MAX(b - a + 60, 0)",
]
one_state = dal.Product_New(
    exercise_dates, exercise_events,
    settings=dal.ScriptProductSettings_(regression_features=["VAR[a]"]),
)
bermudan = dal.Product_New(
    exercise_dates, exercise_events,
    settings=dal.ScriptProductSettings_(regression_features=["VAR[a]", "VAR[b]"]),
)
lsmc_aad_sim = dal.MonteCarloSettings_(
    use_bb=True, enable_aad=True, compiled=True,
    lsmc_training_paths=8192, lsmc_validation_paths=2048,
)
hard_simulation = dal.MonteCarloSettings_(
    use_bb=True, enable_aad=False, compiled=True,
    lsmc_training_paths=8192, lsmc_validation_paths=2048,
)
one_state_res, one_ms = measure_median_ms(
    lambda: dal.MonteCarlo_ValueWithSettings(one_state, model, 32768, simulation=hard_simulation), warmup=1, rounds=3
)
exercise, two_ms = measure_median_ms(
    lambda: dal.MonteCarlo_ValueWithSettings(bermudan, model, 32768, simulation=lsmc_aad_sim), warmup=1, rounds=3
)
time = (dal.Date_(2027, 3, 27) - dal.Date_(2026, 9, 27)) / 365.0
width = math.sqrt(0.20**2 + 0.30**2 - 2 * 0.35 * 0.20 * 0.30) * math.sqrt(time)
d1 = (math.log(120.0 / 100.0) + 0.5 * width**2) / width


def cdf(value):
    return 0.5 * math.erfc(-value / math.sqrt(2.0))


reference = 60.0 + 100.0 - 120.0 + 2.0 * (120.0 * cdf(d1) - 100.0 * cdf(d1 - width))
print_table(
    "Hybrid two-equity script valuation & AAD risk",
    ["Trade", "PV", "Key sensitivities", "Median (ms)"],
    [
        [
            "Cross-moment EQ[A]*EQ[B]",
            f"{result['PV']:.4f}",
            f"d_spot:EQ[A]={result['d_spot:EQ[A]']:.4f}, d_spot:EQ[B]={result['d_spot:EQ[B]']:.4f}, "
            f"gamma_A={result['d2_spot:EQ[A]']:.4f}, gamma_B={result['d2_spot:EQ[B]']:.4f}, volga_A={result['d2_vol:EQ[A]']:.4f}",
            format_ms(cross_ms),
        ],
        [
            "Term-rate EQ[A] + 25",
            f"{term_result['PV']:.4f}",
            f"d_logdf:USD:2={term_result['d_logdf:USD:2']:.4f}",
            format_ms(term_ms),
        ],
        [
            "Bermudan 1-state LSMC",
            f"{one_state_res['PV']:.4f}",
            f"reference={reference:.4f}",
            format_ms(one_ms),
        ],
        [
            "Bermudan 2-state LSMC AAD",
            f"{exercise['PV']:.4f}",
            f"d_spot:EQ[A]={exercise['d_spot:EQ[A]']:.4f}, d_spot:EQ[B]={exercise['d_spot:EQ[B]']:.4f}",
            format_ms(two_ms),
        ],
    ],
    alignments=["<", ">", "<", ">"],
    min_widths=[26, 12, 48, 12],
)
print_performance_table(
    [
        ("Cross-moment AAD + d2", current_aad_engine(), "16384 paths", cross_ms, "median of 3"),
        ("Term-rate AAD + d2", current_aad_engine(), "16384 paths", term_ms, "median of 3"),
        ("Bermudan 1-state primal", "Primal", "32768 paths", one_ms, "median of 3"),
        ("Bermudan 2-state LSMC AAD", current_aad_engine(), "32768 paths", two_ms, "median of 3"),
    ]
)
