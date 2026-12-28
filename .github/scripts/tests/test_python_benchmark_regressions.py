"""Fail-closed contracts for the Python-interface paired performance gate."""

import contextlib
import copy
import hashlib
import importlib.util
import io
import json
import os
import py_compile
import shutil
import subprocess
import sys
import sysconfig
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock


SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS))
SPEC = importlib.util.spec_from_file_location(
    "python_gate", SCRIPTS / "check_python_benchmark_regressions.py"
)
GATE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GATE)


def report(duration=100):
    return {
        "schema": "dal.python-benchmarks/1",
        "profile": "full",
        "status": "passed",
        "samples": 1,
        "warmups": 2,
        "environment": {
            "suite_sha256": {"cases.py": "suite"},
            "native_sha256": "binary",
            "python": "3.13",
            "thread_environment": {"DAL_NUM_THREADS": "4"},
        },
        "results": [
            {
                "name": "case",
                "cpp_target": "rng_perf",
                "workload": {"profile": "full", "paths": 100000},
                "status": "passed",
                "samples_ns": [duration],
                "min_ns": duration,
            }
        ],
    }


def aa_report(duration=100):
    result = report(duration)
    result["environment"]["dal_package_sha256"] = {"__init__.py": "initializer", "dal.py": "shim"}
    return result


class PythonBenchmarkRegressionTest(unittest.TestCase):
    def test_case_selection_is_exact_and_preserves_inventory_order(self):
        inventory = [{"name": name} for name in ("mc", "mc.aad", "risk")]
        self.assertEqual(GATE.select_inventory(inventory, []), inventory)
        self.assertEqual(
            GATE.select_inventory(inventory, ["risk", "mc"]),
            [inventory[0], inventory[2]],
        )
        for names in (["mc", "missing"], ["mc", "mc"], [""]):
            with self.subTest(names=names), self.assertRaises(ValueError):
                GATE.select_inventory(inventory, names)

    def test_scoped_report_never_claims_full_coverage(self):
        summary = GATE.gate_summary_lines(
            dict(status="passed", rounds=2, samples=10, threshold_percent=4,
                 selected_cases=["mc.aad"], comparisons=[])
        )
        self.assertNotIn("Every current case", "\n".join(summary))
        self.assertIn("mc.aad", "\n".join(summary))

    def run_aa(self, base, head, source_shas=("commit", "commit"), *, threshold=None):
        calls = []
        reports = {"base-build": iter(base), "head-build": iter(head)}

        def worker(suite, package, output, inventory=False, *, aa_diagnostic=False):
            self.assertTrue(aa_diagnostic)
            calls.append(output)
            if inventory:
                row = report()["results"][0]
                return [{key: row[key] for key in ("name", "cpp_target", "workload")}]
            return next(reports[package.parent.name])

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for side in ("base", "head"):
                (root / f"{side}-source/dal-python/benchmarks").mkdir(parents=True)
            argv = [
                "--base-root", str(root / "base-build"),
                "--head-root", str(root / "head-build"),
                "--base-source", str(root / "base-source"),
                "--head-source", str(root / "head-source"),
                "--output-dir", str(root / "results"),
                "--summary-file", str(root / "workflow-summary.md"),
                "--aa-diagnostic",
            ]
            if threshold is not None:
                argv.extend(["--threshold-percent", threshold])
            with (
                mock.patch.object(GATE, "build_configuration", return_value={}),
                mock.patch.object(GATE, "source_sha", side_effect=source_shas),
                mock.patch.object(GATE, "run_worker", side_effect=worker),
                contextlib.redirect_stdout(io.StringIO()) as stdout,
                contextlib.redirect_stderr(io.StringIO()),
            ):
                exit_code = GATE.main(argv)
            result = json.loads((root / "results/results.json").read_text())
            summary = (root / "results/summary.md").read_text()
            self.assertEqual((root / "workflow-summary.md").read_text(), summary)
        return exit_code, result, summary, stdout.getvalue(), len(calls)

    def test_aa_warns_when_base_is_slower_without_resampling(self):
        base = [aa_report(1_050_000)] * 20
        head = [aa_report(1_000_000)] * 20
        head[9] = aa_report(1_050_000)
        exit_code, result, summary, stdout, calls = self.run_aa(base, head)

        self.assertEqual(exit_code, 0)
        self.assertEqual(result["status"], "passed")
        self.assertEqual(result["failures"], [])
        self.assertEqual(calls, 42)  # two inventories plus 20 base/head pairs
        self.assertEqual(
            result["aa_warnings"],
            [
                {
                    "case": "case",
                    "slower_arm": "base",
                    "round_minima_ns": [[1_050_000, 1_000_000], [1_050_000, 1_000_000]],
                    "round_delta_percent": [5.0, 5.0],
                    "round_paired_exceedances": [9, 10],
                    "required_paired_exceedances": 9,
                }
            ],
        )
        self.assertIn(
            "| case | base | 1.050000, 1.050000 | 1.000000, 1.000000 | +5.00%, +5.00% | 9/10, 10/10 |",
            summary,
        )
        self.assertIn("::warning::Python A/A timing imbalance for case (base arm slower)", stdout)

    def test_aa_warns_when_head_is_slower(self):
        exit_code, result, summary, stdout, calls = self.run_aa(
            [aa_report(100)] * 20, [aa_report(105)] * 20
        )
        self.assertEqual(exit_code, 0)
        self.assertEqual(result["failures"], [])
        self.assertEqual(calls, 42)
        warning, = result["aa_warnings"]
        self.assertEqual(warning["slower_arm"], "head")
        self.assertEqual(warning["round_minima_ns"], [[100, 105], [100, 105]])
        self.assertIn("| case | head |", summary)
        self.assertIn("::warning::Python A/A timing imbalance for case (head arm slower)", stdout)

    def test_aa_requires_strict_threshold_and_nine_pairs_in_both_rounds(self):
        for label, slower in (
            ("at the threshold", [104] * 20),
            ("one round", [105] * 10 + [100] * 10),
            ("eight pairs in one round", [105] * 20),
        ):
            faster = [100] * 20
            if label == "eight pairs in one round":
                faster[8:10] = [105, 105]
            for base, head in ((faster, slower), (slower, faster)):
                with self.subTest(scenario=label, base=base, head=head):
                    exit_code, result, summary, stdout, _ = self.run_aa(
                        list(map(aa_report, base)), list(map(aa_report, head))
                    )
                    self.assertEqual(exit_code, 0)
                    self.assertEqual(result["aa_warnings"], [])
                    self.assertIn("Timing imbalance warnings: 0.", summary)
                    self.assertNotIn("::warning::", stdout)

    def test_aa_decimal_threshold_is_strict_in_both_directions(self):
        faster = [aa_report(1_311_000)] * 20
        for difference in (0, 1):
            slower = [aa_report(1_312_311 + difference)] * 20
            for base, head, slower_arm in (
                (faster, slower, "head"),
                (slower, faster, "base"),
            ):
                with self.subTest(difference=difference, slower_arm=slower_arm):
                    code, result, _, stdout, _ = self.run_aa(base, head, threshold="0.1")
                    self.assertEqual(code, 0)
                    self.assertEqual(result["threshold_percent"], 0.1)
                    self.assertEqual(result["failures"], [])
                    self.assertEqual(len(result["aa_warnings"]), difference)
                    self.assertEqual(stdout.count("::warning::"), difference)
                    if difference:
                        warning, = result["aa_warnings"]
                        self.assertEqual(warning["slower_arm"], slower_arm)
                        self.assertEqual(warning["round_paired_exceedances"], [10, 10])

    def test_aa_rejects_different_source_revisions_before_sampling(self):
        exit_code, result, _, _, calls = self.run_aa([], [], ("base", "head"))
        self.assertEqual(exit_code, 1)
        self.assertEqual(calls, 0)
        self.assertEqual(result["aa_warnings"], [])
        self.assertIn("same source revision", result["failures"][0])

    def test_aa_rejects_incomparable_or_incomplete_samples(self):
        for change, error in (
            (lambda row: row["environment"].update(native_sha256="different"), "byte-identical"),
            (lambda row: row["environment"]["suite_sha256"].update(other="different"), "incomparable suite_sha256"),
            (lambda row: row["results"][0]["workload"].update(paths=1), "workload differs"),
            (lambda row: row["results"][0]["samples_ns"].clear(), "incomplete samples"),
            (lambda row: row["results"][0].update(status="failed"), "failed case"),
        ):
            with self.subTest(error=error):
                head = aa_report(105)
                change(head)
                exit_code, result, summary, stdout, _ = self.run_aa(
                    [aa_report(100)] * 20, [head] * 20
                )
                self.assertEqual(exit_code, 1)
                self.assertEqual(result["status"], "failed")
                self.assertEqual(result["aa_warnings"], [])
                self.assertIn(error, result["failures"][0])
                self.assertIn(error, summary)
                self.assertNotIn("::warning::", stdout)

    def test_aa_rejects_a_missing_or_changed_package_identity_late_in_sampling(self):
        for changed, reason in (
            ({}, "missing DAL Python package sources"),
            ({"__init__.py": "initializer", "dal.py": "changed"}, "differs from base sample 1 in dal.py"),
        ):
            with self.subTest(reason=reason):
                base, head = [aa_report(100)] * 20, [aa_report(110)] * 20
                head[-1] = aa_report(110)
                head[-1]["environment"]["dal_package_sha256"] = changed
                code, result, summary, stdout, _ = self.run_aa(base, head)
                self.assertEqual((code, result["aa_warnings"]), (1, []))
                self.assertIn(reason, summary)
                self.assertNotIn("::warning::", stdout)

    @staticmethod
    def workload_script():
        workflow = (SCRIPTS.parent / "workflows/benchmarks.yml").read_text()
        step = workflow.split(
            "- name: Verify Python workloads on both native builds", 1
        )[1].split("      - name:", 1)[0]
        return textwrap.dedent(step.split("        run: |\n", 1)[1])

    @unittest.skipIf(sys.platform == "win32", "Linux workflow requires bash")
    def test_historical_suite_failure_is_retained_without_bypassing_required_workloads(self):
        script = self.workload_script()
        python_stub = """
python3() {
  local side=head
  [[ "$PWD" != "$GITHUB_WORKSPACE/benchmark-base/"* ]] || side=base
  local suite=full
  [[ "$3" != "$GITHUB_WORKSPACE/dal-python/tests/test_benchmarks.py" ]] || suite=shared
  printf '%s-%s\\n' "$side" "$suite"
  [[ "$side-$suite" != "$DAL_TEST_FAILURE" ]] || return 23
}
"""
        for failure in ("base-full", "base-shared", "head-full", "head-shared"):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory(
                prefix="dal historical baseline "
            ) as directory:
                root = Path(directory).resolve()
                for package in (
                    root / "benchmark-base/build/benchmark-base/dal-python",
                    root / "build/benchmark-head/dal-python",
                ):
                    package.mkdir(parents=True)
                result = subprocess.run(
                    ["bash", "-e", "-c", python_stub + script],
                    cwd=root,
                    env={**os.environ, "GITHUB_WORKSPACE": str(root), "DAL_TEST_FAILURE": failure},
                    capture_output=True,
                    text=True,
                    check=False,
                )
                expected = 0 if failure == "base-full" else 23
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                if failure == "base-full":
                    self.assertIn("head-shared", result.stdout)
                    evidence = root / "benchmark-results/python-baseline-tests"
                    self.assertEqual((evidence / "status.txt").read_text().strip(), "23")
                    self.assertIn("base-full", (evidence / "output.txt").read_text())

    @unittest.skipIf(sys.platform == "win32", "Linux workflow requires bash")
    def test_static_tls_reserve_is_limited_to_a_failing_baseline_and_paired_timings(self):
        python_stub = """
python3() {
  if [[ "$3" == "$GITHUB_WORKSPACE/benchmark-base/dal-python/tests" ]]; then
    echo "E   ImportError: $PWD/dal/$MODULE: cannot allocate memory in static TLS block"
    return 4
  fi
  echo "workload=${GLIBC_TUNABLES:-default}"
}
"""
        native = "_dal.cpython-313-x86_64-linux-gnu.so"
        reserve = "glibc.rtld.optional_static_tls=8192"
        for module in (native, "other.so"):
            with self.subTest(module=module), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                base = root / "benchmark-base/build/benchmark-base/dal-python/dal"
                base.mkdir(parents=True)
                (base / native).touch()
                (root / "build/benchmark-head/dal-python").mkdir(parents=True)
                output = root / "output"
                output.touch()
                result = subprocess.run(
                    ["bash", "-e", "-c", python_stub + self.workload_script()],
                    cwd=root,
                    env={**os.environ, "GITHUB_WORKSPACE": str(root), "GITHUB_OUTPUT": str(output),
                         "MODULE": module, "GLIBC_TUNABLES": ""},
                    capture_output=True, text=True, check=True,
                )
                calls = [line for line in result.stdout.splitlines() if line.startswith("workload=")]
                expected = reserve if module == native else "default"
                self.assertEqual(calls, [f"workload={expected}", "workload=default", "workload=default"])
                self.assertEqual(output.read_text().strip(), f"timing_tunables={reserve}" if module == native else "")
                evidence = root / "benchmark-results/python-baseline-tests"
                self.assertEqual((evidence / "status.txt").read_text().strip(), "4")
                self.assertIn(module, (evidence / "output.txt").read_text())

    @unittest.skipIf(sys.platform == "win32", "Linux workflow requires bash")
    def test_workload_verification_matches_regressions_to_each_native_revision(self):
        script = self.workload_script()
        # Model a new regression that must fail on the old native library.
        python_stub = """
python3() {
  printf '%s|%s|%s\\n' "$PWD" "$PYTHONPATH" "$3"
  if [[ "$PWD" == "$GITHUB_WORKSPACE/benchmark-base/"* && "$3" == "$GITHUB_WORKSPACE/dal-python/tests" ]]; then
    return 17
  fi
}
"""
        with tempfile.TemporaryDirectory(prefix="dal revisions ") as directory:
            root = Path(directory).resolve()
            base = root / "benchmark-base/build/benchmark-base/dal-python"
            head = root / "build/benchmark-head/dal-python"
            for package in (base, head):
                package.mkdir(parents=True)
            result = subprocess.run(
                ["bash", "-e", "-c", python_stub + script],
                cwd=root,
                env={**os.environ, "GITHUB_WORKSPACE": str(root)},
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            calls = [line.split("|") for line in result.stdout.splitlines() if "|" in line]
            shared = root / "dal-python/tests/test_benchmarks.py"
            expected = (
                (base, root / "benchmark-base/dal-python/tests"),
                (base, shared),
                (head, root / "dal-python/tests"),
                (head, shared),
            )
            self.assertEqual(
                calls,
                [
                    [str(package), str(package), str(tests)]
                    for package, tests in expected
                ],
            )

    def test_threshold_requires_two_independent_best_of_ten_failures(self):
        base = [report()] * 20
        head = [report(105)] * 20
        rows, failures = GATE.evaluate(base, head, 10, 2, 4)
        self.assertFalse(rows[0]["passed"])
        self.assertEqual(len(failures), 1)
        head[-1] = report(100)
        rows, failures = GATE.evaluate(base, head, 10, 2, 4)
        self.assertTrue(rows[0]["passed"])
        self.assertEqual(failures, [])

    def test_minimum_not_median_and_strict_threshold(self):
        base = [report()] * 20
        head = [report(100), report(150)] * 10
        self.assertEqual(GATE.evaluate(base, head, 10, 2, 4)[1], [])
        rows, failures = GATE.evaluate(base, [report(104)] * 20, 10, 2, 4)
        self.assertEqual(failures, [])
        self.assertEqual(rows[0]["round_delta_percent"], [4.0, 4.0])

    def test_decimal_threshold_applies_to_minima_and_pairs_independently(self):
        base = [report(1_311_000)] * 20
        head = [report(1_312_311)] + [report(1_312_312)] * 9
        rows, failures = GATE.evaluate(base, head * 2, 10, 2, 0.1)
        self.assertEqual(failures, [])
        self.assertFalse(rows[0]["unconfirmed"])
        self.assertEqual(rows[0]["round_paired_exceedances"], [9, 9])

        base = ([report(1_310_000)] + base[:9]) * 2
        head = ([report(1_312_000)] + [report(1_312_311)] * 9) * 2
        rows, failures = GATE.evaluate(base, head, 10, 2, 0.1)
        self.assertEqual(failures, [])
        self.assertTrue(rows[0]["unconfirmed"])
        self.assertEqual(rows[0]["round_paired_exceedances"], [1, 1])

    def test_fast_baseline_outlier_does_not_confirm_regression(self):
        base = [report(value) for value in ([90] + [100] * 9) * 2]
        head = [report(value) for value in ([95] + [100] * 9) * 2]
        rows, failures = GATE.evaluate(base, head, 10, 2, 4)
        self.assertEqual(failures, [])
        self.assertTrue(rows[0]["unconfirmed"])
        self.assertEqual(rows[0]["round_paired_exceedances"], [1, 1])

    def test_sustained_paired_regression_requires_nine_of_ten_per_round(self):
        base = [report(value) for value in ([100] * 9 + [110]) * 2]
        head = [report(value) for value in ([105] * 9 + [111]) * 2]
        rows, failures = GATE.evaluate(base, head, 10, 2, 4)
        self.assertEqual(len(failures), 1)
        self.assertEqual(rows[0]["round_paired_exceedances"], [9, 9])
        base[8] = report(110)
        head[8] = report(111)
        rows, failures = GATE.evaluate(base, head, 10, 2, 4)
        self.assertEqual(failures, [])
        self.assertTrue(rows[0]["unconfirmed"])

    def test_report_displays_unconfirmed_timing_signal(self):
        base = [report(value) for value in ([90] + [100] * 9) * 2]
        head = [report(value) for value in ([95] + [100] * 9) * 2]
        rows, failures = GATE.evaluate(base, head, 10, 2, 4)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            GATE.write_report(
                output,
                {
                    "status": "passed",
                    "rounds": 2,
                    "samples": 10,
                    "threshold_percent": 4,
                    "comparisons": rows,
                    "failures": failures,
                },
            )
            summary = (output / "summary.md").read_text()
            self.assertIn("Unconfirmed minimum-only signals: 1", summary)
            self.assertIn("1/10, 1/10 | unconfirmed", summary)

    def test_rejects_missing_processes_cases_and_mismatched_workloads(self):
        with self.assertRaisesRegex(ValueError, "process samples"):
            GATE.evaluate([report()] * 19, [report()] * 20, 10, 2, 4)
        for change in (
            lambda r: r["results"].clear(),
            lambda r: r["results"][0]["workload"].update(paths=1),
            lambda r: r["results"][0].update(name="renamed"),
            lambda r: r["environment"]["suite_sha256"].update(other="changed"),
        ):
            head = [report() for _ in range(20)]
            change(head[-1])
            with self.assertRaises(ValueError):
                GATE.evaluate([report()] * 20, head, 10, 2, 4)

    def test_rejects_smoke_failed_nonfinite_duplicate_and_partial_rows(self):
        changes = [
            lambda r: r.update(profile="smoke"),
            lambda r: r.update(status="running"),
            lambda r: r["results"][0].update(status="failed"),
            lambda r: r["results"][0].update(samples_ns=[float("nan")]),
            lambda r: r["results"][0].update(samples_ns=[0]),
            lambda r: r["results"][0].update(samples_ns=[True]),
            lambda r: r["results"].append(copy.deepcopy(r["results"][0])),
            lambda r: r["results"][0].update(samples_ns=[100, 100]),
            lambda r: r["results"][0].update(min_ns=50),
        ]
        for change in changes:
            invalid = report()
            change(invalid)
            with self.subTest(change=change), self.assertRaises(ValueError):
                GATE.validate_report(invalid)

    def test_rejects_native_binary_and_thread_drift_between_samples(self):
        for key, value in (
            ("native_sha256", "changed"),
            ("thread_environment", {"DAL_NUM_THREADS": "8"}),
        ):
            head = [report() for _ in range(20)]
            head[-1]["environment"][key] = value
            with self.assertRaises(ValueError):
                GATE.evaluate([report()] * 20, head, 10, 2, 4)

    def test_baseline_inventory_rejects_removed_case_but_allows_new_cases(self):
        base = [{"name": "old"}]
        self.assertEqual(
            GATE.removed_cases(base, [{"name": "old"}, {"name": "new"}]), []
        )
        self.assertEqual(GATE.removed_cases(base, [{"name": "new"}]), ["old"])

    def test_collect_interleaves_processes_and_uses_head_suite_for_both_sides(self):
        calls = []

        def run(suite, package, output, inventory=False):
            calls.append((suite, package, output))
            return report()

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with mock.patch.object(GATE, "run_worker", side_effect=run):
                collected = GATE.collect(
                    root / "suite",
                    {"base": root / "base", "head": root / "head"},
                    4,
                    root,
                )
        self.assertEqual(
            [call[1].name for call in calls],
            ["base", "head", "head", "base", "base", "head", "head", "base"],
        )
        self.assertTrue(all(call[0].name == "suite" for call in calls))
        self.assertEqual(len(collected["base"]), 4)

    def test_worker_timeout_and_nonzero_exit_fail_and_retain_logs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            failure = mock.Mock(
                returncode=1, stdout="partial output", stderr="bad native call"
            )
            with mock.patch.object(GATE.subprocess, "run", return_value=failure):
                with self.assertRaisesRegex(RuntimeError, "exited"):
                    GATE.run_worker(root, root, root / "failed")
            self.assertIn("bad native call", (root / "failed/worker.log").read_text())
            with mock.patch.object(
                GATE.subprocess,
                "run",
                side_effect=GATE.subprocess.TimeoutExpired("worker", 600),
            ):
                with self.assertRaisesRegex(RuntimeError, "timed out"):
                    GATE.run_worker(root, root, root / "timeout")
            self.assertIn("timed out", (root / "timeout/worker.log").read_text())

    def test_worker_cannot_reuse_a_stale_inventory_after_empty_success(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "inventory.json").write_text('[{"name": "stale"}]')
            completed = mock.Mock(returncode=0, stdout="", stderr="")
            with (
                mock.patch.object(GATE.subprocess, "run", return_value=completed),
                self.assertRaises(FileNotFoundError),
            ):
                GATE.run_worker(root, root, root, inventory=True)

    def test_first_introduction_compares_all_cases_and_propagates_regression_exit(self):
        for head_duration, expected_exit in ((95, 0), (100, 0), (105, 1)):
            calls = []

            def worker(suite, package, output, inventory=False):
                calls.append((suite, package, inventory))
                if inventory:
                    row = report()["results"][0]
                    return [
                        {key: row[key] for key in ("name", "cpp_target", "workload")}
                    ]
                return report(
                    head_duration if package.parent.name == "head-build" else 100
                )

            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                argv = [
                    "--base-root",
                    str(root / "base-build"),
                    "--head-root",
                    str(root / "head-build"),
                    "--base-source",
                    str(root / "base-source"),
                    "--head-source",
                    str(root / "head-source"),
                    "--output-dir",
                    str(root / "results"),
                ]
                with (
                    mock.patch.object(GATE, "build_configuration", return_value={}),
                    mock.patch.object(GATE, "source_sha", return_value="commit"),
                    mock.patch.object(GATE, "run_worker", side_effect=worker),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    self.assertEqual(GATE.main(argv), expected_exit)
                result = json.loads((root / "results/results.json").read_text())
                self.assertEqual(result["schema"], "dal.python-performance-gate/1")
                self.assertEqual(
                    set(result),
                    {
                        "schema", "status", "samples", "rounds", "threshold_percent",
                        "comparisons", "failures", "builds", "baseline_has_suite",
                        "environments", "raw_samples_ns", "retried_identical_binaries",
                    },
                )
                rows, failures = GATE.evaluate([report()] * 20, [report(head_duration)] * 20, 10, 2, 4)
                self.assertEqual(result["comparisons"], json.loads(json.dumps(rows)))
                self.assertEqual(result["failures"], failures)
                self.assertEqual(
                    result["status"], "passed" if expected_exit == 0 else "failed"
                )
                self.assertFalse(result["baseline_has_suite"])
                self.assertEqual(len(result["comparisons"]), 1)
                self.assertEqual(len(result["raw_samples_ns"]["base"]["case"]), 20)
                self.assertEqual(
                    len(calls), 41
                )  # one inventory plus 20 base/head pairs
                self.assertTrue(
                    all(
                        call[0] == root / "head-source/dal-python/benchmarks"
                        for call in calls
                    )
                )

    def test_relative_failure_retries_only_byte_identical_native_modules(self):
        for identical, drift, retry_duration, expected_exit in (
            (True, False, 100, 0),
            (True, False, 105, 1),
            (False, False, 100, 1),
            (True, True, 100, 1),
        ):
            with self.subTest(identical=identical, drift=drift, retry_duration=retry_duration), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                calls = []

                def measured(package, output, retry_duration=retry_duration):
                    retry = "retry" in output.parts
                    value = 100
                    if package.parent.name == "head-build":
                        value = retry_duration if retry else 105
                    result = report(value)
                    if package.parent.name == "head-build" and (not identical or (drift and retry)):
                        result["environment"]["native_sha256"] = "changed"
                    return result

                def worker(suite, package, output, inventory=False, *, cases=()):
                    calls.append(output)
                    if not inventory:
                        self.assertEqual(cases, ["case"])
                        return measured(package, output)
                    row = report()["results"][0]
                    return [
                        {key: row[key] for key in ("name", "cpp_target", "workload")}
                    ]

                argv = [
                    "--base-root",
                    str(root / "base-build"),
                    "--head-root",
                    str(root / "head-build"),
                    "--base-source",
                    str(root / "base-source"),
                    "--head-source",
                    str(root / "head-source"),
                    "--output-dir",
                    str(root / "results"),
                    "--retry-identical-binaries",
                    "--case",
                    "case",
                ]
                with (
                    mock.patch.object(GATE, "build_configuration", return_value={}),
                    mock.patch.object(GATE, "source_sha", return_value="commit"),
                    mock.patch.object(GATE, "run_worker", side_effect=worker),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    self.assertEqual(GATE.main(argv), expected_exit)
                result = json.loads((root / "results/results.json").read_text())
                self.assertEqual(result["retried_identical_binaries"], identical)
                self.assertEqual(len(calls), 81 if identical else 41)
                if identical:
                    initial = json.loads((root / "results/initial-results.json").read_text())
                    self.assertEqual(initial["status"], "failed")
                    self.assertTrue(result["initial_failures"])
                    self.assertIn("retry was attempted", (root / "results/summary.md").read_text())
                    if drift:
                        self.assertTrue(
                            any("changed between identical-binary attempts" in failure for failure in result["failures"])
                        )
                    else:
                        retry = json.loads((root / "results/retry/results.json").read_text())
                        self.assertEqual(retry["status"], "failed" if expected_exit else "passed")
                        self.assertEqual(result, retry)
                else:
                    self.assertFalse((root / "results/initial-results.json").exists())

    def test_invalid_cli_sampling_and_thresholds_are_rejected(self):
        required = [
            "--base-root",
            "base",
            "--head-root",
            "head",
            "--base-source",
            "source",
            "--output-dir",
            "output",
        ]
        for extra in (
            ["--samples", "9"],
            ["--confirmation-rounds", "1"],
            ["--threshold-percent", "nan"],
            ["--threshold-percent", "-1"],
            ["--aa-diagnostic", "--retry-identical-binaries"],
        ):
            with (
                contextlib.redirect_stderr(io.StringIO()),
                self.assertRaises(SystemExit) as error,
            ):
                GATE.arguments(required + extra)
            self.assertEqual(error.exception.code, 2)

    def test_build_contract_rejects_debug_or_wrong_source(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "CMakeCache.txt"
            path.write_text(
                f"CMAKE_BUILD_TYPE:STRING=Release\nDAL_BUILD_PYTHON:BOOL=ON\nCMAKE_HOME_DIRECTORY:INTERNAL={root}\n"
            )
            GATE.build_configuration(root, root)
            with self.assertRaisesRegex(ValueError, "build/source mismatch"):
                GATE.build_configuration(root, root / "different")
            path.write_text(path.read_text().replace("Release", "Debug"))
            with self.assertRaisesRegex(ValueError, "Release"):
                GATE.build_configuration(root, root)

    def test_configuration_drift_compares_only_shared_keys(self):
        base = {"DAL_USE_EIGEN": "OFF", "CMAKE_CXX_FLAGS": "-O2"}
        added = {**base, "DAL_USE_NEW_KERNEL": "ON"}
        self.assertEqual(GATE.configuration_drift(base, added), {})
        self.assertEqual(GATE.configuration_drift(added, base), {})
        changed = GATE.configuration_drift(base, {**added, "CMAKE_CXX_FLAGS": "-O3"})
        self.assertEqual(changed, {"CMAKE_CXX_FLAGS": ("-O2", "-O3")})

    def test_run_gate_configuration_guard_ignores_added_options(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            argv = [
                "--base-root",
                str(root / "base-build"),
                "--head-root",
                str(root / "head-build"),
                "--base-source",
                str(root / "base-source"),
                "--head-source",
                str(root / "head-source"),
                "--output-dir",
                str(root / "results"),
            ]
            with (
                mock.patch.object(
                    GATE,
                    "build_configuration",
                    side_effect=[{"A": "1"}, {"A": "1", "DAL_USE_NEW": "ON"}],
                ),
                mock.patch.object(GATE, "source_sha", return_value="commit"),
                mock.patch.object(
                    GATE, "run_worker", side_effect=RuntimeError("sentinel")
                ),
            ):
                # An option present only on the head side is not drift; the
                # sentinel proves the guard passed and sampling began.
                with self.assertRaisesRegex(RuntimeError, "sentinel"):
                    GATE.run_gate(GATE.arguments(argv), {})
            with mock.patch.object(
                GATE, "build_configuration", side_effect=[{"A": "1"}, {"A": "2"}]
            ):
                with self.assertRaisesRegex(ValueError, "configurations differ"):
                    GATE.run_gate(GATE.arguments(argv), {})

    def test_scheduled_linux_benchmark_runs_python_gate_with_native_policy(self):
        workflow = (SCRIPTS.parent / "workflows/benchmarks.yml").read_text()
        job = workflow.split("  linux:\n", 1)[1].split("  windows:\n", 1)[0]
        self.assertIn("check_python_benchmark_regressions.py", job)
        self.assertEqual(job.count("-DDAL_BUILD_PYTHON=ON"), 2)
        self.assertEqual(job.count('-DPython3_EXECUTABLE="$(command -v python3)"'), 2)
        gate = job.split("- name: Compare base and head Python performance", 1)[
            1
        ].split("- name:", 1)[0]
        for flag in (
            "--samples 10",
            "--confirmation-rounds 2",
            "--threshold-percent 4",
            "--retry-identical-binaries",
            "--output-dir benchmark-results/python-paired",
        ):
            self.assertIn(flag, gate)
        self.assertNotIn("continue-on-error", gate)
        self.assertNotIn("--aa-diagnostic", gate)
        self.assertIn("steps.python-workloads.outputs.timing_tunables", gate)
        for step in (
            "Compare base and head performance",
            "Diagnose Python regression with baseline A/A",
            "Diagnose Python regression with head A/A",
        ):
            with self.subTest(step=step):
                comparison = job.split(f"- name: {step}\n", 1)[1].split("- name:", 1)[0]
                self.assertNotIn("continue-on-error: true", comparison)
                self.assertEqual("steps.python-workloads.outputs.timing_tunables" in comparison, "A/A" in step)
        self.assertNotIn("pull_request:", workflow)
        self.assertEqual(job.count("steps.python-performance.outcome == 'failure'"), 3)
        self.assertIn(
            "if: always()", job.split("- name: Upload benchmark evidence", 1)[1]
        )

    @unittest.skipIf(sys.platform == "win32", "Linux workflow requires bash")
    def test_workflow_runs_one_aa_diagnostic_for_each_original_build(self):
        workflow = (SCRIPTS.parent / "workflows/benchmarks.yml").read_text()
        for label, source, build in (
            ("baseline", "benchmark-base", "benchmark-base/build/benchmark-base"),
            ("head", ".", "build/benchmark-head"),
        ):
            with self.subTest(label=label), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                original = root / build
                package = original / "dal-python/dal"
                package.mkdir(parents=True)
                (package / "module.so").write_bytes(b"native module")
                (original / "CMakeCache.txt").write_text("cache")
                step = workflow.split(f"- name: Diagnose Python regression with {label} A/A", 1)[1]
                step = step.split("      - name:", 1)[0]
                self.assertIn("steps.python-performance.outcome == 'failure'", step)
                script = textwrap.dedent(step.split("        run: |\n", 1)[1])
                stub = "python3() { printf '%s\\n' \"$@\"; }\n"
                summary = str(root / "summary.md")
                completed = subprocess.run(
                    ["bash", "-e", "-c", stub + script],
                    cwd=root,
                    env={**os.environ, "GITHUB_STEP_SUMMARY": summary},
                    capture_output=True,
                    text=True,
                    check=True,
                )
                control = f"benchmark-{label}-aa"
                self.assertEqual(
                    completed.stdout.splitlines(),
                    [
                        ".github/scripts/check_python_benchmark_regressions.py",
                        "--base-source", source, "--head-source", source,
                        "--base-root", build, "--head-root", control,
                        "--output-dir", f"benchmark-results/python-{label}-aa",
                        "--summary-file", summary, "--aa-diagnostic",
                        "--samples", "10", "--confirmation-rounds", "2", "--threshold-percent", "4",
                    ],
                )
                self.assertEqual((root / control / "dal-python/dal/module.so").read_bytes(), b"native module")
                self.assertEqual((root / control / "CMakeCache.txt").read_text(), "cache")


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cc"), "requires a Linux C compiler")
class PythonAAPackageIdentityTest(unittest.TestCase):
    def setUp(self):
        include = Path(sysconfig.get_path("include"))
        if not (include / "Python.h").is_file():
            self.skipTest("requires Python development headers")
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        extension = self.root / ("_dal" + sysconfig.get_config_var("EXT_SUFFIX"))
        subprocess.run(
            ["cc", "-shared", "-fPIC", "-I", str(include), "-x", "c", "-", "-o", str(extension)],
            input=textwrap.dedent("""
                #include <Python.h>
                static struct PyModuleDef module = {PyModuleDef_HEAD_INIT, "_dal"};
                PyMODINIT_FUNC PyInit__dal(void) { return PyModule_Create(&module); }
            """),
            text=True,
            check=True,
        )
        self.extension = extension

    def prepare_builds(self, label):
        source = self.root / "benchmark-base" if label == "baseline" else self.root
        original = source / f"build/benchmark-{'base' if label == 'baseline' else 'head'}"
        control = self.root / f"benchmark-{label}-aa"
        package = original / "dal-python/dal"
        package.mkdir(parents=True)
        shutil.copyfile(self.extension, package / self.extension.name)
        (package / "__init__.py").write_text(
            'from . import _dal\nfrom .api import sample\n__version__ = "fixture"\n'
        )
        (package / "api.py").write_text("from .dal import duration\ndef sample(): return duration()\n")
        (package / "dal.py").write_text("def duration(): return 100\n")
        (original / "CMakeCache.txt").write_text(
            f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n"
            "CMAKE_BUILD_TYPE:STRING=Release\nDAL_BUILD_PYTHON:BOOL=ON\n"
        )
        shutil.copytree(original, control)
        suite = source / "dal-python/benchmarks/dal_benchmarks"
        suite.mkdir(parents=True)
        (suite / "cases.py").write_text(
            "class Case:\n"
            f"    def description(self): return {self.description()!r}\n"
            "def build_cases(smoke): return [Case()]\n"
        )
        (suite / "runner.py").write_text(textwrap.dedent("""
            import hashlib
            import json
            import os
            import sys
            from pathlib import Path
            import dal
            from .cases import build_cases

            def main(argv):
                duration = dal.sample()
                native = Path(dal._dal.__file__)
                row = build_cases(smoke=False)[0].description()
                row.update(status="passed", samples_ns=[duration], min_ns=duration)
                report = {
                    "schema": "dal.python-benchmarks/1", "profile": "full",
                    "status": "passed", "samples": 1, "warmups": 2, "results": [row],
                    "environment": {
                        "suite_sha256": {"runner.py": "fixture"},
                        "native_module": str(native),
                        "native_sha256": hashlib.sha256(native.read_bytes()).hexdigest(),
                        "dal_version": dal.__version__,
                        "python": sys.version,
                        "thread_environment": {"DAL_NUM_THREADS": os.environ["DAL_NUM_THREADS"]},
                    },
                }
                (Path(argv[-1]) / "results.json").write_text(json.dumps(report))
                return 0
        """))
        return source, original, control

    @staticmethod
    def description():
        row = report()["results"][0]
        return {key: row[key] for key in ("name", "cpp_target", "workload")}

    def run_diagnostic(self, source, original, control):
        output = control / "gate"
        argv = [
            "--aa-diagnostic",
            "--base-source", str(source), "--head-source", str(source),
            "--base-root", str(original), "--head-root", str(control),
            "--output-dir", str(output),
        ]
        with (
            mock.patch.object(GATE, "source_sha", return_value="same-commit"),
            contextlib.redirect_stdout(io.StringIO()) as stdout,
            contextlib.redirect_stderr(io.StringIO()),
        ):
            status = GATE.main(argv)
        return status, json.loads((output / "results.json").read_text()), stdout.getvalue()

    def test_aa_rejects_wrapper_difference_with_the_same_version_and_native_extension(self):
        source, original, control = self.prepare_builds("head")
        wrapper = control / "dal-python/dal/api.py"
        wrapper.write_text(wrapper.read_text() + "\ndef sample(): return duration() + 10\n")
        status, result, stdout = self.run_diagnostic(source, original, control)

        self.assertEqual((status, result["status"], result["aa_warnings"]), (1, "failed", []), stdout)
        self.assertIn("DAL Python package sources", result["failures"][0])
        self.assertIn("api.py", (control / "gate/summary.md").read_text())
        self.assertNotIn("::warning::", stdout)

    def test_aa_rejects_source_replaced_inside_a_measured_worker(self):
        source, original, control = self.prepare_builds("head")
        wrapper = control / "dal-python/dal/api.py"
        original_bytes = wrapper.read_bytes()
        wrapper.with_suffix(".next").write_bytes(original_bytes)
        wrapper.write_text(wrapper.read_text() + textwrap.dedent("""

            from pathlib import Path
            def sample():
                # Keep executing the imported function after replacing its source.
                Path(__file__).with_suffix(".next").replace(__file__)
                return duration() + 20
        """))
        status, result, stdout = self.run_diagnostic(source, original, control)

        self.assertEqual(wrapper.read_bytes(), original_bytes)
        self.assertEqual(
            (status, result["status"], result["aa_warnings"]), (1, "failed", []),
            f"{result.get('raw_samples_ns')}\n{stdout}",
        )
        self.assertNotIn("::warning::", stdout)
        raw = control / "gate/raw"
        self.assertEqual(sorted(path.name for path in raw.iterdir()), ["01-base", "01-head"])
        rejected = json.loads((raw / "01-head/results.json").read_text())
        self.assertEqual(rejected["status"], "failed")
        self.assertEqual(rejected["error"], "DAL Python package sources changed during sampling: api.py")
        self.assertEqual(rejected["results"][0]["samples_ns"], [120])
        self.assertNotIn("dal_package_sha256", rejected["environment"])
        self.assertIn(
            "DAL Python package sources changed during sampling: api.py",
            (raw / "01-head/worker.log").read_text(),
        )

    def test_workflow_workers_load_matching_sources_from_each_build_with_stale_cache(self):
        workflow = (SCRIPTS.parent / "workflows/benchmarks.yml").read_text()
        (self.root / ".github").mkdir()
        (self.root / ".github/scripts").symlink_to(SCRIPTS, target_is_directory=True)
        for label in ("baseline", "head"):
            with self.subTest(label=label):
                source, original, control = self.prepare_builds(label)
                subprocess.run(["git", "init", "-q", str(source)], check=True)
                subprocess.run(
                    ["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@localhost",
                     "commit", "-qm", "Fixture", "--allow-empty"],
                    cwd=source, check=True,
                )
                generated = control / "dal-python/dal/dal.py"
                original_bytes = generated.read_bytes()
                generated.write_text("def duration(): return 200\n")
                cached = py_compile.compile(
                    str(generated), doraise=True,
                    invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH,
                )
                generated.write_bytes(original_bytes)
                step = workflow.split(f"- name: Diagnose Python regression with {label} A/A", 1)[1]
                step = step.split("      - name:", 1)[0]
                script = textwrap.dedent(step.split("        run: |\n", 1)[1])
                completed = subprocess.run(
                    ["bash", "-e", "-c", script],
                    cwd=self.root,
                    env={**os.environ, "GITHUB_STEP_SUMMARY": str(self.root / "summary.md")},
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
                output = self.root / f"benchmark-results/python-{label}-aa"
                result = json.loads((output / "results.json").read_text())
                self.assertEqual(result["aa_warnings"], [])
                self.assertEqual(len(list((output / "raw").glob("*/results.json"))), 40)
                for side, build in (("base", original), ("head", control)):
                    env = result["environments"][side]
                    package = build / "dal-python/dal"
                    self.assertEqual(Path(env["native_module"]).parent, package)
                    self.assertEqual(
                        env["dal_package_sha256"],
                        {
                            name: hashlib.sha256((package / name).read_bytes()).hexdigest()
                            for name in ("__init__.py", "api.py", "dal.py")
                        },
                    )
                    self.assertEqual(result["raw_samples_ns"][side]["case"], [100] * 20)
                self.assertTrue(Path(cached).is_file())


if __name__ == "__main__":
    unittest.main()
