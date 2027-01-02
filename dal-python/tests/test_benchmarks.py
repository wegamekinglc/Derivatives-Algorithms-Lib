"""Correctness and evidence contracts for the opt-in performance suite."""

import json
from pathlib import Path
import re

import pytest

from dal_benchmarks.harness import Case, Workload, measure, select_cases
from dal_benchmarks.cases import CPP_COVERAGE, build_cases


def test_measure_keeps_setup_and_validation_outside_timing():
    events = []

    def prepare():
        events.append("prepare")
        return Workload(
            lambda: events.append("run") or 7, lambda value: events.append("validate")
        )

    ticks = iter((10, 20, 30, 60))

    def clock():
        events.append("clock")
        return next(ticks)

    case = Case("example", "rng_perf", {"paths": 10}, prepare)
    result = measure(case, samples=2, warmups=1, clock=clock)
    assert result["samples_ns"] == [10, 30]
    assert result["min_ns"] == 10
    assert result["median_ns"] == 20
    assert events == [
        "prepare",
        "run",
        "validate",
        "run",
        "validate",
        "clock",
        "run",
        "clock",
        "validate",
        "clock",
        "run",
        "clock",
        "validate",
    ]


def test_invalid_results_cannot_be_reported_as_timings():
    def reject(value):
        raise ValueError("incorrect output")

    case = Case("bad", "rng_perf", {}, lambda: Workload(lambda: 0, reject))
    with pytest.raises(ValueError, match="incorrect output"):
        measure(case, samples=1, warmups=0)


@pytest.mark.parametrize(
    "prefix,names",
    [
        (
            "market_iv_local_vol.",
            {
                "execution_fixings_0",
                "execution_fixings_1",
                "execution_fixings_365",
                "fixing_input_365",
                "carry_output_3_rows",
                "carry_output_258_rows",
            },
        ),
        (
            "compounded_ois.audit.",
            {
                "None_D30.prepared_22",
                "None_D30.evaluated_26",
                "Lockout_D1825.prepared_22",
                "Lockout_D1825.evaluated_26",
            },
        ),
    ],
)
def test_focused_audit_cases_validate_detached_native_results(prefix, names):
    cases = [case for case in build_cases() if case.name.startswith(prefix)]
    assert {case.name.removeprefix(prefix) for case in cases} == names
    for case in cases:
        work = case.prepare()
        first = work.run()
        work.validate(first)
        if isinstance(first, (list, dict)):
            first.clear()
        work.validate(work.run())


def test_invalid_measured_sample_cannot_follow_a_passing_preflight():
    outputs = iter([7, 0])

    def validate(value):
        if value != 7:
            raise ValueError("measured output changed")

    case = Case(
        "bad_sample", "rng_perf", {}, lambda: Workload(lambda: next(outputs), validate)
    )
    with pytest.raises(ValueError, match="measured output changed"):
        measure(case, samples=1, warmups=0)


def test_script_frontend_runs_inside_timing(monkeypatch):
    import dal
    from dal_benchmarks.simulation import prepare_script

    events = []
    original = dal.Product_DebugJson

    def dump(product):
        events.append("parse")
        return original(product)

    def clock():
        events.append("clock")
        return len(events)

    monkeypatch.setattr(dal, "Product_DebugJson", dump)
    case = Case("frontend", "script_perf", {}, prepare_script)
    measure(case, samples=1, warmups=0, clock=clock)
    assert events[-3:] == ["clock", "parse", "clock"]


def test_exact_case_selection_rejects_unavailable_and_duplicate_cases():
    cases = [Case(name, "rng_perf", {}, lambda: None) for name in ("rng", "rng.normal")]
    assert select_cases(cases, [], "", ["rng"]) == [cases[0]]
    for names in (["rng", "rng"], ["rng", "missing"], ["rng.n"]):
        with pytest.raises(ValueError):
            select_cases(cases, [], "", names)
    with pytest.raises(ValueError):
        select_cases(cases, [], "normal", ["rng"])


def test_selection_rejects_empty_or_unknown_groups():
    case = Case("rng.normal", "rng_perf", {}, lambda: None)
    assert select_cases([case], ["rng_perf"], "normal") == [case]
    with pytest.raises(ValueError, match="Unknown"):
        select_cases([case], ["typo"], "")
    with pytest.raises(ValueError, match="No benchmark"):
        select_cases([case], [], "missing")


def test_cpp_target_inventory_has_no_unexplained_gaps():
    root = Path(__file__).resolve().parents[2]
    cmake = (root / "dal-cpp/benchmarks/CMakeLists.txt").read_text()
    targets = set(re.findall(r"\b\w+_perf\b", cmake))
    assert set(CPP_COVERAGE) == targets
    cases = build_cases(smoke=True)
    assert len({case.name for case in cases}) == len(cases)
    covered = {case.cpp_target for case in cases}
    assert covered == {
        name for name, entry in CPP_COVERAGE.items() if entry["status"] == "partial"
    }
    assert all(entry["detail"] for entry in CPP_COVERAGE.values())
    json.dumps([case.description() for case in cases], allow_nan=False)


def test_xva_retention_changes_only_the_requested_buffers(monkeypatch):
    import numpy as np

    cases = {case.name: case for case in build_cases() if case.cpp_target == "xva_perf"}
    assert set(cases) == {"xva.gsr.none", "xva.gsr.full_trade_cube"}
    streaming = cases["xva.gsr.none"].prepare()
    retained = cases["xva.gsr.full_trade_cube"].prepare()
    result = retained.run()
    retained.validate(result)
    with pytest.raises(ValueError, match="retention"):
        streaming.validate(result)
    with pytest.raises(ValueError, match="retention"):
        retained.validate(streaming.run())
    for key in ("total_cva", "total_dva"):
        with pytest.raises(ValueError, match=key):
            retained.validate(dict(result, **{key: result[key] + 1.0}))
    with pytest.raises(ValueError, match="shape"):
        retained.validate(dict(result, retained_trade_cube=result["portfolio_ee"]))
    asarray = np.asarray
    monkeypatch.setattr(np, "asarray", lambda buffer: asarray(buffer).copy())
    with pytest.raises(ValueError, match="copied"):
        retained.validate(result)


@pytest.mark.parametrize("case", build_cases(smoke=True), ids=lambda case: case.name)
def test_smoke_workload_validates_through_python_api(case):
    # This verifies real native results without introducing timing thresholds in CI.
    result = measure(case, samples=1, warmups=0)
    assert result["min_ns"] > 0


def test_runner_retains_failures_and_restores_evaluation_date(tmp_path, monkeypatch):
    import dal
    from dal_benchmarks import runner

    original = dal.EvaluationDate_Get()

    def prepare():
        dal.EvaluationDate_Set(dal.Date_(2030, 1, 1))
        raise ValueError("invalid fixture")

    monkeypatch.setattr(
        runner, "build_cases", lambda smoke: [Case("bad", "rng_perf", {}, prepare)]
    )
    monkeypatch.setattr(runner, "environment", lambda: {})
    assert runner.main(["--smoke", "--output-dir", str(tmp_path)]) == 1
    report = json.loads((tmp_path / "results.json").read_text())
    assert report["status"] == "failed"
    assert "invalid fixture" in report["results"][0]["error"]
    assert "samples_ns" not in report["results"][0]
    assert dal.EvaluationDate_Get() == original


@pytest.mark.parametrize(
    "arguments",
    [
        ["--samples", "0"],
        ["--warmups", "-1"],
        ["--filter", "does-not-exist"],
        ["--group", "typo"],
    ],
)
def test_runner_rejects_invalid_requests(arguments):
    from dal_benchmarks.runner import main

    with pytest.raises(SystemExit) as caught:
        main(arguments)
    assert caught.value.code == 2


def test_report_round_trip_preserves_raw_samples_and_binary_provenance(tmp_path):
    from dal_benchmarks.runner import main

    assert (
        main(
            [
                "--smoke",
                "--filter",
                "sobol_uniform",
                "--samples",
                "2",
                "--output-dir",
                str(tmp_path),
            ]
        )
        == 0
    )
    report = json.loads((tmp_path / "results.json").read_text())
    assert report["status"] == "passed"
    assert len(report["results"]) == 1
    assert len(report["results"][0]["samples_ns"]) == 2
    assert report["results"][0]["workload"]["paths"] == 1024
    assert Path(report["environment"]["native_module"]).is_file()
    assert len(report["environment"]["native_sha256"]) == 64
    assert set(report["coverage"]) == set(CPP_COVERAGE)


def test_full_profile_preserves_native_path_and_portfolio_sizes():
    cases = {case.name: case.workload for case in build_cases()}
    assert cases["rng.sobol_normal_fast"]["paths"] == 100_000
    assert cases["mc.vanilla.double.tree"]["paths"] == 200_000
    assert cases["mc.barrier.aad.compiled"]["paths"] == 10_000
    assert cases["calibration.PWC.BUMPED.diagnostics"]["swaps"] == 23
    assert cases["nodes.batch"]["trades"] == 120
    assert cases["nodes.xccy"]["trades"] == 24
    for name in ("xva.gsr.none", "xva.gsr.full_trade_cube"):
        case = cases[name]
        assert (case["paths"], case["dates"], case["trades"]) == (1024, 4, 2)
        assert (case["chunk_size"], case["seed"]) == (256, 42)
    for width in (5, 10, 16):
        assert cases[f"quotes.generic.n{width}.t1000"]["trades"] == 1000
        assert cases[f"quotes.generic.n{width}.t1000"]["quotes"] == width


@pytest.mark.parametrize("width", [5, 16])
def test_generic_calibration_times_the_native_call_with_prebuilt_inputs(
    width, monkeypatch
):
    from dal_benchmarks import risk

    cases = [
        case for case in build_cases() if case.name == f"calibration.generic.n{width}"
    ]
    assert len(cases) == 1
    case = cases[0]
    assert case.cpp_target == "curve_calibration_perf"
    assert case.workload["quotes"] == width
    events = []
    native = risk.dal.CalibrateJointMultiCurveBundle

    def calibrate(*args, **kwargs):
        events.append("calibrate")
        return native(*args, **kwargs)

    monkeypatch.setattr(risk.dal, "CalibrateJointMultiCurveBundle", calibrate)
    work = case.prepare()
    assert events == []
    for _ in range(2):
        work.validate(work.run())
    assert events == ["calibrate", "calibrate"]
    ticks = iter((10, 20))

    def clock():
        events.append("clock")
        return next(ticks)

    result = measure(case, samples=1, warmups=0, clock=clock)
    assert result["samples_ns"] == [10]
    assert events[2:] == ["calibrate", "clock", "calibrate", "clock"]


def test_generic_calibration_rejects_failed_solve_before_reporting_samples(monkeypatch):
    from types import SimpleNamespace
    from dal_benchmarks import risk

    case = next(case for case in build_cases() if case.name == "calibration.generic.n5")
    monkeypatch.setattr(
        risk.dal,
        "CalibrateJointMultiCurveBundle",
        lambda *_: SimpleNamespace(converged=False),
    )
    with pytest.raises(ValueError, match="did not converge"):
        measure(case, samples=1, warmups=0)


def test_comparable_aad_risk_is_in_the_regression_inventory():
    cases = {case.name: case for case in build_cases()}
    for size in (32, 256):
        case = cases[f"nodes.aad_dv01.t{size}"]
        assert case.cpp_target == "rate_risk_perf"
        assert case.workload["trades"] == size
        assert case.workload["nodes"] == 21
        assert case.workload["method"] == "reverse AAD"


def test_comparison_gate_needs_no_third_party_packages(monkeypatch):
    import builtins

    original = builtins.__import__

    def without_third_parties(name, *args, **kwargs):
        if name.split(".")[0] in {"QuantLib", "rateslib"}:
            raise ImportError("third-party packages are not installed")
        return original(name, *args, **kwargs)

    monkeypatch.setattr(builtins, "__import__", without_third_parties)
    for case in build_cases(smoke=True):
        if case.name.startswith(("nodes.aad_dv01.", "comparison.")):
            work = case.prepare()
            work.validate(work.run())


def test_mc_and_calibration_comparisons_are_gated_without_removing_cases():
    inventory = build_cases()
    assert len(inventory) == 118
    assert len([c for c in inventory if c.name.startswith("comparison.")]) == 26
    cases = [c for c in inventory if c.name.startswith("mc.frozen_lsmc.second_order.")]
    assert {c.name.rsplit(".", 1)[-1] for c in cases} == {"put", "swaption"}
    assert all(c.workload["training_paths"] == c.workload["paths"] == 4096 for c in cases)


def test_suite_hashes_cover_shared_aad_implementation():
    from dal_benchmarks.runner import environment, sha256

    suite = Path(__file__).resolve().parents[1] / "benchmarks"
    hashes = environment()["suite_sha256"]
    for name in ("dal_adapter.py", "scenarios.py", "suite.py"):
        key = f"dal_comparisons/{name}"
        assert hashes[key] == sha256(suite / key)


def test_metadata_git_command_rejects_non_metadata_arguments(tmp_path, monkeypatch):
    from dal_benchmarks import runner

    def unexpected(*args, **kwargs):
        pytest.fail("unapproved Git operation reached subprocess")

    monkeypatch.setattr(runner.subprocess, "run", unexpected)
    with pytest.raises(ValueError, match="metadata"):
        runner.git_value(tmp_path, "config", "user.name", "changed")


def test_metadata_git_uses_resolved_tool_and_literal_arguments(tmp_path, monkeypatch):
    from dal_benchmarks import runner
    from types import SimpleNamespace

    executable = str(tmp_path / "tools/git")
    monkeypatch.setattr(runner.shutil, "which", lambda name: executable)
    calls = []

    def run(command, **kwargs):
        calls.append((command, kwargs))
        return SimpleNamespace(stdout="commit\n")

    monkeypatch.setattr(runner.subprocess, "run", run)
    root = tmp_path / "repo with spaces; literal"
    assert runner.git_value(root, "rev-parse", "HEAD") == "commit"
    command, options = calls[0]
    assert command == [executable, "-C", str(root), "rev-parse", "HEAD"]
    assert options["shell"] is False
    monkeypatch.setattr(runner.shutil, "which", lambda name: None)
    assert runner.git_value(root, "status", "--porcelain") is None
    assert len(calls) == 1
