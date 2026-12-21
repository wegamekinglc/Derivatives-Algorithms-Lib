"""Smoke tests: the numbered examples run end-to-end through their own guards."""

import os
from pathlib import Path
import subprocess
import sys

import dal
import pytest

EXAMPLES = Path(__file__).resolve().parents[1] / "examples"

# The examples are plain scripts, not package modules: the child interpreter
# needs the same dal package the test process imported (a build-tree package
# on CI, an installed one locally).
_PACKAGE_ROOT = str(Path(dal.__file__).resolve().parent.parent)


@pytest.mark.parametrize(
    "name,env,marker",
    [
        ("010.generic_joint_quote_risk.py", {}, "Quote key"),
        ("011.prepared_rate_pricing.py", {}, "dPV/dforward"),
        ("012.fix_settings.py", {}, "PV=260.0000"),
        ("hybrid_script.py", {}, "d_spot:EQ[B]="),
        (
            "013.exercise_bermudan.py",
            {"DAL_EXAMPLE_NPATHS": "4096"},
            "Early-exercise premium",
        ),
        ("014.gsr_swap_swaption.py", {}, "Static YieldCurve PV"),
        ("017.native_aad_risk.py", {"DAL_NUM_THREADS": "1"}, "Native AAD risk examples passed."),
        ("020.compounded_ois_quote_risk.py", {"DAL_NUM_THREADS": "1"}, "ScriptCurveQuoteRiskLiveQuoteUnsupported"),
        ("021.nanoql_multi_curve.py", {"DAL_NUM_THREADS": "1"}, "Calibration and pricing time:"),
        ("022.market_iv_local_vol.py", {"DAL_NUM_THREADS": "1"}, "Market-grid checks passed"),
        ("026.fixing_lifecycle.py", {}, "Settlement and risk checked"),
        ("027.engine_comparison.py", {}, "Exercise calendars checked"),
        ("028.portfolio_shocks.py", {}, "Ordered shifts checked"),
        ("029.term_delivery.py", {}, "Named coupon checked"),
        ("030.policy_risk.py", {"DAL_NUM_THREADS": "1"}, "Policy attribution checked"),
    ],
)
def test_example_runs_through_its_guards(name, env, marker):
    # Exit 0 means every guard assertion inside the example held.
    child_env = {**os.environ, **env}
    child_env["PYTHONPATH"] = _PACKAGE_ROOT + (
        os.pathsep + child_env["PYTHONPATH"] if child_env.get("PYTHONPATH") else ""
    )
    result = subprocess.run(
        [sys.executable, "-S", str(EXAMPLES / name)],
        capture_output=True,
        text=True,
        env=child_env,
        timeout=60,
    )
    assert result.returncode == 0, result.stderr
    assert marker in result.stdout


@pytest.mark.parametrize(
    "name,marker,paths",
    [
        ("014.gsr_swap_swaption.py", "Payer swaption", 65536),
        ("024.lsmc_second_order.py", "GSR Bermudan swaption (no path JIT)", 4096),
    ],
)
def test_first_order_comparison_reports_requested_engines_and_checks_risk(name, marker, paths):
    example = EXAMPLES / name
    result = subprocess.run(
        [sys.executable, str(EXAMPLES / "compare_aad.py"), str(example)],
        capture_output=True,
        text=True,
        env={**os.environ, "DAL_AAD_ENGINE": "JIT", "DAL_NUM_THREADS": "1", "PYTHONPATH": _PACKAGE_ROOT},
        timeout=60,
        check=True,
    )
    preferences = [line for line in result.stdout.splitlines() if line.startswith("AAD preference:")]
    assert preferences == ["AAD preference: AADET", "AAD preference: JIT"]
    assert "Requested engines only" in result.stdout
    assert "AADET (ms)" in result.stdout and "JIT (ms)" in result.stdout
    assert marker in result.stdout
    rows = [line.split() for line in result.stdout.splitlines() if str(paths) in line.split()]
    assert len(rows) == 2
    for row in rows:
        assert float(row[-3]) <= 1e-8
        assert float(row[-2]) > 0 and float(row[-1]) > 0


def test_comparison_rejects_external_scripts_and_interpreter_options(monkeypatch, tmp_path):
    monkeypatch.syspath_prepend(str(EXAMPLES))
    import compare_aad

    external = tmp_path / "001.european.py"
    external.write_text("raise RuntimeError('unexpected script execution')", encoding="utf-8")
    for args in ([str(external)], ["-c", "raise RuntimeError()"], ["-m", "sys"]):
        with pytest.raises(SystemExit, match="Unsupported comparison example"):
            compare_aad.main(args)


def test_comparison_checks_all_first_order_values(monkeypatch):
    monkeypatch.syspath_prepend(str(EXAMPLES))
    import compare_aad

    reference = {"PV": 5.0, "d_spot": 0.3, "d_vol": 59.0}
    assert compare_aad.check_values(reference, dict(reference, d_vol=59.0 + 5e-9)) == pytest.approx(5e-9)
    for change in ({"PV": 5.0 + 2e-9}, {"d_vol": 59.0 + 2e-8}, {"d_spot": float("nan")}, {"d2_spot": 0.0}):
        with pytest.raises(RuntimeError):
            compare_aad.check_values(reference, {**reference, **change})
    with pytest.raises(RuntimeError):
        compare_aad.check_values(reference, {"PV": 5.0, "d_spot": 0.3})


@pytest.mark.parametrize("optimized", [False, True])
@pytest.mark.parametrize("invalid_audit", [False, True])
def test_compounded_ois_example_checks_survive_optimization(optimized, invalid_audit):
    child_env = {**os.environ, "DAL_NUM_THREADS": "1", "PYTHONPATH": os.pathsep.join((_PACKAGE_ROOT, str(EXAMPLES)))}
    program = "import dal, runpy, sys\n"
    if invalid_audit:
        program += "dal.CompoundedOis_Get_ObservationSchedule = lambda prepared: []\n"
    program += "runpy.run_path(sys.argv[1], run_name='__main__')\n"
    flags = ["-O"] if optimized else []
    result = subprocess.run(
        [sys.executable, "-S", *flags, "-c", program, str(EXAMPLES / "020.compounded_ois_quote_risk.py")],
        capture_output=True,
        text=True,
        env=child_env,
        timeout=60,
    )
    if invalid_audit:
        assert result.returncode == 1
        assert "RuntimeError: Expected three observations in a 22-column prepared audit" in result.stderr
    else:
        assert result.returncode == 0, result.stderr
        for mode in ("None", "Lookback", "ObservationShift", "Lockout"):
            assert f"Observation mode: {mode}\n" in result.stdout
        assert "ScriptCurveQuoteRiskLiveQuoteUnsupported" in result.stdout
