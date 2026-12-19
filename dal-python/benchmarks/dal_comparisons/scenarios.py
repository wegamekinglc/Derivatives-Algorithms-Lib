"""Shared conventions and independent scalar cashflow oracle (decimal rates)."""

from bisect import bisect_left
from datetime import datetime, timedelta
import math

from . import (
    calibration_scenarios,
    exercise_scenarios,
    gsr_scenarios,
    infine,
    option_scenarios,
)
from .constants import DAY_COUNT, TODAY

NODES = [datetime(2025 + year, 1, 15) for year in range(22)]
TIMES = [(date - TODAY).days / 365 for date in NODES]
LOG_DFS = [-(0.02 + 0.0005 * i) * t for i, t in enumerate(TIMES)]
BUMP = 1e-4
NODE_BUMP = 1e-6
PAYMENT_CASES = {
    "known_payment_pv": "fixed",
    "term_coupon_pv": "term",
    "term_coupon_delay_change": "delay",
}
PAYMENT_NOTE = (
    "Payment cases time prebuilt curve queries, coupon arithmetic and output allocation. "
    "A fixed payment of 91 and a unit-notional 91-day forward coupon settle two days after accrual ends. "
    "The delay change is delayed PV less same-day PV."
)
RISK_METHODS = {
    "dal": "reverse AAD",
    "quantlib": "central finite difference",
    "rateslib": "forward AD (Dual)",
    "infine": "central finite difference",
}
PYTHON_CONVENTIONS = {
    "valuation_date": TODAY.isoformat(),
    "currency": "USD",
    "day_count": DAY_COUNT,
    "calendar": "none",
    "adjustment": "unadjusted",
    "fixed_and_float_frequency_months": 12,
    "payment_and_fixing_lag_days": 0,
    "payment_cases": {
        "schedule": "unadjusted 91-day accrual, payment two days after accrual end",
        "fixed": "known amount 91 per payment",
        "term": "unit notional, simple ACT/365F forward times accrual",
        "delay": "delayed term coupon PV less same-day settlement PV",
        "boundary": "prebuilt curve and dates, timed discount queries, payoff arithmetic and output lists",
    },
    "interpolation": "log-linear discount factors",
    "discount_and_forecast": "same curve",
    "risk": "(PV(zero + 1bp) - PV(zero - 1bp)) / 2",
    "risk_curve_construction": "excluded; both shifted curves prepared before timing",
    "node_risk": "dPV/dzero_i * 1bp; 21 non-anchor nodes; trade-major/node-date order",
    "node_risk_methods": {
        backend: method for backend, method in RISK_METHODS.items() if backend != "infine"
    },
    "node_risk_fd_step": NODE_BUMP,
    "node_risk_construction": "excluded; AD curve or 42 shifted curves prepared before timing",
    "cache_policy": "QuantLib swap NPV forced recalculation; unchanged floating coupons may stay cached; rateslib curve_caching=False",
    "pv_modes": {
        "pv": "historical public pricing; DAL rebuilds geometry; third-party instruments reused",
        "prepared_pv": "instruments/geometry prepared before timing; DAL recomputes rates; QuantLib and rateslib have no prepared API and rerun their pv path; QuantLib floating coupons may stay cached",
        "market_update_pv": "prepared instruments; +1bp then -1bp prebuilt curves; QuantLib relink and notifications timed; output: up vector then down vector",
        "cold_pv": "construct and destroy instruments from raw terms inside timing; curves/market prepared before timing",
    },
    "output": "one float per query/trade; node risk: 21 floats per trade, in node-date order",
    "node_dates": [date.isoformat() for date in NODES],
    "node_log_dfs": LOG_DFS,
    "monte_carlo": option_scenarios.PYTHON_CONVENTIONS,
    "early_exercise": exercise_scenarios.CONVENTIONS,
    "calibration": calibration_scenarios.CONVENTIONS,
    "gaussian_short_rate": gsr_scenarios.PYTHON_CONVENTIONS,
}
CONVENTIONS = dict(
    PYTHON_CONVENTIONS,
    node_risk_methods=RISK_METHODS,
    monte_carlo=option_scenarios.CONVENTIONS,
    gaussian_short_rate=gsr_scenarios.CONVENTIONS,
    infine=infine.CONVENTIONS,
)


def payment_profile(report):
    selected = set(report.get("case", ()))
    return bool(selected.intersection(PAYMENT_CASES)) and selected.issubset({"discount_queries", *PAYMENT_CASES})


def cases(smoke=False, case_names=None):
    inventory = default_cases(smoke)
    if not case_names:
        return inventory
    selected = set(case_names)
    inventory.extend(
        dict(name=name, operation="payment", kind=kind, size=4 if smoke else 4096)
        for name, kind in PAYMENT_CASES.items()
    )
    return [case for case in inventory if case["name"] in selected]


def default_cases(smoke):
    result = [{"name": "discount_queries", "operation": "discount", "size": 4096}]
    for operation in (
        "pv",
        "dv01",
        "node_dv01",
        "prepared_pv",
        "market_update_pv",
        "cold_pv",
    ):
        for size in (32, 256):
            result.append(
                {
                    "name": f"irs_{operation}_{size}",
                    "operation": operation,
                    "size": size,
                }
            )
    if smoke:
        result = [dict(case, size=4) for case in result]
    return (
        result
        + option_scenarios.cases(smoke)
        + calibration_scenarios.cases(smoke)
        + gsr_scenarios.cases(smoke)
    )


def unsupported_reason(backend, case):
    if backend == "infine":
        return infine.unsupported_reason(case)
    if backend == "rateslib" and case["operation"] in gsr_scenarios.SWAPTION_OPERATIONS:
        return "rateslib has no GSR short-rate swaption pricing engine"
    if backend == "rateslib" and case["operation"].startswith("mc_"):
        return "rateslib has no equity-option Monte Carlo engine"
    if (
        backend == "quantlib"
        and case["operation"] == "calibration"
        and case["kind"].endswith("joint")
    ):
        return (
            "QuantLib Python has no matching simultaneous multi-curve calibration API"
        )
    return None


def queries(size):
    # Distinct dates, including off-node dates, in a deterministic permuted order.
    return [TODAY + timedelta(days=1 + (i * 1777) % 7665) for i in range(size)]


def payment_dates(case):
    offsets = (93,) if case["kind"] == "fixed" else (0, 91, 93)
    return [
        TODAY + timedelta(days=1 + (i * 1777) % 7500 + offset)
        for i in range(case["size"])
        for offset in offsets
    ]


def payment_expected(case):
    dates = payment_dates(case)
    if case["kind"] == "fixed":
        return [91.0 * discount(pay) for pay in dates]
    result = []
    for start, end, pay in zip(dates[::3], dates[1::3], dates[2::3]):
        # Value at the accrual end by telescoping, then roll to the payment date.
        on_time = discount(start) - discount(end)
        delayed = on_time * discount(pay) / discount(end)
        result.append(delayed - on_time if case["kind"] == "delay" else delayed)
    return result


def trades(size):
    return [
        {
            "start": datetime(2026, 1, 15),
            "end": datetime(2028 + i % 18, 1, 15),
            "notional": 1_000_000 + 10_000 * i,
            "rate": 0.018 + 0.0001 * (i % 17),
            "sign": 1 if i % 2 == 0 else -1,
        }
        for i in range(size)
    ]


def node_dfs(shift=0.0):
    return [math.exp(log_df - shift * t) for log_df, t in zip(LOG_DFS, TIMES)]


def weights(date):
    t = (date - TODAY).days / 365
    right = max(1, bisect_left(TIMES, t))
    left = right - 1
    weight = (t - TIMES[left]) / (TIMES[right] - TIMES[left])
    return ((left, 1 - weight), (right, weight))


def discount(date, shift=0.0, log_dfs=LOG_DFS):
    t = (date - TODAY).days / 365
    log_df = sum(log_dfs[i] * weight for i, weight in weights(date))
    return math.exp(log_df - shift * t)


def cashflows(trade):
    previous = trade["start"]
    result = [(previous, 1.0), (trade["end"], -1.0)]
    for year in range(previous.year + 1, trade["end"].year + 1):
        date = datetime(year, previous.month, previous.day)
        result.append((date, -trade["rate"] * (date - previous).days / 365))
        previous = date
    return result


def pv(trade, shift=0.0, log_dfs=LOG_DFS):
    value = sum(
        amount * discount(date, shift, log_dfs) for date, amount in cashflows(trade)
    )
    return trade["sign"] * trade["notional"] * value


def node_dv01(trade):
    result = [0.0] * len(NODES)
    for date, amount in cashflows(trade):
        for i, weight in weights(date):
            result[i] += amount * discount(date) * weight
    scale = -trade["sign"] * trade["notional"] * BUMP
    return [scale * t * value for t, value in zip(TIMES[1:], result[1:])]


def method(backend, case):
    if backend == "infine":
        return infine.method(case)
    if case["operation"].startswith("gsr_"):
        return gsr_scenarios.method(backend, case)
    if case["operation"].startswith("mc_"):
        return option_scenarios.method(backend, case)
    if case["operation"] == "calibration":
        return calibration_scenarios.method(backend, case)
    if case["operation"] == "node_dv01":
        return RISK_METHODS[backend]
    if case["operation"] == "dv01":
        return "central finite difference"
    if case["operation"] == "prepared_pv" and backend != "dal":
        # The third-party prepared_pricing_runner is their pv runner: no prepared API
        return "passive (no prepared API)"
    return "passive"


def tolerance(case, backend=None):
    if case["operation"].startswith("gsr_"):
        return gsr_scenarios.tolerance(case, backend)
    if case["operation"].startswith("mc_"):
        return option_scenarios.tolerance(case)
    if case["operation"] == "calibration":
        return 2e-8
    return {"discount": 2e-12, "payment": 2e-12, "node_dv01": 2e-6}.get(case["operation"], 2e-7)


def expected(case):
    if case["operation"].startswith("gsr_"):
        return gsr_scenarios.expected(case)
    if case["operation"].startswith("mc_"):
        return option_scenarios.expected(case)
    if case["operation"] == "calibration":
        return calibration_scenarios.expected(case)
    return rate_expected(case)


def rate_expected(case):
    if case["operation"] == "payment":
        return payment_expected(case)
    if case["operation"] == "discount":
        return [discount(date) for date in queries(case["size"])]
    if case["operation"] == "market_update_pv":
        return shifted_prices(case["size"])
    calculators = {
        "pv": lambda trade: [pv(trade)],
        "prepared_pv": lambda trade: [pv(trade)],
        "cold_pv": lambda trade: [pv(trade)],
        "dv01": lambda trade: [(pv(trade, BUMP) - pv(trade, -BUMP)) / 2],
        "node_dv01": node_dv01,
    }
    if case["operation"] not in calculators:
        raise ValueError(f"unknown comparison operation: {case['operation']}")
    calculate = calculators[case["operation"]]
    return [value for trade in trades(case["size"]) for value in calculate(trade)]


def shifted_prices(size):
    return [pv(trade, shift) for shift in (BUMP, -BUMP) for trade in trades(size)]


def validate(values, reference, *, abs_tol=2e-7):
    if len(values) != len(reference):
        raise ValueError("comparison output width mismatch")
    tolerances = (
        abs_tol if isinstance(abs_tol, (list, tuple)) else [abs_tol] * len(reference)
    )
    if len(tolerances) != len(reference):
        raise ValueError("comparison tolerance width mismatch")
    for i, (value, target, bound) in enumerate(zip(values, reference, tolerances)):
        if not math.isfinite(value) or not math.isclose(
            value, target, rel_tol=1e-10, abs_tol=bound
        ):
            raise ValueError(
                f"comparison numerical mismatch at {i}: {value} != {target}"
            )
