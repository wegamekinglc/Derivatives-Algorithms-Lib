"""Tests for the paired DAL benchmark regression gate."""

import argparse
import importlib.util
import io
import json
import os
from pathlib import Path
import shlex
import tempfile
import unittest
from unittest import mock
from subprocess import TimeoutExpired


SCRIPT = Path(__file__).resolve().parents[1] / "check_benchmark_regressions.py"
SPEC = importlib.util.spec_from_file_location("check_benchmark_regressions", SCRIPT)
BENCHMARKS = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(BENCHMARKS)


class BenchmarkRegressionTest(unittest.TestCase):
    def test_parser_suite_is_separate_and_runs_the_parser_workloads(self):
        with mock.patch("sys.argv", ["check", "--base-root", "base", "--head-root", "head",
                                     "--output-dir", "out", "--parser-suite"]):
            args = BENCHMARKS.parse_args()
        self.assertEqual(args.benchmarks, ["script_perf"])
        self.assertNotIn("script_perf", BENCHMARKS.BENCHMARKS)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "script_perf"
            rows = "".join(f"{case} 29 ns 27 ns 32 ns 10\n" for case in BENCHMARKS.PARSER_CASES)
            result = mock.Mock(returncode=0, stdout=rows, stderr="")
            with mock.patch.object(BENCHMARKS.subprocess, "run", return_value=result) as run:
                samples = BENCHMARKS.run_binary(binary, Path(tmp) / "raw.txt")
                self.assertEqual(run.call_args.args[0], [str(binary), "--parser-only"])
                self.assertEqual(samples["parse cursor (512)"], 27)
                self.assertEqual(samples["parse alternating (32)"], 27)
                result.stdout = rows.replace("parse cursor (512)", "unknown")
                with self.assertRaisesRegex(ValueError, "parse cursor"):
                    BENCHMARKS.run_binary(binary, Path(tmp) / "incomplete.txt")
                result.stdout = rows + rows
                with self.assertRaisesRegex(ValueError, "duplicate"):
                    BENCHMARKS.run_binary(binary, Path(tmp) / "duplicate.txt")
                result.stdout = rows.replace("27 ns", "0 ns")
                with self.assertRaisesRegex(ValueError, "invalid"):
                    BENCHMARKS.run_binary(binary, Path(tmp) / "invalid.txt")

    def test_scheduled_parser_suite_uses_the_same_driver_for_both_revisions(self):
        workflow = (SCRIPT.parents[1] / "workflows/benchmarks.yml").read_text(encoding="utf-8")
        block = workflow.split("- name: Compare parser performance", 1)[1].split("- name:", 1)[0]
        self.assertIn("cp dal-cpp/benchmarks/script_perf/script_perf.cpp benchmark-base/dal-cpp/benchmarks/script_perf/", block)
        self.assertIn("--target script_perf", block)
        self.assertIn("--parser-suite", block)
        self.assertIn("--output-dir benchmark-results/parser-paired", block)
        self.assertNotIn("continue-on-error", block)

    def test_parser_suite_requires_a_baseline(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._create_benchmark_binary(root / "head", "script_perf")
            with self.assertRaisesRegex(RuntimeError, "base"):
                BENCHMARKS.collect_samples(root / "base", root / "head", ["script_perf"], 20, root / "out")

    def test_parser_suite_rejects_sustained_slowdown_only(self):
        samples = {"base": {"parse cursor (512)": [100.0] * 20},
                   "head": {"parse cursor (512)": [105.0] * 10 + [104.0] * 10}}
        _, failures = BENCHMARKS.compare_benchmark("script_perf", samples, 4.0, 10.0, 10, 2)
        self.assertEqual(failures, [])
        samples["head"]["parse cursor (512)"] = [105.0] * 20
        _, failures = BENCHMARKS.compare_benchmark("script_perf", samples, 4.0, 10.0, 10, 2)
        self.assertEqual(len(failures), 1)
        self.assertIn("parse cursor (512)", failures[0])

    def test_baseline_build_covers_the_gate_and_python_without_other_benchmarks(self):
        workflow = SCRIPT.parents[1] / "workflows/benchmarks.yml"
        text = workflow.read_text(encoding="utf-8")
        block = text.split("- name: Build base benchmarks", 1)[1].split("- name: Verify Python workloads", 1)[0]
        command = next(line.strip() for line in block.replace("\\\n", " ").splitlines() if line.strip().startswith("cmake --build"))
        arguments = shlex.split(command)
        self.assertIn("--target", arguments)
        first = arguments.index("--target") + 1
        last = next((i for i in range(first, len(arguments)) if arguments[i].startswith("--")), len(arguments))
        self.assertEqual(set(arguments[first:last]), set(BENCHMARKS.BENCHMARKS) | {"_dal"})

    @staticmethod
    def _create_benchmark_binary(build_root, benchmark="pde_perf", mode=0o755):
        binary = build_root / "dal-cpp" / "benchmarks" / benchmark / benchmark
        binary.parent.mkdir(parents=True)
        binary.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        binary.chmod(mode)
        cache = build_root / "CMakeCache.txt"
        if not cache.exists():
            cache.write_text("BUILD_SHARED_LIBS:BOOL=OFF\n", encoding="utf-8")
        return binary

    def test_build_configuration_requires_release_and_detects_drift(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for side, flags in (("base", "-O3"), ("head", "-O2")):
                build = root / side
                build.mkdir()
                (build / "CMakeCache.txt").write_text(
                    "CMAKE_BUILD_TYPE:STRING=Release\n"
                    "CMAKE_CXX_FLAGS:STRING=" + flags + "\n"
                    "DAL_USE_EIGEN:BOOL=ON\n",
                    encoding="utf-8",
                )
            base = BENCHMARKS.build_configuration(root / "base")
            head = BENCHMARKS.build_configuration(root / "head")
            self.assertEqual(BENCHMARKS.configuration_drift(base, base), {})
            self.assertEqual(BENCHMARKS.configuration_drift(base, head), {"CMAKE_CXX_FLAGS": ("-O3", "-O2")})

            (root / "base/CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Debug\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "must be Release"):
                BENCHMARKS.build_configuration(root / "base")

    def test_build_configuration_normalizes_checkout_local_dal_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for side in ("base", "head"):
                build = root / side
                build.mkdir()
                (build / "CMakeCache.txt").write_text(
                    "CMAKE_BUILD_TYPE:STRING=Release\n"
                    f"DAL_PUBLIC_RAPIDJSON_INCLUDE_DIR:PATH=/checkout/{side}/rapidjson/include\n"
                    "DAL_CPP_XAD_BENCHMARK_SOURCE:PATH=\n",
                    encoding="utf-8",
                )
            self.assertEqual(
                BENCHMARKS.configuration_drift(BENCHMARKS.build_configuration(root / "base"), BENCHMARKS.build_configuration(root / "head")),
                {},
            )

            (root / "head/CMakeCache.txt").write_text(
                "CMAKE_BUILD_TYPE:STRING=Release\n"
                "DAL_PUBLIC_RAPIDJSON_INCLUDE_DIR:PATH=/checkout/head/rapidjson/include\n"
                "DAL_CPP_XAD_BENCHMARK_SOURCE:PATH=/checkout/xad\n",
                encoding="utf-8",
            )
            self.assertEqual(
                BENCHMARKS.configuration_drift(BENCHMARKS.build_configuration(root / "base"), BENCHMARKS.build_configuration(root / "head")),
                {"DAL_CPP_XAD_BENCHMARK_SOURCE": ("<unset>", "<set>")},
            )

    def test_main_retries_only_failed_targets_when_all_binaries_are_identical(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for side in ("base", "head"):
                for benchmark in ("pde_perf", "tape_perf"):
                    self._create_benchmark_binary(root / side, benchmark)
            args = argparse.Namespace(
                base_root=root / "base", head_root=root / "head", output_dir=root / "results",
                summary_file=root / "summary.md", benchmarks=["pde_perf", "tape_perf"],
                samples=10, confirmation_rounds=2, threshold_percent=4.0,
                precise_slowdown_limit=10.0, retry_identical_binaries=True,
            )
            initial = {
                "pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}},
                "tape_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}},
            }
            retry = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}}}
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS, "collect_samples", side_effect=[initial, retry]) as collect, \
                    mock.patch("sys.stdout", new_callable=io.StringIO) as output:
                self.assertEqual(BENCHMARKS.main(), 0)
            self.assertEqual(collect.call_count, 2)
            self.assertEqual(collect.call_args.args[2:4], (["pde_perf"], 20))
            self.assertEqual(collect.call_args.args[4], args.output_dir / "retry")
            final = json.loads((args.output_dir / "results.json").read_text())
            self.assertEqual(final["failures"], [])
            self.assertEqual(final["retry_benchmarks"], ["pde_perf"])
            self.assertTrue(final["binary_identity"]["pde_perf"]["identical"])
            original = json.loads((args.output_dir / "initial-results.json").read_text())
            self.assertEqual(len(original["failures"]), 1)
            self.assertIn("::warning::", output.getvalue())
            self.assertIn("Initial comparison", args.summary_file.read_text())

    @staticmethod
    def _args(root, benchmarks=("pde_perf",), retry=True):
        return argparse.Namespace(
            base_root=root / "base", head_root=root / "head", output_dir=root / "results",
            summary_file=None, benchmarks=list(benchmarks), samples=10,
            confirmation_rounds=2, threshold_percent=4.0, precise_slowdown_limit=10.0,
            retry_identical_binaries=retry,
        )

    def _assert_reported_percentages(self, row, expected):
        percentages = [row["delta_percent"], *row["round_delta_percent"]]
        self.assertEqual(percentages, [expected] * 3)
        self.assertTrue(all(isinstance(value, float) for value in percentages))

    @classmethod
    def _mixed_args(cls, root):
        for side in ("base", "head"):
            for benchmark in ("pde_perf", "tape_perf"):
                cls._create_benchmark_binary(root / side, benchmark)
        (root / "head/dal-cpp/benchmarks/tape_perf/tape_perf").write_text("#!/bin/sh\nexit 1\n")
        return cls._args(root, ("pde_perf", "tape_perf"))

    def test_main_never_retries_changed_binaries_or_a_disabled_retry(self):
        samples = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}}}
        for changed, enabled in ((True, True), (False, False)):
            with self.subTest(changed=changed, enabled=enabled), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                self._create_benchmark_binary(root / "base")
                head = self._create_benchmark_binary(root / "head")
                if changed:
                    head.write_text("#!/bin/sh\nexit 1\n")
                with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root, retry=enabled)), \
                        mock.patch.object(BENCHMARKS, "collect_samples", return_value=samples) as collect, \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    self.assertEqual(BENCHMARKS.main(), 1)
                collect.assert_called_once()

    def test_main_passing_comparison_does_not_retry(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for side in ("base", "head"):
                self._create_benchmark_binary(root / side)
            samples = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}}}
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root)), \
                    mock.patch.object(BENCHMARKS, "collect_samples", return_value=samples) as collect, \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(BENCHMARKS.main(), 0)
            collect.assert_called_once()

    def test_main_isolates_each_identical_retry_sample(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = self._args(root, ("rng_perf",))
            args.base_root = root / "benchmark-base/build/base"
            base = self._create_benchmark_binary(args.base_root, "rng_perf").resolve()
            head = self._create_benchmark_binary(args.head_root, "rng_perf").resolve()
            launches = []

            def measure(command, **kwargs):
                binary = Path(command[0])
                launches.append(binary)
                self.assertEqual(binary.read_bytes(), base.read_bytes())
                self.assertTrue(os.access(binary, os.X_OK))
                # Simulate a persistent timing bias tied to the original head file.
                minimum = 124 if binary.samefile(head) else 100
                output = (
                    f"Sobol FillUniform (100K x 10D) 130 us {minimum} us 140 us 10\n"
                    f"{BENCHMARKS.FAST_SOBOL_CASE} 1 ms 1 ms 1 ms 10\n"
                    f"{BENCHMARKS.PRECISE_SOBOL_CASE} 7 ms 7 ms 7 ms 10\n"
                )
                return mock.Mock(stdout=output, stderr="", returncode=0)

            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS.subprocess, "run", side_effect=measure), \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(BENCHMARKS.main(), 0)
            self.assertEqual(launches[:40], [base, head, head, base] * 10)
            copies = launches[40:]
            self.assertEqual(len(copies), 40)
            self.assertEqual(len(set(copies)), 40)
            self.assertEqual(len({len(str(path)) for path in copies}), 1)
            self.assertFalse(any(path.exists() for path in copies))
            initial = json.loads((args.output_dir / "initial-results.json").read_text())
            self.assertIn("Sobol FillUniform", initial["failures"][0])
            self.assertEqual(len(list((args.output_dir / "retry/rng_perf").glob("*.txt"))), 40)

    def test_retry_sample_rejects_identity_drift_before_and_after_launch(self):
        for stage in ("before", "after"):
            with self.subTest(stage=stage), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                original = self._create_benchmark_binary(root)
                digest = BENCHMARKS.binary_identity(root, root, ["pde_perf"])["pde_perf"]["base_sha256"]
                if stage == "before":
                    original.write_text("#!/bin/sh\nexit 1\n")

                def change_snapshot(binary, _output):
                    binary.write_text("#!/bin/sh\nexit 2\n")
                    return {"case": 100.0}

                with mock.patch.object(BENCHMARKS, "run_binary", side_effect=change_snapshot) as launch:
                    with self.assertRaisesRegex(RuntimeError, "identity changed"):
                        BENCHMARKS.run_benchmark(root, "pde_perf", root / "sample.txt", digest)
                self.assertEqual(launch.call_count, int(stage == "after"))
                self.assertEqual(list(root.glob(".sample-*")), [])

    def test_main_does_not_retry_when_static_linking_is_unverified(self):
        failing = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}}}
        passing = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}}}
        for changed_side, mode in (("base", "ON"), ("head", "ON"), ("base", None), ("head", None)):
            with self.subTest(side=changed_side, mode=mode), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                for side in ("base", "head"):
                    self._create_benchmark_binary(root / side)
                cache = root / changed_side / "CMakeCache.txt"
                if mode is None:
                    cache.unlink()
                else:
                    cache.write_text("BUILD_SHARED_LIBS:BOOL=ON\n")
                with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root)), \
                        mock.patch.object(BENCHMARKS, "collect_samples", side_effect=[failing, passing]) as collect, \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    self.assertEqual(BENCHMARKS.main(), 1)
                collect.assert_called_once()

    def test_main_retry_must_confirm_the_same_case(self):
        for retry_ns, repeated_failure in ((100.0, False), (104.0, False), (105.0, True)):
            with self.subTest(retry_ns=retry_ns), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                for side in ("base", "head"):
                    self._create_benchmark_binary(root / side, "tape_perf")
                args = self._args(root, ("tape_perf",))
                base = {"short full": [100.0] * 20, "multi-mode": [100.0] * 20}
                initial = {"tape_perf": {"base": base, "head": {**base, "short full": [105.0] * 20}}}
                retry = {"tape_perf": {"base": base, "head": {
                    "short full": [retry_ns] * 20,
                    "multi-mode": [106.0] * 20,
                }}}
                with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                        mock.patch.object(BENCHMARKS, "collect_samples", side_effect=[initial, retry]) as collect, \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    self.assertEqual(BENCHMARKS.main(), int(repeated_failure))

                self.assertEqual(collect.call_count, 2)
                original = json.loads((args.output_dir / "initial-results.json").read_text())
                retried = json.loads((args.output_dir / "retry/results.json").read_text())
                final = json.loads((args.output_dir / "results.json").read_text())
                self.assertEqual(len(original["failures"]), 1)
                self.assertIn("tape_perf / short full:", original["failures"][0])
                self.assertTrue(any("tape_perf / multi-mode:" in failure for failure in retried["failures"]))
                self.assertEqual(final["failures"], original["failures"] if repeated_failure else [])
                self.assertEqual(final["samples"], retry)
                for report_name, results in (("retry", retried), ("final", final)):
                    with self.subTest(report=report_name):
                        row = next(row for row in results["comparisons"]["tape_perf"] if row["case"] == "short full")
                        self.assertEqual(row["passed"], not repeated_failure)
                        self._assert_reported_percentages(row, retry_ns - 100.0)
                rows = {row["case"]: row for row in final["comparisons"]["tape_perf"]}
                self.assertTrue(rows["multi-mode"]["passed"])
                self.assertEqual(rows["multi-mode"]["kind"], "unconfirmed_retry")
                self.assertIn("| unconfirmed |", (args.output_dir / "summary.md").read_text())

    def test_main_retry_cannot_drop_the_initially_failing_case(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for side in ("base", "head"):
                self._create_benchmark_binary(root / side)
            passing = {"other case": [100.0] * 20}
            initial = {"pde_perf": {
                "base": {**passing, "case": [100.0] * 20},
                "head": {**passing, "case": [105.0] * 20},
            }}
            retry = {"pde_perf": {"base": passing, "head": passing}}
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root)), \
                    mock.patch.object(BENCHMARKS, "collect_samples", side_effect=[initial, retry]), \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(BENCHMARKS.main(), 1)
            final = json.loads((root / "results/results.json").read_text())
            self.assertEqual(final["failures"], ["pde_perf: retry is missing initially failing cases: ['case']"])

    def test_main_does_not_retry_structural_or_absolute_cost_failures(self):
        relative = {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}}
        missing_case = {"base": {**relative["base"], "missing": [100.0] * 20}, "head": relative["head"]}
        sobol = {
            side: {**relative[side], BENCHMARKS.FAST_SOBOL_CASE: [100.0] * 20,
                   BENCHMARKS.PRECISE_SOBOL_CASE: [1100.0] * 20}
            for side in ("base", "head")
        }
        overhead = {
            side: {**relative[side], **self._generic_joint_samples()}
            for side in ("base", "head")
        }
        overhead["head"]["Quote risk generic joint (100 IRS x N=5)"] = [121.0] * 20
        for benchmark, sample in (("pde_perf", missing_case), ("rng_perf", sobol), ("rate_risk_perf", overhead)):
            with self.subTest(benchmark=benchmark), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                for side in ("base", "head"):
                    self._create_benchmark_binary(root / side, benchmark)
                with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root, (benchmark,))), \
                        mock.patch.object(BENCHMARKS, "collect_samples", return_value={benchmark: sample}) as collect, \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    self.assertEqual(BENCHMARKS.main(), 1)
                collect.assert_called_once()

    def test_main_rejects_binary_drift_during_either_attempt(self):
        samples = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}}}
        for attempt in (1, 2):
            with self.subTest(attempt=attempt), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                self._create_benchmark_binary(root / "base")
                head = self._create_benchmark_binary(root / "head")
                calls = []

                def sample(*_):
                    calls.append(None)
                    if len(calls) == attempt:
                        head.write_text("#!/bin/sh\nexit 1\n")
                    return samples

                with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root)), \
                        mock.patch.object(BENCHMARKS, "collect_samples", side_effect=sample), \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    with self.assertRaisesRegex(RuntimeError, "identity changed"):
                        BENCHMARKS.main()
                self.assertEqual(len(calls), attempt)
                evidence = root / "results" / ("retry/binary-identity.json" if attempt == 2 else "binary-identity.json")
                identity = json.loads(evidence.read_text())
                self.assertNotEqual(identity["before"], identity["after"])

    def test_main_changed_failure_among_identical_targets_is_not_retried(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = self._mixed_args(root)
            samples = {
                "pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}},
                "tape_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}},
            }
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS, "collect_samples", return_value=samples) as collect, \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(BENCHMARKS.main(), 1)
            collect.assert_called_once()

    def test_main_retries_identical_failure_despite_unrelated_changed_target(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = self._mixed_args(root)
            initial = {
                "pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}},
                "tape_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}},
            }
            retry = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}}}
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS, "collect_samples", side_effect=[initial, retry]) as collect, \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(BENCHMARKS.main(), 0)
            self.assertEqual(collect.call_count, 2)
            self.assertEqual(collect.call_args.args[2:4], (["pde_perf"], 20))
            final = json.loads((root / "results/results.json").read_text())
            self.assertEqual(final["retry_benchmarks"], ["pde_perf"])
            self.assertFalse(final["binary_identity"]["tape_perf"]["identical"])
            self.assertEqual(final["samples"]["tape_perf"], initial["tape_perf"])
            self.assertEqual(len(json.loads((root / "results/initial-results.json").read_text())["failures"]), 1)

    def test_main_identical_retry_keeps_changed_target_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = self._mixed_args(root)
            failing = {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}}
            initial = {"pde_perf": failing, "tape_perf": failing}
            retry = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}}}
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS, "collect_samples", side_effect=[initial, retry]) as collect, \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(BENCHMARKS.main(), 1)
            self.assertEqual(collect.call_count, 2)
            self.assertEqual(collect.call_args.args[2:4], (["pde_perf"], 20))
            final = json.loads((root / "results/results.json").read_text())
            self.assertEqual(len(final["failures"]), 1)
            self.assertTrue(final["failures"][0].startswith("tape_perf / case:"))
            self.assertEqual(final["samples"]["tape_perf"], initial["tape_perf"])
            self.assertEqual(final["retry_benchmarks"], ["pde_perf"])

    def test_main_retry_rejects_drift_in_an_unretried_changed_target(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = self._mixed_args(root)
            initial = {
                "pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}},
                "tape_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [100.0] * 20}},
            }
            calls = []

            def sample(*_):
                calls.append(None)
                if len(calls) == 1:
                    return initial
                (root / "head/dal-cpp/benchmarks/tape_perf/tape_perf").write_text("#!/bin/sh\nexit 2\n")
                return {"pde_perf": initial["pde_perf"]}

            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS, "collect_samples", side_effect=sample), \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                with self.assertRaisesRegex(RuntimeError, "identity changed"):
                    BENCHMARKS.main()
            self.assertEqual(len(calls), 2)

    def test_main_sampling_errors_are_never_retried(self):
        failing = {"pde_perf": {"base": {"case": [100.0] * 20}, "head": {"case": [105.0] * 20}}}
        for attempt in (1, 2):
            with self.subTest(attempt=attempt), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                for side in ("base", "head"):
                    self._create_benchmark_binary(root / side)
                samples = [failing] * (attempt - 1) + [RuntimeError("process failed")]
                with mock.patch.object(BENCHMARKS, "parse_args", return_value=self._args(root)), \
                        mock.patch.object(BENCHMARKS, "collect_samples", side_effect=samples) as collect, \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    with self.assertRaisesRegex(RuntimeError, "process failed"):
                        BENCHMARKS.main()
                self.assertEqual(collect.call_count, attempt)

    def test_binary_identity_requires_an_existing_baseline(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._create_benchmark_binary(root / "head")
            identity = BENCHMARKS.binary_identity(root / "base", root / "head", ["pde_perf"])["pde_perf"]
            self.assertIsNone(identity["base_sha256"])
            self.assertEqual(len(identity["head_sha256"]), 64)
            self.assertFalse(identity["identical"])

    def test_static_build_accepts_typed_and_scheduled_untyped_cache_entries(self):
        for cache_type in ("BOOL", "UNINITIALIZED"):
            with self.subTest(cache_type=cache_type), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                (root / "CMakeCache.txt").write_text(f"BUILD_SHARED_LIBS:{cache_type}=OFF\n")
                self.assertTrue(BENCHMARKS.static_build(root))

    def test_retry_is_an_explicit_cli_option(self):
        argv = [str(SCRIPT), "--base-root", "base", "--head-root", "head", "--output-dir", "results"]
        for flags, enabled in (([], False), (["--retry-identical-binaries"], True)):
            with self.subTest(flags=flags), mock.patch("sys.argv", argv + flags):
                args = BENCHMARKS.parse_args()
            self.assertEqual(args.retry_identical_binaries, enabled)
            self.assertEqual((args.samples, args.confirmation_rounds, args.threshold_percent), (10, 2, 4.0))

    def test_parse_benchmark_output_converts_minimum_to_nanoseconds(self):
        output = """Benchmark                  Median       Min       Max  Reps
Case in milliseconds       1.100 ms  900.000 us  1.300 ms    10
Case in nanoseconds      120.000 ns  100.000 ns  130.000 ns    10
"""

        parsed = BENCHMARKS.parse_benchmark_output(output)

        self.assertEqual(parsed["Case in milliseconds"], 900_000.0)
        self.assertEqual(parsed["Case in nanoseconds"], 100.0)

    def test_parse_rejects_invalid_native_samples_and_duplicates(self):
        valid = "case  2 ns  1 ns  3 ns  10"
        for invalid in ("case  2 ns  0 ns  3 ns  10", "case  2 ns  1 ns  3 ns  0",
                        "case  2 ns  1 ns  3 ns  -1", "case  2 ns  nan ns  3 ns  10",
                        "case  2 ns  " + "9" * 400 + " ns  3 ns  10", valid + "\n" + valid):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                BENCHMARKS.parse_benchmark_output("good  2 ns  1 ns  3 ns  10\n" + invalid)

    def test_compare_benchmark_applies_regression_threshold(self):
        samples = {
            "base": {"case": [100.0] * 20},
            "head": {"case": [104.1] * 20},
        }

        rows, failures = BENCHMARKS.compare_benchmark("pde_perf", samples, 4.0, 10.0, 10, 2)

        self.assertAlmostEqual(rows[0]["delta_percent"], 4.1)
        self.assertEqual(len(failures), 1)

    def test_main_reports_strict_threshold_for_parsed_timings(self):
        for base, head, delta, passed in (
            ("100.000 us", "103.999 us", 3.999, True),
            ("100.000 us", "104.000 us", 4.0, True),
            ("100.000 us", "104.001 us", 4.001, False),
            ("3.875 us", "4.030 us", 4.0, True),
            ("1.025 ns", "1.066 ns", 4.0, True),
            ("987.500 us", "1.027 ms", 4.0, True),
        ):
            with self.subTest(base=base, head=head), tempfile.TemporaryDirectory() as directory:
                samples = {}
                for side, timing in (("base", base), ("head", head)):
                    parsed = BENCHMARKS.parse_benchmark_output(f"case  {timing}  {timing}  {timing}  10")
                    samples[side] = {"case": [parsed["case"]] * 20}

                args = self._args(Path(directory), ("tape_perf",), retry=False)
                with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                        mock.patch.object(BENCHMARKS, "collect_samples", return_value={"tape_perf": samples}), \
                        mock.patch("sys.stdout", new_callable=io.StringIO):
                    self.assertEqual(BENCHMARKS.main(), int(not passed))

                results = json.loads((args.output_dir / "results.json").read_text())
                row = results["comparisons"]["tape_perf"][0]
                self.assertEqual(row["passed"], passed)
                self.assertEqual(len(results["failures"]), 0 if passed else 1)
                self._assert_reported_percentages(row, delta)

    def test_compare_benchmark_requires_confirmation_round(self):
        samples = {
            "base": {"case": [100.0] * 20},
            "head": {"case": [104.1] * 10 + [100.0] * 10},
        }

        rows, failures = BENCHMARKS.compare_benchmark("pde_perf", samples, 4.0, 10.0, 10, 2)

        self.assertAlmostEqual(rows[0]["round_delta_percent"][0], 4.1)
        self.assertEqual(rows[0]["round_delta_percent"][1], 0.0)
        self.assertEqual(failures, [])

    def test_compare_benchmark_reduces_each_round_on_minimum(self):
        # Project policy (ci-benchmark-noise-floor) gates on best-of-N (min) because
        # benchmark timings are right-skewed; verify the reducer is min, not median.
        # head min is 100.0 but head median is 102.05, so this distinguishes them.
        samples = {
            "base": {"case": [100.0] * 20},
            "head": {"case": [104.1, 100.0] * 10},
        }

        rows, failures = BENCHMARKS.compare_benchmark("pde_perf", samples, 4.0, 10.0, 10, 2)

        self.assertAlmostEqual(rows[0]["base_ns"], 100.0)
        self.assertAlmostEqual(rows[0]["head_ns"], 100.0)
        self.assertEqual(rows[0]["round_delta_percent"], [0.0, 0.0])
        self.assertEqual(failures, [])

    @staticmethod
    def _generic_joint_samples():
        samples = {}
        for width in (5, 10, 16):
            for trades in (100, 1000):
                suffix = f" ({trades} IRS x N={width})"
                samples["Quote risk generic joint" + suffix] = [110.0] * 20
                samples["Quote risk generic joint node reference" + suffix] = [100.0] * 20
        return samples

    def test_generic_joint_overhead_does_not_fail_on_one_noisy_process(self):
        head = self._generic_joint_samples()
        head["Quote risk generic joint (100 IRS x N=5)"][12] = 120.978

        rows, failures = BENCHMARKS.generic_joint_overhead_checks(head, 10, 2)

        self.assertEqual(len(rows), 6)
        self.assertEqual(failures, [])
        self.assertTrue(all(row["passed"] for row in rows))

    def test_generic_joint_overhead_rejects_sustained_excess_in_both_rounds(self):
        head = self._generic_joint_samples()
        case = "Quote risk generic joint (100 IRS x N=5)"
        head[case] = [121.0] * 20

        rows, failures = BENCHMARKS.generic_joint_overhead_checks(head, 10, 2)

        self.assertEqual(len(failures), 1)
        self.assertIn(case, failures[0])
        self.assertIn("20", failures[0])
        self.assertEqual(sum(not row["passed"] for row in rows), 1)

    def test_generic_joint_overhead_requires_both_rounds_and_accepts_boundary(self):
        head = self._generic_joint_samples()
        head["Quote risk generic joint (100 IRS x N=5)"] = [121.0] * 10 + [119.0] * 10
        head["Quote risk generic joint (1000 IRS x N=5)"] = [120.0] * 20

        _, failures = BENCHMARKS.generic_joint_overhead_checks(head, 10, 2)

        self.assertEqual(failures, [])

    def test_generic_joint_overhead_rejects_missing_reference_and_incomplete_samples(self):
        for damage in ("missing", "partial", "zero", "negative", "nan", "infinity"):
            with self.subTest(damage=damage):
                head = self._generic_joint_samples()
                reference = "Quote risk generic joint node reference (100 IRS x N=5)"
                if damage == "missing":
                    del head[reference]
                elif damage == "partial":
                    head[reference].pop()
                elif damage == "zero":
                    head[reference][0] = 0.0
                elif damage == "negative":
                    head[reference][0] = -1.0
                else:
                    head[reference][0] = float("nan" if damage == "nan" else "inf")

                _, failures = BENCHMARKS.generic_joint_overhead_checks(head, 10, 2)

                self.assertEqual(len(failures), 1)
                self.assertIn(reference, failures[0])

    def test_generic_joint_overhead_gates_new_cases_without_a_base_binary(self):
        head = self._generic_joint_samples()
        head["Quote risk generic joint (100 IRS x N=5)"] = [121.0] * 20

        _, failures = BENCHMARKS.compare_benchmark(
            "rate_risk_perf", {"base": {}, "head": head}, 4.0, 10.0, 10, 2
        )

        self.assertEqual(len(failures), 1)

    def test_generic_joint_overhead_report_identifies_same_head_reference(self):
        rows, _ = BENCHMARKS.generic_joint_overhead_checks(self._generic_joint_samples(), 10, 2)

        report = BENCHMARKS.markdown_report({}, [], 10, 2, 4.0, None, 10.0, rows)

        self.assertIn("Head generic joint overhead", report)
        self.assertIn("Head node reference", report)
        self.assertIn("20.00%", report)

    def test_generic_joint_overhead_failure_reaches_cli_status_and_saved_evidence(self):
        head = self._generic_joint_samples()
        head["Quote risk generic joint (100 IRS x N=5)"] = [121.0] * 20
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            args = mock.Mock(
                output_dir=root / "results", samples=10, confirmation_rounds=2,
                threshold_percent=4.0, precise_slowdown_limit=10.0,
                base_root=root / "base", head_root=root / "head",
                benchmarks=["rate_risk_perf"], summary_file=root / "step-summary.md",
                retry_identical_binaries=False,
            )
            with mock.patch.object(BENCHMARKS, "parse_args", return_value=args), \
                    mock.patch.object(BENCHMARKS, "collect_samples", return_value={
                        "rate_risk_perf": {"base": head, "head": head},
                    }), mock.patch("sys.stdout", new_callable=io.StringIO):
                status = BENCHMARKS.main()

            self.assertEqual(status, 1)
            results = json.loads((args.output_dir / "results.json").read_text(encoding="utf-8"))
            self.assertEqual(len(results["generic_joint_overhead"]), 6)
            self.assertEqual(len(results["failures"]), 1)
            self.assertEqual(results["samples"]["rate_risk_perf"]["head"], head)
            report = (args.output_dir / "summary.md").read_text(encoding="utf-8")
            self.assertIn("+21.00%, +21.00%", report)
            self.assertEqual(args.summary_file.read_text(encoding="utf-8"), report)

    def test_validate_sample_counts_rejects_partial_case(self):
        sides = {
            "base": {"case": [100.0] * 9},
            "head": {"case": [100.0] * 10},
        }

        with self.assertRaises(RuntimeError):
            BENCHMARKS.validate_sample_counts("pde_perf", sides, 10)

    def test_benchmark_binary_rejects_name_outside_allowlist(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            build_root = Path(temporary_directory)

            with self.assertRaisesRegex(ValueError, "unsupported benchmark"):
                BENCHMARKS.benchmark_binary(build_root, "../../malicious")

    def test_benchmark_binary_rejects_path_escape(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            temporary_root = Path(temporary_directory)
            build_root = temporary_root / "build"
            outside_binary = temporary_root / "outside"
            outside_binary.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            outside_binary.chmod(0o755)
            expected_binary = build_root / "dal-cpp" / "benchmarks" / "pde_perf" / "pde_perf"
            expected_binary.parent.mkdir(parents=True)
            try:
                expected_binary.symlink_to(outside_binary)
            except OSError as error:
                self.skipTest(f"symbolic links are unavailable: {error}")

            with self.assertRaisesRegex(ValueError, "escapes build root"):
                BENCHMARKS.benchmark_binary(build_root, "pde_perf")

    @unittest.skipIf(os.name == "nt", "POSIX execute permission is not meaningful on Windows")
    def test_benchmark_binary_rejects_non_executable_file(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            build_root = Path(temporary_directory)
            self._create_benchmark_binary(build_root, mode=0o644)

            with self.assertRaisesRegex(PermissionError, "not executable"):
                BENCHMARKS.benchmark_binary(build_root, "pde_perf")

    def test_run_benchmark_uses_validated_path_without_a_shell(self):
        output = "Case 1.000 ms 900.000 us 1.100 ms 10\n"
        with tempfile.TemporaryDirectory() as temporary_directory:
            temporary_root = Path(temporary_directory)
            build_root = temporary_root / "build"
            binary = self._create_benchmark_binary(build_root)
            output_file = temporary_root / "output.txt"
            completed = mock.Mock(stdout=output, stderr="", returncode=0)

            with mock.patch.object(BENCHMARKS.subprocess, "run", return_value=completed) as run:
                values = BENCHMARKS.run_benchmark(build_root, "pde_perf", output_file)

            self.assertEqual(values, {"Case": 900_000.0})
            run.assert_called_once()
            self.assertEqual(run.call_args.args[0], [str(binary.resolve())])
            self.assertFalse(run.call_args.kwargs["shell"])
            self.assertEqual(run.call_args.kwargs["timeout"], BENCHMARKS.BENCHMARK_TIMEOUT_SECONDS)

    def test_run_benchmark_raises_and_writes_marker_on_timeout(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            temporary_root = Path(temporary_directory)
            build_root = temporary_root / "build"
            self._create_benchmark_binary(build_root)
            output_file = temporary_root / "output.txt"
            # TimeoutExpired is an exception ctor raised via a mock, not a subprocess call.
            exc = TimeoutExpired(  # nosemgrep
                cmd=["x"], timeout=BENCHMARKS.BENCHMARK_TIMEOUT_SECONDS
            )

            with mock.patch.object(BENCHMARKS.subprocess, "run", side_effect=exc):
                with self.assertRaisesRegex(RuntimeError, "exceeded"):
                    BENCHMARKS.run_benchmark(build_root, "pde_perf", output_file)

            self.assertIn("timed out", output_file.read_text(encoding="utf-8"))

    def test_rng_allows_precise_case_rename_and_checks_relative_cost(self):
        samples = {
            "base": {
                BENCHMARKS.FAST_SOBOL_CASE: [100.0] * 20,
                BENCHMARKS.OLD_PRECISE_SOBOL_CASE: [100.0] * 20,
            },
            "head": {
                BENCHMARKS.FAST_SOBOL_CASE: [102.0] * 20,
                BENCHMARKS.PRECISE_SOBOL_CASE: [900.0] * 20,
            },
        }

        rows, failures = BENCHMARKS.compare_benchmark("rng_perf", samples, 4.0, 10.0, 10, 2)

        self.assertEqual(len(rows), 2)
        self.assertFalse(rows[0]["gated"])
        self.assertAlmostEqual(rows[0]["delta_percent"], 800.0)
        self.assertEqual(failures, [])

    def test_rng_rejects_excessive_precise_opt_in_cost(self):
        head = {
            BENCHMARKS.FAST_SOBOL_CASE: 100.0,
            BENCHMARKS.PRECISE_SOBOL_CASE: 1_001.0,
        }

        failures = BENCHMARKS.check_precise_sobol_ratio(head, 10.0)

        self.assertEqual(len(failures), 1)

    def test_benchmark_case_differences_tolerates_head_only_new_coverage(self):
        base = {"case": 100.0}
        head = {"case": 100.0, "new case": 200.0}

        _, failures, new_coverage = BENCHMARKS.benchmark_case_differences("tape_perf", base, head)

        self.assertEqual(failures, [])
        self.assertEqual(new_coverage, ["new case"])

    def test_benchmark_case_differences_rejects_base_only_case(self):
        base = {"case": 100.0, "dropped case": 200.0}
        head = {"case": 100.0}

        _, failures, _ = BENCHMARKS.benchmark_case_differences("tape_perf", base, head)

        self.assertEqual(len(failures), 1)
        self.assertIn("dropped case", failures[0])

    def test_benchmark_case_differences_accepts_identical_case_sets(self):
        base = {"case": 100.0}
        head = {"case": 101.0}

        _, failures, new_coverage = BENCHMARKS.benchmark_case_differences("tape_perf", base, head)

        self.assertEqual(failures, [])
        self.assertEqual(new_coverage, [])

    def test_benchmark_case_differences_reports_new_coverage_alongside_base_only_failure(self):
        base = {"case": 100.0, "dropped case": 200.0}
        head = {"case": 100.0, "new case": 300.0}

        _, failures, new_coverage = BENCHMARKS.benchmark_case_differences("tape_perf", base, head)

        self.assertEqual(len(failures), 1)
        self.assertEqual(new_coverage, ["new case"])

    def test_benchmark_case_differences_migration_is_not_reported_as_new_coverage(self):
        base = {BENCHMARKS.OLD_PRECISE_SOBOL_CASE: 100.0}
        head = {BENCHMARKS.PRECISE_SOBOL_CASE: 900.0}

        migration_permitted, failures, new_coverage = BENCHMARKS.benchmark_case_differences("rng_perf", base, head)

        self.assertTrue(migration_permitted)
        self.assertEqual(failures, [])
        self.assertEqual(new_coverage, [])

    def test_compare_benchmark_reports_head_only_case_as_ungated_info_row(self):
        samples = {
            "base": {"case": [100.0] * 20},
            "head": {"case": [100.0] * 20, "new case": [200.0] * 20},
        }

        rows, failures = BENCHMARKS.compare_benchmark("tape_perf", samples, 4.0, 10.0, 10, 2)

        self.assertEqual(failures, [])
        info_rows = [row for row in rows if not row["gated"]]
        self.assertEqual(len(info_rows), 1)
        self.assertIn("new coverage", info_rows[0]["case"])
        self.assertEqual(BENCHMARKS.result_label(info_rows[0]), "info")
        self.assertIsNone(info_rows[0]["base_ns"])
        self.assertEqual(info_rows[0]["head_ns"], 200.0)

    def test_markdown_report_renders_new_coverage_row_without_base_value(self):
        comparisons = {"tape_perf": [BENCHMARKS.new_coverage_row("new case", 200.0)]}

        report = BENCHMARKS.markdown_report(comparisons, [], 10, 2, 4.0, None, 10.0)

        self.assertIn("new case (new coverage)", report)
        self.assertIn("info", report)

    def test_compare_benchmark_marks_missing_base_binary_as_not_gated(self):
        samples = {
            "base": {},
            "head": {"case": [100.0] * 20},
        }

        rows, failures = BENCHMARKS.compare_benchmark("pde_perf", samples, 4.0, 10.0, 10, 2)

        self.assertEqual(failures, [])
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["kind"], "not_gated_no_base")
        self.assertIn("not gated: no base binary", rows[0]["case"])
        self.assertEqual(BENCHMARKS.result_label(rows[0]), "info")
        self.assertIsNone(rows[0]["base_ns"])
        self.assertEqual(rows[0]["head_ns"], 100.0)

    def test_markdown_report_names_ungated_benchmarks_without_a_base_binary(self):
        comparisons = {"pde_perf": [BENCHMARKS.not_gated_no_base_row("case", 100.0)]}

        report = BENCHMARKS.markdown_report(comparisons, [], 10, 2, 4.0, None, 10.0)
        ungated = BENCHMARKS.not_gated_no_base_benchmarks(comparisons)

        self.assertEqual(ungated, ["pde_perf"])
        self.assertIn("not gated: no base binary", report)
        self.assertIn("pde_perf", report.split("Rows marked (not gated: no base binary)")[1])


if __name__ == "__main__":
    unittest.main()
