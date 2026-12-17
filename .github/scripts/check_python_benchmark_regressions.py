#!/usr/bin/env python3
"""Compare Python benchmark cases on independent DAL build roots."""

import argparse
import hashlib
import json
import math
import os
import subprocess
import sys
from fractions import Fraction
from pathlib import Path

TIMEOUT_SECONDS = 600
ROOT = Path(__file__).resolve().parents[2]
WORKER = Path(__file__).with_name("python_benchmark_worker.py")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate_case(row):
    require(isinstance(row, dict), "benchmark case must be an object")
    name = row["name"]
    require(row.get("status") == "passed", f"failed case: {name}")
    samples = row.get("samples_ns", [])
    require(len(samples) == 1, f"incomplete samples: {name}")
    value = samples[0]
    require(
        type(value) in (int, float) and math.isfinite(value) and value > 0,
        f"invalid duration: {name}",
    )
    require(row.get("min_ns") == value, f"minimum differs from raw sample: {name}")
    require(row["workload"].get("profile") == "full", f"non-full workload: {name}")
    return value


def validate_environment(environment):
    require(isinstance(environment, dict), "benchmark environment must be an object")
    require(
        bool(environment.get("suite_sha256"))
        and bool(environment.get("native_sha256")),
        "missing source/module hashes",
    )
    require(
        bool(environment.get("python"))
        and bool(environment.get("thread_environment", {}).get("DAL_NUM_THREADS")),
        "missing Python or native thread configuration",
    )


def validate_report(report):
    require(isinstance(report, dict), "benchmark report must be an object")
    require(
        report.get("schema") == "dal.python-benchmarks/1",
        "unknown Python benchmark schema",
    )
    require(
        report.get("status") == "passed" and report.get("profile") == "full",
        "failed, incomplete or smoke benchmark report",
    )
    require(
        report.get("samples") == 1 and report.get("warmups") == 2,
        "expected one measured sample and two warmups per process",
    )
    rows = report.get("results", [])
    require(isinstance(rows, list) and bool(rows), "no Python benchmark cases")
    values, descriptions = {}, {}
    for row in rows:
        value = validate_case(row)
        name = row["name"]
        require(name not in values, f"duplicate case: {name}")
        values[name] = value
        descriptions[name] = {
            key: row[key] for key in ("name", "cpp_target", "workload")
        }
    validate_environment(report["environment"])
    return values, descriptions


def removed_cases(base_inventory, head_inventory):
    base = {case["name"] for case in base_inventory}
    head = {case["name"] for case in head_inventory}
    require(bool(base) and bool(head), "empty benchmark inventory")
    require(
        len(base) == len(base_inventory) and len(head) == len(head_inventory),
        "duplicate inventory cases",
    )
    return sorted(base - head)


def select_inventory(inventory, names):
    if not names:
        return inventory
    requested = set(names)
    require(len(requested) == len(names), "duplicate benchmark case selection")
    missing = requested.difference(row["name"] for row in inventory)
    require(not missing, f"unknown benchmark cases: {sorted(missing)}")
    return [row for row in inventory if row["name"] in requested]


def run_worker(suite, package, output, inventory=False, *, aa_diagnostic=False, cases=()):
    output.mkdir(parents=True, exist_ok=True)
    path = output / ("inventory.json" if inventory else "results.json")
    path.unlink(missing_ok=True)
    command = [
        sys.executable,
        "-s",
        str(WORKER),
        "--suite",
        str(suite.resolve()),
        "--package",
        str(package.resolve()),
        "--output",
        str(output.resolve()),
    ]
    if inventory:
        command.append("--inventory")
    for name in cases:
        command.extend(["--case", name])
    if aa_diagnostic:
        command.append("--aa-diagnostic")
    environment = os.environ.copy()
    environment["PYTHONPATH"] = ""
    environment["PYTHONNOUSERSITE"] = "1"
    environment.setdefault("DAL_NUM_THREADS", "4")
    execute_worker(command, output, environment)
    report = json.loads(path.read_text(encoding="utf-8"))
    if not inventory:
        validate_report(report)
        native = Path(report["environment"]["native_module"]).resolve()
        require(
            native.is_relative_to(package.resolve() / "dal"),
            "reported native module is outside selected build",
        )
        require(
            hashlib.sha256(native.read_bytes()).hexdigest()
            == report["environment"]["native_sha256"],
            "reported native module hash changed",
        )
    return report


def execute_worker(command, output, environment):
    try:
        # The interpreter and worker are fixed by this process; paths are separate
        # arguments and no shell interprets them, as in the native benchmark gate.
        completed = subprocess.run(  # nosemgrep
            command,
            cwd=output,
            env=environment,
            shell=False,
            capture_output=True,
            text=True,
            check=False,
            timeout=TIMEOUT_SECONDS,
        )
    except subprocess.TimeoutExpired as error:
        (output / "worker.log").write_text(
            f"worker timed out after {TIMEOUT_SECONDS}s\n{error.stdout or ''}\n{error.stderr or ''}\n",
            encoding="utf-8",
        )
        raise RuntimeError(
            f"Python benchmark worker timed out; see {output}"
        ) from error
    (output / "worker.log").write_text(
        completed.stdout + completed.stderr, encoding="utf-8"
    )
    if completed.returncode:
        raise RuntimeError(
            f"Python benchmark worker exited {completed.returncode}; see {output}"
        )


def collect(suite, packages, sample_count, output, **worker_options):
    collected = {"base": [], "head": []}
    for sample in range(sample_count):
        order = ("base", "head") if sample % 2 == 0 else ("head", "base")
        for side in order:
            print(
                f"Python gate: process {sample + 1}/{sample_count} {side}", flush=True
            )
            result = run_worker(
                suite, packages[side], output / "raw" / f"{sample + 1:02d}-{side}",
                **worker_options,
            )
            collected[side].append(result)
    return collected


def comparable_samples(base, head):
    baseline_environment = base[0]["environment"]
    _, expected = validate_report(base[0])
    values = {"base": {}, "head": {}}
    for side, reports in (("base", base), ("head", head)):
        first = reports[0]["environment"]
        for report in reports:
            samples, descriptions = validate_report(report)
            require(
                descriptions == expected,
                "case inventory or workload differs between processes/sides",
            )
            environment = report["environment"]
            require(
                environment["native_sha256"] == first["native_sha256"],
                f"{side} native binary changed during sampling",
            )
            for key in ("suite_sha256", "python", "thread_environment"):
                require(
                    environment.get(key) == baseline_environment.get(key),
                    f"incomparable {key} between processes/sides",
                )
            for name, duration in samples.items():
                values[side].setdefault(name, []).append(duration)
    return values


def validated_samples(base, head, samples, rounds):
    require(len(base) == len(head) == samples * rounds, "incomplete process samples")
    require(samples > 0 and rounds > 0, "empty sampling schedule")
    return comparable_samples(base, head)


def validate_aa_package_sources(collected):
    expected = collected["base"][0]["environment"].get("dal_package_sha256")
    for side in ("base", "head"):
        for sample, report in enumerate(collected[side], start=1):
            sources = report["environment"].get("dal_package_sha256")
            require(
                isinstance(sources, dict) and "__init__.py" in sources,
                f"A/A diagnostic missing DAL Python package sources for {side} sample {sample}",
            )
            if sources != expected:
                differences = sorted(
                    path for path in sources.keys() | expected.keys()
                    if sources.get(path) != expected.get(path)
                )
                raise ValueError(
                    f"A/A diagnostic requires identical DAL Python package sources; "
                    f"{side} sample {sample} differs from base sample 1 in {', '.join(differences)}"
                )


def evaluate(base, head, samples, rounds, threshold):
    values = validated_samples(base, head, samples, rounds)
    return evaluate_samples(values["base"], values["head"], samples, rounds, threshold)


def exceeds_threshold(base_ns, head_ns, threshold_factor):
    return Fraction(str(head_ns)) > threshold_factor * Fraction(str(base_ns))


def round_evidence(base_values, head_values, samples, rounds, threshold_factor):
    round_minima = [
        (
            min(base_values[i * samples : (i + 1) * samples]),
            min(head_values[i * samples : (i + 1) * samples]),
        )
        for i in range(rounds)
    ]
    deltas = [100 * (h - b) / b for b, h in round_minima]
    # A minimum from each side can come from different load conditions. Require
    # the slowdown in the interleaved process pairs as well as both minima.
    paired_exceedances = [
        sum(
            exceeds_threshold(base_values[i], head_values[i], threshold_factor)
            for i in range(start, start + samples)
        )
        for start in range(0, samples * rounds, samples)
    ]
    return round_minima, deltas, paired_exceedances


def format_regression_failure(name, threshold, deltas, paired_exceedances, samples):
    return (
        f"{name}: every confirmation round exceeds +{threshold:g}% "
        f"({', '.join(f'{x:+.2f}%' for x in deltas)}); "
        f"paired support {', '.join(str(count) for count in paired_exceedances)}/{samples}"
    )


def evaluate_samples(base, head, samples, rounds, threshold):
    rows, failures = [], []
    required_pairs = (9 * samples + 9) // 10
    # Use exact decimal ratios so equality survives the strict comparison.
    threshold_factor = 1 + Fraction(str(threshold)) / 100
    for name in sorted(base):
        base_values, head_values = base[name], head[name]
        round_minima, deltas, paired_exceedances = round_evidence(
            base_values, head_values, samples, rounds, threshold_factor
        )
        minima_exceed = all(exceeds_threshold(b, h, threshold_factor) for b, h in round_minima)
        confirmed = minima_exceed and all(
            count >= required_pairs for count in paired_exceedances
        )
        rows.append(
            {
                "case": name,
                "base_ns": min(base_values),
                "head_ns": min(head_values),
                "round_delta_percent": deltas,
                "round_minima_ns": round_minima,
                "round_paired_exceedances": paired_exceedances,
                "required_paired_exceedances": required_pairs,
                "unconfirmed": minima_exceed and not confirmed,
                "passed": not confirmed,
            }
        )
        if confirmed:
            failures.append(
                format_regression_failure(name, threshold, deltas, paired_exceedances, samples)
            )
    return rows, failures


def aa_warnings(values, samples, rounds, threshold):
    warnings = []
    for faster, slower in (("base", "head"), ("head", "base")):
        rows, _ = evaluate_samples(
            values[faster], values[slower], samples, rounds, threshold
        )
        for row in rows:
            if row["passed"]:
                continue
            # Write minima in workflow base/head order in both directions.
            minima = [
                (fast, slow) if slower == "head" else (slow, fast)
                for fast, slow in row["round_minima_ns"]
            ]
            warnings.append(
                {
                    "case": row["case"],
                    "slower_arm": slower,
                    "round_minima_ns": minima,
                    "round_delta_percent": row["round_delta_percent"],
                    "round_paired_exceedances": row["round_paired_exceedances"],
                    "required_paired_exceedances": row["required_paired_exceedances"],
                }
            )
    return sorted(warnings, key=lambda row: row["case"])


def build_configuration(build, source):
    cache = {}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if "=" in line and not line.startswith(("#", "//")):
            key, value = line.split("=", 1)
            cache[key.split(":", 1)[0]] = value
    require(cache.get("CMAKE_BUILD_TYPE") == "Release", f"not a Release build: {build}")
    require(
        cache.get("DAL_BUILD_PYTHON", "").upper() == "ON", f"Python disabled: {build}"
    )
    require(
        Path(cache["CMAKE_HOME_DIRECTORY"]).resolve() == source.resolve(),
        f"build/source mismatch: {build}",
    )
    return {
        key: value
        for key, value in cache.items()
        if key.startswith(("DAL_USE_", "CMAKE_CXX_FLAGS", "DAL_ENABLE_NATIVE_ARCH"))
        or key
        in (
            "CMAKE_BUILD_TYPE",
            "CMAKE_CXX_COMPILER",
            "BUILD_SHARED_LIBS",
            "Python3_EXECUTABLE",
        )
    }


# Only keys present in both caches are compared: a PR that adds or removes a
# CMake option leaves the key absent on the other side, where it is treated as
# carrying that side's default - failing closed on the full dicts would reject
# any PR introducing an option. Genuinely changed values of common keys still
# fail the pairing.
def configuration_drift(base, head):
    return {
        key: (base[key], head[key])
        for key in base.keys() & head.keys()
        if base[key] != head[key]
    }


def source_sha(source):
    return subprocess.run(
        ["git", "-C", str(source), "rev-parse", "HEAD"],
        capture_output=True,
        text=True,
        check=True,
        timeout=10,
    ).stdout.strip()


def format_round_changes(row, samples):
    changes = ", ".join(f"{value:+.2f}%" for value in row["round_delta_percent"])
    support = ", ".join(
        f"{count}/{samples}" for count in row["round_paired_exceedances"]
    )
    return changes, support


def scope_description(result):
    if result.get("selected_cases"):
        return "Full workloads for selected cases only: " + ", ".join(result["selected_cases"])
    return "Both native builds run the same head benchmark suite at full scale. Every current case is compared, including on first introduction."


def gate_summary_lines(result):
    lines = [
        "## Python interface performance regression gate",
        "",
        f"Status: **{result['status']}**.",
        "",
        f"Unconfirmed minimum-only signals: {sum(row.get('unconfirmed', False) for row in result.get('comparisons', []))}.",
        "",
        f"{result['rounds']} rounds x {result['samples']} interleaved processes per side; best-of-N, strict +{result['threshold_percent']:g}% in every round, confirmed by at least 90% of process pairs per round.",
        "",
        scope_description(result),
        "",
        *(
            [
                "A byte-identical native-module retry was attempted. Initial failure evidence is retained in `initial-*`; retry raw outputs are under `retry/`."
            ]
            if result.get("retried_identical_binaries")
            else []
        ),
        "| Case | Base min (ms) | Head min (ms) | Round changes | Paired support | Result |",
        "|---|---:|---:|---|---|---|",
    ]
    for row in result.get("comparisons", []):
        changes, support = format_round_changes(row, result["samples"])
        verdict = (
            "FAIL"
            if not row["passed"]
            else "unconfirmed" if row["unconfirmed"] else "pass"
        )
        lines.append(
            f"| {row['case']} | {row['base_ns'] / 1e6:.6f} | {row['head_ns'] / 1e6:.6f} | {changes} | {support} | {verdict} |"
        )
    return lines


def aa_summary_lines(result):
    warnings = result["aa_warnings"]
    lines = [
        "## Python A/A timing diagnostic",
        "",
        f"Status: **{result['status']}**.",
        "",
        f"{result['rounds']} rounds x {result['samples']} interleaved processes per arm; best-of-N, strict +{result['threshold_percent']:g}% in every round, confirmed by at least 90% of process pairs per round.",
        "",
        f"Timing imbalance warnings: {len(warnings)}.",
        scope_description(result),
        "",
    ]
    if warnings:
        lines.extend(
            [
                "Round slowdowns are relative to the faster arm.",
                "",
                "| Case | Slower arm | Base round minima (ms) | Head round minima (ms) | Round slowdowns | Paired support |",
                "|---|---|---:|---:|---|---|",
            ]
        )
    for row in warnings:
        base_minima, head_minima = (
            ", ".join(f"{value / 1e6:.6f}" for value in arm)
            for arm in zip(*row["round_minima_ns"])
        )
        changes, support = format_round_changes(row, result["samples"])
        lines.append(
            f"| {row['case']} | {row['slower_arm']} | {base_minima} | {head_minima} | {changes} | {support} |"
        )
    return lines


def write_report(output, result, summary_file=None):
    output.mkdir(parents=True, exist_ok=True)
    (output / "results.json").write_text(
        json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8"
    )
    lines = (
        aa_summary_lines(result)
        if "aa_warnings" in result
        else gate_summary_lines(result)
    )
    lines += [
        "",
        *[f"- {failure}" for failure in result.get("failures", [])],
        "",
        "Raw per-process reports and logs are in `raw/`; source/build identities and sampling data are in `results.json`.",
        "",
    ]
    rendered = "\n".join(lines)
    (output / "summary.md").write_text(rendered, encoding="utf-8")
    if summary_file:
        with summary_file.open("a", encoding="utf-8") as stream:
            stream.write(rendered)


def arguments(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-root", type=Path, required=True)
    parser.add_argument("--head-root", type=Path, required=True)
    parser.add_argument("--base-source", type=Path, required=True)
    parser.add_argument("--head-source", type=Path, default=ROOT)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--summary-file", type=Path)
    parser.add_argument("--case", action="append", default=[], help="Exact case name, repeat for a scoped comparison")
    parser.add_argument("--samples", type=int, default=10)
    parser.add_argument("--confirmation-rounds", type=int, default=2)
    parser.add_argument("--threshold-percent", type=float, default=4)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--retry-identical-binaries",
        action="store_true",
        help="Retry relative timing failures once when both native modules are byte-identical.",
    )
    mode.add_argument(
        "--aa-diagnostic",
        action="store_true",
        help="Warn about timing imbalances in either direction between copies of the same build.",
    )
    args = parser.parse_args(argv)
    if args.samples < 10 or args.confirmation_rounds < 2:
        parser.error("at least 10 samples and 2 confirmation rounds are required")
    if not math.isfinite(args.threshold_percent) or args.threshold_percent < 0:
        parser.error("threshold must be finite and nonnegative")
    return args


def retry_identical_native(args, result, suite, packages, expected_descriptions):
    environments = result["environments"]
    if environments["base"]["native_sha256"] != environments["head"]["native_sha256"]:
        return
    result["initial_failures"] = result["failures"].copy()
    write_report(args.output_dir, result)
    (args.output_dir / "initial-results.json").write_bytes(
        (args.output_dir / "results.json").read_bytes()
    )
    (args.output_dir / "initial-summary.md").write_bytes(
        (args.output_dir / "summary.md").read_bytes()
    )
    print(
        "::warning::Relative timing failed for byte-identical native modules; "
        "retrying once with unchanged sampling and thresholds. Initial evidence is retained.",
        flush=True,
    )
    retry_dir = args.output_dir / "retry"
    result["retried_identical_binaries"] = True
    result["retry_directory"] = "retry"
    options = {"cases": args.case} if args.case else {}
    retry = collect(suite, packages, args.samples * args.confirmation_rounds, retry_dir, **options)
    _, descriptions = validate_report(retry["head"][0])
    require(descriptions == expected_descriptions, "retry changed selected workloads")
    for side in ("base", "head"):
        initial_environment = environments[side]
        retry_environment = retry[side][0]["environment"]
        for key in ("native_sha256", "python", "thread_environment"):
            require(
                retry_environment.get(key) == initial_environment.get(key),
                f"{side} {key} changed between identical-binary attempts",
            )
    result["comparisons"], result["failures"] = evaluate(
        retry["base"],
        retry["head"],
        args.samples,
        args.confirmation_rounds,
        args.threshold_percent,
    )
    result["raw_samples_ns"] = comparable_samples(retry["base"], retry["head"])
    result["status"] = "failed" if result["failures"] else "passed"
    write_report(retry_dir, result)


def run_gate(args, result):
    builds = {"base": args.base_root.resolve(), "head": args.head_root.resolve()}
    sources = {"base": args.base_source.resolve(), "head": args.head_source.resolve()}
    require(
        builds["base"] != builds["head"],
        "base and head must use independent build roots",
    )
    configurations = {
        side: build_configuration(builds[side], sources[side]) for side in builds
    }
    drift = configuration_drift(configurations["base"], configurations["head"])
    require(not drift, f"base/head build configurations differ: {drift}")
    result["builds"] = {
        side: {
            "path": str(builds[side]),
            "source": str(sources[side]),
            "sha": source_sha(sources[side]),
            "configuration": configurations[side],
        }
        for side in builds
    }
    if args.aa_diagnostic:
        require(
            result["builds"]["base"]["sha"] == result["builds"]["head"]["sha"],
            "A/A diagnostic requires the same source revision",
        )
    packages = {side: build / "dal-python" for side, build in builds.items()}
    worker_options = {"aa_diagnostic": True} if args.aa_diagnostic else {}
    suite = sources["head"] / "dal-python/benchmarks"
    inventory = run_worker(
        suite, packages["head"], args.output_dir / "head-inventory", inventory=True,
        **worker_options,
    )
    removed_cases(
        inventory, inventory
    )  # Validate nonempty, unique head inventory on first introduction too.
    base_suite = sources["base"] / "dal-python/benchmarks"
    if base_suite.exists():
        base_inventory = run_worker(
            base_suite,
            packages["base"],
            args.output_dir / "base-inventory",
            inventory=True,
            **worker_options,
        )
        removed = removed_cases(base_inventory, inventory)
        require(not removed, f"removed baseline cases: {removed}")
    result["baseline_has_suite"] = base_suite.exists()
    if args.case:
        inventory = select_inventory(inventory, args.case)
        worker_options["cases"] = args.case
    collected = collect(
        suite, packages, args.samples * args.confirmation_rounds, args.output_dir,
        **worker_options,
    )
    values = validated_samples(
        collected["base"], collected["head"], args.samples, args.confirmation_rounds
    )
    if not args.aa_diagnostic:
        result["comparisons"], result["failures"] = evaluate_samples(
            values["base"],
            values["head"],
            args.samples,
            args.confirmation_rounds,
            args.threshold_percent,
        )
    _, measured_descriptions = validate_report(collected["head"][0])
    require(
        measured_descriptions == {row["name"]: row for row in inventory},
        "sampled cases differ from head inventory",
    )
    environments = {
        side: reports[0]["environment"] for side, reports in collected.items()
    }
    result["environments"] = environments
    result["raw_samples_ns"] = values
    if args.aa_diagnostic:
        require(
            environments["base"]["native_sha256"] == environments["head"]["native_sha256"],
            "A/A diagnostic requires byte-identical native modules",
        )
        validate_aa_package_sources(collected)
        result["aa_warnings"] = aa_warnings(
            values, args.samples, args.confirmation_rounds, args.threshold_percent
        )
    result["status"] = "failed" if result["failures"] else "passed"
    result["retried_identical_binaries"] = False
    if args.retry_identical_binaries and result["failures"]:
        retry_identical_native(args, result, suite, packages, measured_descriptions)


def main(argv=None):
    args = arguments(argv)
    args.output_dir = args.output_dir.resolve()
    result = {
        "schema": "dal.python-performance-gate/1",
        "status": "running",
        "samples": args.samples,
        "rounds": args.confirmation_rounds,
        "threshold_percent": args.threshold_percent,
        "comparisons": [],
        "failures": [],
    }
    if args.case:
        result["selected_cases"] = args.case
    if args.aa_diagnostic:
        result["aa_warnings"] = []
    write_report(args.output_dir, result)
    try:
        run_gate(args, result)
    except (
        OSError,
        ValueError,
        KeyError,
        TypeError,
        RuntimeError,
        subprocess.SubprocessError,
    ) as error:
        result["status"] = "failed"
        result["failures"].append(f"{type(error).__name__}: {error}")
    write_report(args.output_dir, result, args.summary_file)
    if args.aa_diagnostic:
        print(
            f"Python A/A timing diagnostic: {result['status']}; "
            f"{len(result['aa_warnings'])} warnings; {args.output_dir}"
        )
        for row in result["aa_warnings"]:
            print(
                f"::warning::Python A/A timing imbalance for {row['case']} "
                f"({row['slower_arm']} arm slower)"
            )
    else:
        print(
            f"Python performance gate: {result['status']}; {len(result['comparisons'])} cases; {args.output_dir}"
        )
    for failure in result["failures"]:
        print(failure, file=sys.stderr)
    return 0 if result["status"] == "passed" else 1


if __name__ == "__main__":
    raise SystemExit(main())
