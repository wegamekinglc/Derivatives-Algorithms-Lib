"""Tests for the CI change classifier and workflow fast-path contract."""

import importlib.util
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import textwrap
import tomllib
import unittest
from pathlib import Path
from unittest import mock


SCRIPT = Path(__file__).resolve().parents[1] / "classify_ci_changes.py"
SPEC = importlib.util.spec_from_file_location("classify_ci_changes", SCRIPT)
CLASSIFIER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CLASSIFIER)


class ClassifyCiChangesTest(unittest.TestCase):
    def test_markdown_and_document_assets_are_docs_only(self):
        self.assertTrue(
            CLASSIFIER.docs_only(
                (
                    "README.md",
                    "CHANGELOG.md",
                    "docs/introduction.md",
                    "docs/images/runtime.svg",
                    "examples/README.md",
                    "LICENSE",
                    "NOTICE",
                )
            )
        )

    def test_source_or_configuration_change_requires_full_ci(self):
        for paths in (
            ("docs/introduction.md", "dal-cpp/dal/math/matrix/matrix.cpp"),
            (".github/workflows/cmake-linux.yml",),
            ("CMakeLists.txt",),
            (".codex/agents/dal-tester.toml",),
        ):
            with self.subTest(paths=paths):
                self.assertFalse(CLASSIFIER.docs_only(paths))

    def test_empty_or_noncanonical_change_set_requires_full_ci(self):
        for paths in ((), ("../README.md",), ("docs/../CMakeLists.txt",)):
            with self.subTest(paths=paths):
                self.assertFalse(CLASSIFIER.docs_only(paths))

    @mock.patch.object(CLASSIFIER.subprocess, "run")
    def test_changed_paths_uses_nul_safe_fail_closed_git_diff(self, run):
        run.return_value = mock.Mock(stdout=b"src/lib.cpp\0docs/lib.md\0")

        self.assertEqual(
            CLASSIFIER.changed_paths("base", "head"),
            ("src/lib.cpp", "docs/lib.md"),
        )
        run.assert_called_once_with(
            (
                "git",
                "diff",
                "--no-renames",
                "--name-only",
                "-z",
                "base",
                "head",
                "--",
            ),
            cwd=CLASSIFIER.ROOT,
            check=True,
            capture_output=True,
        )

    @mock.patch.object(CLASSIFIER.subprocess, "run")
    def test_zero_push_base_requires_full_ci(self, run):
        self.assertEqual(CLASSIFIER.changed_paths("0" * 40, "head"), ())
        run.assert_not_called()

    @mock.patch.object(CLASSIFIER, "changed_paths")
    def test_main_appends_lowercase_github_output(self, changed_paths):
        changed_paths.return_value = ("docs/introduction.md",)
        with tempfile.TemporaryDirectory() as temporary_directory:
            output = Path(temporary_directory) / "github-output"

            CLASSIFIER.main(
                (
                    "--base",
                    "base",
                    "--head",
                    "head",
                    "--github-output",
                    str(output),
                )
            )

            self.assertEqual(
                output.read_text(encoding="utf-8"),
                "docs_only=true\n",
            )

    @mock.patch.object(CLASSIFIER, "changed_paths")
    def test_diff_failure_falls_back_to_full_ci(self, changed_paths):
        changed_paths.side_effect = CLASSIFIER.subprocess.CalledProcessError(
            128, ("git", "diff")
        )
        with tempfile.TemporaryDirectory() as temporary_directory:
            output = Path(temporary_directory) / "github-output"

            CLASSIFIER.main(
                (
                    "--base",
                    "missing-base",
                    "--head",
                    "head",
                    "--github-output",
                    str(output),
                )
            )

            self.assertEqual(
                output.read_text(encoding="utf-8"),
                "docs_only=false\n",
            )


class CiWorkflowFastPathTest(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[3]

    @staticmethod
    def job(workflow, job_id):
        marker = f"  {job_id}:\n"
        start = workflow.index(marker) + len(marker)
        remainder = workflow[start:]
        next_job = remainder.find("\n  ")
        while next_job >= 0:
            candidate = remainder[next_job + 3 :].split("\n", 1)[0]
            if candidate.endswith(":") and " " not in candidate:
                return remainder[:next_job]
            next_job = remainder.find("\n  ", next_job + 3)
        return remainder

    def workflow(self, name):
        return (self.ROOT / ".github" / "workflows" / name).read_text(
            encoding="utf-8"
        )

    def test_native_only_matrix_retains_required_compilers_and_coverage(self):
        matrix = self.job(self.workflow("cmake-linux.yml"), "define-matrix")
        script = textwrap.dedent(matrix.split('          event = sys.argv[1]', 1)[1].split('          PYEOF', 1)[0])
        script = "import json\nimport sys\nevent = sys.argv[1]\n" + script.lstrip("\n")
        expected = {
            "pull_request": {"gcc-13", "gcc-14", "gcc-15", "clang-18", "clang-19", "clang-20"},
            "push": {"gcc-14", "clang-20"},
        }
        for event, compilers in expected.items():
            with self.subTest(event=event):
                result = subprocess.run(["python", "-", event], executable=sys.executable, input=script,
                                        capture_output=True, text=True, check=True)
                legs = json.loads(result.stdout.strip().removeprefix("matrix="))["include"]
                self.assertEqual({leg["compiler"] for leg in legs}, compilers)
                self.assertEqual(len(legs), len(compilers))
                self.assertTrue(all(leg["aad-backend"] == "aadet" for leg in legs))
                self.assertEqual([leg["compiler"] for leg in legs if leg["coverage"]], ["gcc-14"])
                for leg in legs:
                    self.assertEqual(leg["save-cache"], event == "push" or leg["compiler"] not in expected["push"])

    def test_gcc15_uses_the_runner_toolchain_without_launchpad(self):
        build = self.job(self.workflow("cmake-linux.yml"), "build")
        self.assertIn("runs-on: ${{ matrix.compiler == 'gcc-15' && 'ubuntu-26.04' || 'ubuntu-latest' }}", build)
        self.assertIn("CXXFLAGS: ${{ matrix.compiler == 'gcc-15' && '-O2 -march=x86-64 -mtune=generic' || '-O2' }}", build)
        self.assertNotIn("add-apt-repository", build)
        self.assertNotIn("ubuntu-toolchain-r", build)
        self.assertEqual(build.count("CXXFLAGS:"), 1)

    def test_shared_compiler_caches_are_published_by_push_only(self):
        for platform, jobs in (
            ("linux", ("build-extended", "warning-clean", "core-only-examples", "sanitizers")),
            ("windows", ("build",)),
        ):
            workflow = self.workflow(f"cmake-{platform}.yml")
            for job in jobs:
                with self.subTest(platform=platform, job=job):
                    setup = self.job(workflow, job).split("- name: Setup ccache", 1)[1].split("- name:", 1)[0]
                    self.assertIn("save: ${{ github.event_name == 'push' }}", setup)
                    self.assertIn("evict-old-files: job", setup)

        build = self.job(self.workflow("cmake-linux.yml"), "build")
        self.assertIn("save: ${{ matrix.save-cache }}", build)
        for step in ("Setup ccache", "Enable ccache launcher"):
            self.assertIn(f"- name: {step}\n        if: matrix.coverage == false", build)

    def test_diagnostic_cache_restore_prefixes_do_not_overlap(self):
        for platform, job_id, field in (("linux", "sanitizers", "slug"), ("windows", "build", "aad-backend")):
            with self.subTest(platform=platform):
                job = self.job(self.workflow(f"cmake-{platform}.yml"), job_id)
                variants = re.findall(rf"^ +{field}: \[?([\w-]+)", job, re.MULTILINE)
                self.assertGreater(len(variants), 1)
                key = re.search(r"^ +key: (.+)$", job, re.MULTILINE).group(1)
                # The action appends a hyphen and a timestamp to every saved key.
                prefixes = [key.replace("${{ matrix." + field + " }}", variant) + "-" for variant in variants]
                for prefix in prefixes:
                    self.assertEqual([item for item in prefixes if item.startswith(prefix)], [prefix])

    def test_external_backend_jobs_and_gate_references_are_removed(self):
        for name in ("cmake-linux.yml", "cmake-windows.yml"):
            workflow = self.workflow(name)
            for backend in ("xad", "codipack", "adept"):
                with self.subTest(workflow=name, backend=backend):
                    self.assertNotIn(backend, workflow.lower())

    def test_benchmarks_are_not_part_of_pull_request_or_push_ci(self):
        for name, gate_id in (
            ("cmake-linux.yml", "linux-gate"),
            ("cmake-windows.yml", "windows-gate"),
        ):
            with self.subTest(name=name):
                workflow = self.workflow(name)
                self.assertNotIn("  benchmark:\n", workflow)
                self.assertNotIn("benchmark_needed", workflow)
                self.assertNotIn("needs.benchmark", self.job(workflow, gate_id))

    def test_scheduled_benchmarks_keep_both_platforms_and_artifacts(self):
        workflow = self.workflow("benchmarks.yml")
        self.assertIn("cron: '0 6,18 * * *'", workflow)
        self.assertIn("timezone: Asia/Shanghai", workflow)
        self.assertIn("workflow_dispatch:", workflow)
        self.assertNotIn("pull_request:", workflow)
        self.assertNotIn("  push:\n", workflow)

        linux = self.job(workflow, "linux")
        windows = self.job(workflow, "windows")
        self.assertIn("check_python_benchmark_regressions.py", linux)
        self.assertIn("check_benchmark_regressions.py", linux)
        self.assertIn("run_comparisons.py", linux)
        self.assertIn("repository: infineco/quant-finance-library", linux)
        self.assertIn("ref: 514ffe83b9ef8be0a29578c6f190b390267facf7", linux)
        self.assertIn("dotnet-version: '8.0.426'", linux)
        self.assertIn("prepare_infine.py", linux)
        self.assertIn("--infine-build", linux)
        self.assertIn("run_native_queries.py", linux)
        native_comparison = linux.split("run_native_queries.py", 1)[1].split("- name:", 1)[0]
        self.assertIn('--summary-file "$GITHUB_STEP_SUMMARY"', native_comparison)
        self.assertIn("--quantlib-source benchmark-results/quantlib-source", linux)
        self.assertIn("--quantlib-build-root benchmark-results/quantlib-build", linux)
        self.assertIn("repository: lballabio/QuantLib", linux)
        self.assertIn("ref: 6b57206e04598f092efee66e3b367efc84771995", linux)
        self.assertIn("DAL_CPP_BUILD_NATIVE_COMPARISONS=ON", linux)
        self.assertIn("benchmark-results/native-curve-suite", linux)
        self.assertIn("run_benchmarks.py", windows)
        self.assertIn("--build-root build/Release-windows", windows)
        self.assertIn("fetch-depth: 2", windows)
        self.assertIn("actions/upload-artifact@", linux)
        self.assertIn("actions/upload-artifact@", windows)
        self.assertNotIn("  report:\n", workflow)
        self.assertNotIn("BENCHMARK_SMTP", workflow)

    def test_linux_benchmarks_install_the_python_build_pin_before_both_builds(self):
        with (self.ROOT / "dal-python/pyproject.toml").open("rb") as project:
            requires = tomllib.load(project)["build-system"]["requires"]
        pybind11 = next(req for req in requires if req.startswith("pybind11=="))

        linux = self.job(self.workflow("benchmarks.yml"), "linux")
        setup = linux.split("- name: Set up benchmark Python", 1)[1].split("- name:", 1)[0]
        install = next(line for line in setup.splitlines() if line.strip().startswith("uv pip install "))
        self.assertIn(pybind11, shlex.split(install, comments=True))
        for side in ("head", "base"):
            build = f"- name: Build {side} benchmarks"
            self.assertLess(linux.index(setup), linux.index(build))
            step = linux.split(build, 1)[1].split("- name:", 1)[0]
            self.assertIn('-DPython3_EXECUTABLE="$(command -v python3)"', step)

    def test_native_comparison_builds_respect_linux_parallel_limit(self):
        linux = self.job(self.workflow("benchmarks.yml"), "linux")
        native_builds = linux.split("- name: Build native QuantLib and DAL comparison workers", 1)[1].split("- name:", 1)[0]
        commands = re.findall(r"cmake --build .*?(?=\n          [^ ]|\Z)", native_builds, re.S)
        self.assertEqual(len(commands), 2)
        for command in commands:
            with self.subTest(command=command):
                self.assertIn('--parallel "$CMAKE_BUILD_PARALLEL_LEVEL"', command)

    def test_benchmark_compiler_cache_is_private_to_portable_comparison_workers(self):
        workflow = self.workflow("benchmarks.yml")
        workers = self.job(workflow, "linux").split(
            "- name: Build native QuantLib and DAL comparison workers", 1
        )[1].split("- name:", 1)[0]
        self.assertIn('mktemp -d "$RUNNER_TEMP/', workers)
        self.assertIn('ccache;cache_dir=$worker_cache;compiler_check=content;direct_mode=false', workers)
        self.assertEqual(workers.count('-DCMAKE_CXX_COMPILER_LAUNCHER="$launcher"'), 2)
        self.assertNotIn("CMAKE_CXX_COMPILER_LAUNCHER", workflow.replace(workers, ""))
        self.assertNotIn("ccache-action@", workflow)
        self.assertNotIn("actions/cache@", workflow)

    def test_workflows_classify_with_full_history(self):
        for name in ("cmake-linux.yml", "cmake-windows.yml"):
            with self.subTest(name=name):
                workflow = self.workflow(name)
                self.assertIn(
                    "on:\n  pull_request:\n  push:\n    branches:\n      - master\n",
                    workflow,
                )
                changes = self.job(workflow, "changes")
                self.assertIn("name: Classify changes", changes)
                self.assertIn("fetch-depth: 0", changes)
                self.assertIn("classify_ci_changes.py", changes)
                self.assertIn(
                    "docs_only: ${{ steps.classify.outputs.docs_only }}", changes
                )

    def test_release_workflow_runs_only_for_release_tags(self):
        workflow = self.workflow("dal-python-release.yml")
        self.assertIn("on:\n  push:\n    tags:\n      - dal-python-v*\n", workflow)
        self.assertNotIn("  pull_request:", workflow)
        self.assertNotIn("  workflow_dispatch:", workflow)

    def test_pull_requests_build_and_test_python_wheels_outside_release(self):
        workflow = self.workflow("dal-python-ci.yml")
        self.assertIn("on:\n  pull_request:\n    paths:\n", workflow)
        for component in ("dal-python", "dal-cpp", "dal-public"):
            self.assertIn(f"      - {component}/**\n", workflow)
            for suffix in ("md", "mdx", "rst"):
                self.assertIn(f"      - '!{component}/**/*.{suffix}'\n", workflow)
        self.assertIn("      - .github/workflows/dal-python-ci.yml\n", workflow)
        self.assertNotIn("gh-action-pypi-publish", workflow)
        wheels = self.job(workflow, "wheels")
        self.assertIn("CIBW_BUILD: cp39-* cp314-*", wheels)
        self.assertIn("CXXFLAGS: ${{ runner.os == 'Windows' && '/MP4' || env.CXXFLAGS }}", wheels)
        for platform in ("linux-x86_64", "windows-amd64", "macos-x86_64", "macos-arm64"):
            self.assertIn(f"platform: {platform}", wheels)
        self.assertIn("pypa/cibuildwheel@", wheels)
        self.assertIn("if: matrix.platform == 'linux-x86_64'", wheels)
        self.assertIn(".github/scripts/tests/test_python_helpers.py -v", wheels)
        self.assertIn("smoke_installed_wheel.py", wheels)
        verify = self.job(workflow, "verify")
        self.assertIn("needs: wheels", verify)
        self.assertIn("--expected-python cp39,cp314", verify)
        self.assertIn("verify_release.py", verify)

    def test_linux_fast_path_preserves_docs_and_stable_gate(self):
        workflow = self.workflow("cmake-linux.yml")
        heavy_jobs = (
            "define-matrix",
            "build",
            "build-extended",
            "warning-clean",
            "sanitizers",
        )
        for job_id in heavy_jobs:
            with self.subTest(job_id=job_id):
                job = self.job(workflow, job_id)
                self.assertIn("changes", job)
                self.assertIn("needs.changes.outputs.docs_only != 'true'", job)

        documentation = self.job(workflow, "documentation")
        self.assertIn("needs: changes", documentation)
        self.assertNotIn("needs.changes.outputs.docs_only", documentation)

        gate = self.job(workflow, "linux-gate")
        self.assertIn("name: Linux CI gate", gate)
        self.assertIn("if: always()", gate)
        self.assertIn('test "$CHANGES_RESULT" = success', gate)
        self.assertIn('test "$DOCS_RESULT" = success', gate)
        self.assertIn('if [ "$DOCS_ONLY" = true ]; then', gate)
        for job_id in heavy_jobs:
            with self.subTest(gate_dependency=job_id):
                self.assertIn(f"needs.{job_id}.result", gate)

    def test_windows_fast_path_preserves_stable_gate(self):
        workflow = self.workflow("cmake-windows.yml")
        heavy_jobs = ("build", "build-script")
        for job_id in heavy_jobs:
            with self.subTest(job_id=job_id):
                job = self.job(workflow, job_id)
                self.assertIn("needs: changes", job)
                self.assertIn("needs.changes.outputs.docs_only != 'true'", job)

        gate = self.job(workflow, "windows-gate")
        self.assertIn("name: Windows CI gate", gate)
        self.assertIn("if: always()", gate)
        self.assertIn('test "$CHANGES_RESULT" = success', gate)
        self.assertIn('if [ "$DOCS_ONLY" = true ]; then', gate)
        for job_id in heavy_jobs:
            with self.subTest(gate_dependency=job_id):
                self.assertIn(f"needs.{job_id}.result", gate)

    def test_benchmark_jobs_persist_environment_and_results(self):
        workflow = self.workflow("benchmarks.yml")
        for job_id, engine in (("linux", "jit"), ("windows", "aadet")):
            with self.subTest(job_id=job_id):
                benchmark = self.job(workflow, job_id)
                self.assertIn("write_benchmark_metadata.py", benchmark)
                self.assertIn("--head-sha", benchmark)
                self.assertIn("--base-sha", benchmark)
                self.assertIn(f"--aad-backend {engine}", benchmark)
                self.assertIn("--threads 4", benchmark)
                self.assertIn("actions/upload-artifact@", benchmark)
                self.assertIn("if: always()", benchmark)
                self.assertIn("path: benchmark-results", benchmark)
                self.assertIn("retention-days: 30", benchmark)

        linux_benchmark = self.job(workflow, "linux")
        self.assertIn("run_benchmarks.py", linux_benchmark)
        self.assertIn("--resource-usage", linux_benchmark)
        self.assertNotIn("--resource-usage", self.job(workflow, "windows"))

    def run_gate(self, platform, results, docs_only=False):
        gate = self.job(self.workflow(f"cmake-{platform}.yml"), f"{platform}-gate")
        bindings = re.findall(r"^      (\w+): \$\{\{ needs\.([\w-]+)\.result \}\}$", gate, re.MULTILINE)
        environment = {
            "PATH": os.environ.get("PATH", ""),
            "DOCS_ONLY": str(docs_only).lower(),
        }
        environment.update({name: results.get(job, "") for name, job in bindings})
        script = textwrap.dedent(gate.split("        run: |\n", 1)[1])
        return subprocess.run(
            ["bash", "--noprofile", "--norc", "-e", "-o", "pipefail", "-c", script],
            env=environment,
            capture_output=True,
            text=True,
            check=False,
        ).returncode

    @unittest.skipIf(sys.platform == "win32" or not shutil.which("bash"), "CI gates execute on Linux with bash")
    def test_gate_shell_requires_success_for_every_required_job(self):
        required_jobs = {
            "linux": ("changes", "documentation", "define-matrix", "build",
                      "build-extended", "warning-clean", "core-only-examples", "sanitizers"),
            "windows": ("changes", "build", "build-script"),
        }
        for platform, jobs in required_jobs.items():
            success = dict.fromkeys(jobs, "success")
            with self.subTest(platform=platform, result="success"):
                self.assertEqual(self.run_gate(platform, success), 0)
            for job in jobs:
                for result in ("failure", "cancelled", "skipped", "running", ""):
                    with self.subTest(platform=platform, job=job, result=result):
                        self.assertNotEqual(self.run_gate(platform, {**success, job: result}), 0)

    @unittest.skipIf(sys.platform == "win32" or not shutil.which("bash"), "CI gates execute on Linux with bash")
    def test_gate_shell_docs_only_accepts_skipped_builds_and_checks_documentation(self):
        for platform in ("linux", "windows"):
            results = dict.fromkeys(("define-matrix", "build",
                                     "build-extended", "warning-clean", "core-only-examples", "sanitizers",
                                     "build-script"), "skipped")
            required = ("changes", "documentation") if platform == "linux" else ("changes",)
            results.update(dict.fromkeys(required, "success"))
            with self.subTest(platform=platform):
                self.assertEqual(self.run_gate(platform, results, docs_only=True), 0)
                self.assertNotEqual(self.run_gate(platform, results), 0)
            for job in required:
                for result in ("failure", "cancelled", "skipped", "running", ""):
                    with self.subTest(platform=platform, job=job, result=result):
                        self.assertNotEqual(self.run_gate(platform, {**results, job: result}, docs_only=True), 0)

    def test_scheduled_linux_benchmark_compares_with_previous_master_commit(self):
        benchmark = self.job(self.workflow("benchmarks.yml"), "linux")

        self.assertIn('git rev-parse HEAD^1', benchmark)
        self.assertIn("ref: ${{ env.BASE_SHA }}", benchmark)


if __name__ == "__main__":
    unittest.main()
