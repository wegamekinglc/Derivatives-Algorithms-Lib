"""Check single-curve coupon payments at the Python and native boundaries."""

from datetime import timedelta
import math
import os
from pathlib import Path
import subprocess
from types import SimpleNamespace

import pytest

from dal_comparisons import compare, infine, native_queries, scenarios, suite

NAMES = ("known_payment_pv", "term_coupon_pv", "term_coupon_delay_change")


def test_payment_inventory_is_opt_in_and_ordered():
    assert set(NAMES).isdisjoint(case["name"] for case in scenarios.cases())
    selected = scenarios.cases(True, list(reversed(NAMES)))
    assert [case["name"] for case in selected] == list(NAMES)
    assert all(case["size"] == 4 for case in selected)
    mixed = scenarios.cases(False, ["term_coupon_pv", "discount_queries"])
    assert [case["name"] for case in mixed] == ["discount_queries", "term_coupon_pv"]


def test_payment_only_summary_and_repeated_case_selection(tmp_path):
    args = compare.arguments([
        "--dal-package", str(tmp_path), "--output-dir", str(tmp_path / "results"),
        "--case", NAMES[0], "--case", NAMES[2], "--case", "discount_queries",
    ])
    assert native_queries.selected_cases(args) == args.case
    report = {"case": args.case, "smoke": False, "status": "passed", "rounds": []}
    for summary in (compare.summary(report), native_queries.summary(report)):
        assert "91-day" in summary
        assert "calibration" not in summary
        assert "PDE" not in summary
    report["case"].append("calibration_single_5")
    assert not scenarios.payment_profile(report)


@pytest.mark.parametrize("name", NAMES)
def test_native_and_python_use_identical_dates_and_results(name):
    case, = scenarios.cases(False, [name])
    shared = infine.fixtures(False, [name])
    native = native_queries.fixture(shared, name)
    assert native["workload"] == case
    assert native["queries"] == shared["cases"][0]["queries"]
    assert native["reference"] == scenarios.expected(case)
    assert len(native["reference"]) == 4096
    assert native["absolute_tolerance"] == 2e-12
    assert native["relative_tolerance"] == 1e-10
    assert len(native["queries"]) == 4096 * (1 if name == NAMES[0] else 3)
    assert set(native_queries.METHODS[name]) == set(native_queries.BACKENDS)


def test_payment_cashflows_and_delayed_settlement():
    fixed, term, delay = scenarios.cases(False, NAMES)
    dates = scenarios.payment_dates(term)
    starts, ends, payments = dates[::3], dates[1::3], dates[2::3]
    assert len(set(starts)) == len(starts) == 4096
    assert min(starts) > scenarios.TODAY
    assert max(payments) < scenarios.NODES[-1]
    assert payments == scenarios.payment_dates(fixed)
    assert dates == scenarios.payment_dates(delay)
    assert all(e - s == timedelta(days=91) for s, e in zip(starts, ends))
    assert all(p - e == timedelta(days=2) for p, e in zip(payments, ends))
    original, projected, change = map(scenarios.expected, (fixed, term, delay))
    for i in (0, 1, 4095):
        d0, d1, dp = map(scenarios.discount, dates[3 * i:3 * i + 3])
        assert original[i] == pytest.approx(91 * dp, abs=2e-12)
        assert projected[i] == pytest.approx((d0 / d1 - 1) * dp, abs=2e-12)
        assert change[i] < 0
        assert math.isclose(projected[i] - change[i], d0 - d1, abs_tol=2e-12)


@pytest.mark.parametrize("backend", suite.BACKENDS)
def test_payment_adapters(backend):
    pytest.importorskip({"dal": "dal", "quantlib": "QuantLib", "rateslib": "rateslib"}[backend])
    for case in scenarios.cases(True, NAMES):
        work = suite.prepare(backend, case)
        values = work.run()
        work.validate(values)
        assert len(values) == 4


@pytest.mark.parametrize("name", ("discount_queries", *NAMES))
@pytest.mark.parametrize("backend", native_queries.BACKENDS)
def test_payment_native_workers(tmp_path, backend, name):
    key = "DAL_INFINE_BUILD" if backend == "infine" else "DAL_NATIVE_QUERY_WORKER"
    if not os.environ.get(key):
        pytest.skip(f"set {key} to run native integration tests")
    path = Path(os.environ[key])
    args = SimpleNamespace(native_worker=path, infine_build=path, timeout=60)
    shared = infine.fixtures(False, [name])
    payload = native_queries.fixture(shared, name)
    if backend == "infine":
        row = native_queries.invoke_infine(args, tmp_path, shared, name)
    else:
        row = native_queries.invoke_cpp(args, backend, tmp_path, payload, name)
    assert row["values"] == pytest.approx(payload["reference"], abs=2e-12, rel=1e-10)


def test_native_worker_rejects_incomplete_accrual(tmp_path):
    worker = os.environ.get("DAL_NATIVE_QUERY_WORKER")
    if not worker:
        pytest.skip("set DAL_NATIVE_QUERY_WORKER to run native integration tests")
    args = SimpleNamespace(native_worker=Path(worker), timeout=60)
    payload = native_queries.fixture(case_name="term_coupon_pv")
    payload["queries"].pop()
    with pytest.raises(subprocess.CalledProcessError):
        native_queries.invoke_cpp(args, "dal", tmp_path, payload, "term_coupon_pv")
    assert "Native query width changed" in (tmp_path / "worker.log").read_text()


@pytest.mark.parametrize("invalid_kind", [True, False])
def test_infine_rejects_invalid_payment_inputs(tmp_path, invalid_kind):
    build = os.environ.get("DAL_INFINE_BUILD")
    if not build:
        pytest.skip("set DAL_INFINE_BUILD to run native integration tests")
    args = SimpleNamespace(infine_build=Path(build), timeout=60)
    shared = infine.fixtures(False, ["term_coupon_pv"])
    case = shared["cases"][0]
    if invalid_kind:
        case["workload"]["kind"] = None
        message = "Invalid payment kind"
    else:
        case["queries"].pop()
        message = "Invalid payment schedule"
    with pytest.raises(subprocess.CalledProcessError):
        native_queries.invoke_infine(args, tmp_path, shared, "term_coupon_pv")
    assert message in (tmp_path / "infine-native.log").read_text()
