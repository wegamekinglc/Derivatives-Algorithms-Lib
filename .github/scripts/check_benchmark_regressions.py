#!/usr/bin/env python3
"""Run DAL benchmarks against base and head in an interleaved regression gate."""

from __future__ import annotations

import argparse
from decimal import Decimal
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


# Per-process wall-clock cap. The regression binaries finish in seconds; this
# only exists to fail loudly on a deadlock (e.g. a thread-pool regression)
# instead of stalling the job to the GitHub Actions 6h cap.
BENCHMARK_TIMEOUT_SECONDS = 600

BENCHMARK_CONFIGURATION_KEYS = frozenset(
    {"CMAKE_BUILD_TYPE", "CMAKE_CXX_COMPILER", "CMAKE_CXX_FLAGS", "BUILD_SHARED_LIBS"}
)

BENCHMARKS = (
    "tape_perf",
    "jacobian_perf",
    "pde_perf",
    "rng_perf",
    "interp_perf",
    "krylov_perf",
    "banded_perf",
    "cholesky_perf",
    "rate_risk_perf",
)
PARSER_BENCHMARK = "script_perf"
# The same driver runs on both revisions. Check coverage independently so removing a row cannot hide a regression.
PARSER_CASES = frozenset({
    "preprocess (stage 1)", "parse (stage 2)", "construct (stage 1+2)",
    "parse vanilla", "parse dated fixing", "parse day count", "parse nested (128)",
    "parse vector loop (64)", "parse long names", "parse distinct (32)", "parse repeated (32)",
    "parse lagged (32)", "parse alternating (32)", "construct alternating (32)",
    "parse cursor (8)", "parse cursor (64)", "parse cursor (512)",
    "parse whole (8)", "parse whole (64)", "parse whole (512)", "lex (512)",
})
FAST_SOBOL_CASE = "Sobol FillNormal fast (100K x 10D)"
OLD_PRECISE_SOBOL_CASE = "Sobol FillNormal precise (100K x 10D)"
PRECISE_SOBOL_CASE = "Sobol FillNormal precise opt-in (100K x 10D)"
GENERIC_JOINT_OVERHEAD_LIMIT_PERCENT = 20.0
UNIT_TO_NS = {"ns": 1, "us": 1_000, "ms": 1_000_000, "s": 1_000_000_000}
NUMBER = r"[+-]?(?:[0-9]+(?:\.[0-9]+)?|(?i:inf(?:inity)?|nan))"
ROW = re.compile(
    rf"^(?P<name>\S(?:.*?\S)?)\s+"
    rf"(?P<median>{NUMBER})\s+(?P<median_unit>ns|us|ms|s)\s+"
    rf"(?P<minimum>{NUMBER})\s+(?P<minimum_unit>ns|us|ms|s)\s+"
    rf"(?P<maximum>{NUMBER})\s+(?P<maximum_unit>ns|us|ms|s)\s+"
    r"(?P<reps>[+-]?[0-9]+)\s*$"
)


def parse_benchmark_output(output: str, *, parser_suite: bool = False) -> dict[str, float]:
    """Return each case's reported minimum duration in nanoseconds."""
    results = {}
    for line in output.splitlines():
        match = ROW.match(line)
        if match:
            name = match.group("name")
            kind = "parser " if parser_suite else ""
            if name in results:
                raise ValueError(f"duplicate {kind}benchmark: {name}")
            times = {
                field: float(Decimal(match.group(field)) * UNIT_TO_NS[match.group(field + "_unit")])
                for field in ("median", "minimum", "maximum")
            }
            if int(match.group("reps")) < (10 if parser_suite else 1) or any(
                not math.isfinite(value) or value <= 0 for value in times.values()
            ):
                raise ValueError(f"invalid {kind}benchmark sample: {name}")
            results[name] = times["minimum"]
    if parser_suite and (missing := PARSER_CASES - results.keys()):
        raise ValueError(f"missing parser benchmarks: {sorted(missing)}")
    if not results:
        raise ValueError("benchmark output contained no result rows")
    return results


def benchmark_binary_path(build_root: Path, benchmark: str) -> Path:
    """Resolved gated-binary path without requiring its existence."""
    if benchmark not in BENCHMARKS and benchmark != PARSER_BENCHMARK:
        raise ValueError(f"unsupported benchmark: {benchmark}")
    resolved_root = build_root.resolve()
    return (resolved_root / "dal-cpp" / "benchmarks" / benchmark / benchmark).resolve()


def benchmark_binary(build_root: Path, benchmark: str) -> Path:
    resolved_root = build_root.resolve()
    binary = benchmark_binary_path(build_root, benchmark)
    if not binary.is_relative_to(resolved_root):
        raise ValueError(f"benchmark binary escapes build root: {binary}")
    if not binary.is_file():
        raise FileNotFoundError(f"benchmark binary not found: {binary}")
    if not os.access(binary, os.X_OK):
        raise PermissionError(f"benchmark binary is not executable: {binary}")
    return binary


def static_build(build_root: Path) -> bool:
    cache = build_root / "CMakeCache.txt"
    return cache.is_file() and re.search(
        r"^BUILD_SHARED_LIBS:(?:BOOL|UNINITIALIZED)=OFF$", cache.read_text(encoding="utf-8"), re.MULTILINE
    ) is not None


def read_cmake_cache(build_root: Path) -> dict[str, tuple[str, str]]:
    cache = build_root / "CMakeCache.txt"
    if not cache.is_file():
        return {}
    values = {}
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line.startswith(("#", "//")):
            continue
        key, separator, value = line.partition("=")
        if separator:
            name, _, value_type = key.partition(":")
            values[name] = (value_type, value)
    return values


def benchmark_configuration_key(key: str) -> bool:
    return key in BENCHMARK_CONFIGURATION_KEYS or key.startswith("DAL_")


def benchmark_configuration_value(key: str, value_type: str, value: str) -> str:
    if key in BENCHMARK_CONFIGURATION_KEYS:
        return value
    if value_type in {"PATH", "FILEPATH"}:
        return "<set>" if value else "<unset>"
    return value


def build_configuration(build_root: Path) -> dict[str, str]:
    entries = read_cmake_cache(build_root)
    build_type = entries.get("CMAKE_BUILD_TYPE")
    if build_type is None:
        return {}
    if build_type[1] != "Release":
        raise RuntimeError(f"benchmark build must be Release: {build_root}")
    return {
        key: benchmark_configuration_value(key, value_type, value)
        for key, (value_type, value) in entries.items()
        if benchmark_configuration_key(key)
    }


def configuration_drift(base: dict[str, str], head: dict[str, str]) -> dict[str, tuple[str, str]]:
    return {key: (base[key], head[key]) for key in base.keys() & head.keys() if base[key] != head[key]}


def binary_identity(base_root: Path, head_root: Path, benchmarks: list[str]) -> dict[str, dict[str, object]]:
    static = all(static_build(root) for root in (base_root, head_root))
    identities = {}
    for benchmark in benchmarks:
        hashes = {}
        for side, root in (("base", base_root), ("head", head_root)):
            path = benchmark_binary_path(root, benchmark)
            hashes[side] = (
                hashlib.sha256(benchmark_binary(root, benchmark).read_bytes()).hexdigest()
                if side == "head" or path.is_file() else None
            )
        identities[benchmark] = {
            "base_sha256": hashes["base"], "head_sha256": hashes["head"],
            "identical": hashes["base"] is not None and hashes["base"] == hashes["head"],
            "static_build": static,
        }
    return identities


def verify_retry_snapshot(snapshot: Path, expected_sha256: str) -> None:
    if hashlib.sha256(snapshot.read_bytes()).hexdigest() != expected_sha256:
        raise RuntimeError(f"{snapshot.name}: retry executable identity changed during sampling")


def run_benchmark(
    build_root: Path, benchmark: str, output_file: Path, retry_sha256: str | None = None
) -> dict[str, float]:
    binary = benchmark_binary(build_root, benchmark)
    if retry_sha256 is None:
        return run_binary(binary, output_file)

    # Reusing the same two files can carry a placement bias through every retry pair.
    with tempfile.TemporaryDirectory(dir=output_file.parent, prefix=".sample-") as directory:
        snapshot = Path(directory).resolve() / benchmark
        shutil.copy(binary, snapshot)
        verify_retry_snapshot(snapshot, retry_sha256)
        values = run_binary(snapshot, output_file)
        verify_retry_snapshot(snapshot, retry_sha256)
        return values


def run_binary(binary: Path, output_file: Path) -> dict[str, float]:
    environment = os.environ.copy()
    environment.setdefault("DAL_NUM_THREADS", "4")
    parser_suite = binary.name == PARSER_BENCHMARK
    command = [str(binary), "--parser-only"] if parser_suite else [str(binary)]
    # Running the validated, locally built executable is this tool's purpose; no shell parses the path.
    try:
        completed = subprocess.run(  # nosemgrep
            command,  # nosemgrep
            check=False,
            capture_output=True,
            text=True,
            env=environment,
            shell=False,
            timeout=BENCHMARK_TIMEOUT_SECONDS,
        )
    except subprocess.TimeoutExpired:
        output_file.write_text(
            f"{binary.name} timed out after {BENCHMARK_TIMEOUT_SECONDS}s\n", encoding="utf-8"
        )
        raise RuntimeError(
            f"{binary.name} exceeded the {BENCHMARK_TIMEOUT_SECONDS}s timeout; see {output_file}"
        )
    output_file.write_text(completed.stdout + completed.stderr, encoding="utf-8")
    if completed.returncode:
        raise RuntimeError(f"{binary.name} exited with {completed.returncode}; see {output_file}")
    return parse_benchmark_output(completed.stdout, parser_suite=parser_suite)


def collect_samples(
    base_root: Path,
    head_root: Path,
    benchmarks: list[str],
    sample_count: int,
    output_dir: Path,
    retry_identities: dict | None = None,
) -> dict[str, dict[str, dict[str, list[float]]]]:
    """Alternate base/head first position on every outer sample."""
    collected = {}
    for benchmark in benchmarks:
        benchmark_dir = output_dir / benchmark
        benchmark_dir.mkdir(parents=True, exist_ok=True)
        sides = {"base": {}, "head": {}}
        roots = {"base": base_root, "head": head_root}
        # A gated binary absent on the base side is binary-level new coverage (this PR adds a
        # benchmark to the gate): its head cases are reported as not-gated rows and never
        # compared. Absent on the head side means the PR dropped gated coverage: fail loudly here.
        present = {side: benchmark_binary_path(roots[side], benchmark).is_file() for side in ("base", "head")}
        if benchmark == PARSER_BENCHMARK and not present["base"]:
            raise RuntimeError(f"{benchmark}: parser suite requires a base binary with the same driver")
        if not present["head"]:
            raise RuntimeError(f"{benchmark}: gated benchmark binary is missing on the head side")
        for sample in range(sample_count):
            order = ("base", "head") if sample % 2 == 0 else ("head", "base")
            for side in order:
                if not present[side]:
                    continue
                output_file = benchmark_dir / f"{sample + 1:02d}-{side}.txt"
                digest = retry_identities[benchmark][f"{side}_sha256"] if retry_identities else None
                values = run_benchmark(roots[side], benchmark, output_file, digest)
                for case, value in values.items():
                    sides[side].setdefault(case, []).append(value)
        for side in ("base", "head"):
            if present[side]:
                validate_sample_counts(benchmark, sides, sample_count)
        collected[benchmark] = sides
    return collected


def validate_sample_counts(
    benchmark: str,
    sides: dict[str, dict[str, list[float]]],
    expected_count: int,
) -> None:
    for side, cases in sides.items():
        incomplete = {case: len(values) for case, values in cases.items() if len(values) != expected_count}
        if incomplete:
            raise RuntimeError(f"{benchmark} / {side}: incomplete samples {incomplete}")


def min_samples(samples: dict[str, list[float]]) -> dict[str, float]:
    # Gate on best-of-N (min): benchmark timings are right-skewed, so the minimum
    # is the sample least contaminated by scheduler/cache/page-fault transients.
    return {case: min(values) for case, values in samples.items()}


def permitted_case_migration(base_cases: set[str], head_cases: set[str]) -> bool:
    return base_cases == {OLD_PRECISE_SOBOL_CASE} and head_cases == {PRECISE_SOBOL_CASE}


def semantic_migration_row(base: dict[str, float], head: dict[str, float]) -> dict[str, object]:
    base_value = base[OLD_PRECISE_SOBOL_CASE]
    head_value = head[PRECISE_SOBOL_CASE]
    return {
        "case": "Sobol precise policy migration (historical Acklam-only -> exact-CDF opt-in)",
        "base_ns": base_value,
        "head_ns": head_value,
        "delta_percent": 100.0 * (head_value / base_value - 1.0),
        "passed": True,
        "gated": False,
        "kind": "semantic_migration",
    }


def new_coverage_row(case: str, head_value: float) -> dict[str, object]:
    return {
        "case": f"{case} (new coverage)",
        "base_ns": None,
        "head_ns": head_value,
        "delta_percent": None,
        "passed": True,
        "gated": False,
        "kind": "new_coverage",
    }


def not_gated_no_base_row(case: str, head_value: float) -> dict[str, object]:
    return {
        "case": f"{case} (not gated: no base binary)",
        "base_ns": None,
        "head_ns": head_value,
        "delta_percent": None,
        "passed": True,
        "gated": False,
        "kind": "not_gated_no_base",
    }


def round_minima(
    base: list[float],
    head: list[float],
    round_size: int,
    round_count: int,
) -> list[tuple[float, float]]:
    return [
        (min(base[first : first + round_size]), min(head[first : first + round_size]))
        for first in range(0, round_size * round_count, round_size)
    ]


def invalid_overhead_samples(
    head: dict[str, list[float]], cases: tuple[str, str], expected_count: int
) -> list[str]:
    return [
        case for case in cases
        if len(head.get(case, [])) != expected_count
        or any(not math.isfinite(value) or value <= 0 for value in head.get(case, []))
    ]


def generic_joint_overhead_row(
    case: str, aggregate: list[float], reference: list[float], round_size: int, round_count: int
) -> dict[str, object]:
    minima = round_minima(reference, aggregate, round_size, round_count)
    deltas = [100.0 * (aggregate_min / reference_min - 1.0) for reference_min, aggregate_min in minima]
    return {
        "case": case,
        "aggregate_ns": min(aggregate),
        "reference_ns": min(reference),
        "round_overhead_percent": deltas,
        "limit_percent": GENERIC_JOINT_OVERHEAD_LIMIT_PERCENT,
        "passed": not all(delta > GENERIC_JOINT_OVERHEAD_LIMIT_PERCENT for delta in deltas),
    }


def generic_joint_overhead_checks(
    head: dict[str, list[float]], round_size: int, round_count: int
) -> tuple[list[dict[str, object]], list[str]]:
    rows = []
    failures = []
    expected_count = round_size * round_count
    for width in (5, 10, 16):
        for trades in (100, 1000):
            suffix = f" ({trades} IRS x N={width})"
            aggregate_case = "Quote risk generic joint" + suffix
            reference_case = "Quote risk generic joint node reference" + suffix
            invalid = invalid_overhead_samples(head, (aggregate_case, reference_case), expected_count)
            if invalid:
                failures.append(f"rate_risk_perf: missing, incomplete or invalid overhead samples: {', '.join(invalid)}")
                continue
            row = generic_joint_overhead_row(
                aggregate_case, head[aggregate_case], head[reference_case], round_size, round_count
            )
            rows.append(row)
            if not row["passed"]:
                formatted = ", ".join(f"{delta:+.2f}%" for delta in row["round_overhead_percent"])
                failures.append(
                    f"rate_risk_perf / {aggregate_case}: head overhead exceeds "
                    f"{GENERIC_JOINT_OVERHEAD_LIMIT_PERCENT:.2f}% in every confirmation round ({formatted})"
                )
    return rows, failures


def percent_delta(base: Decimal, head: Decimal) -> float:
    return float(100 * (head - base) / base)


def comparison_row(
    case: str,
    base: list[float],
    head: list[float],
    threshold_percent: float,
    round_size: int,
    round_count: int,
) -> dict[str, object]:
    base_value = min(base)
    head_value = min(head)
    minima = [
        (Decimal(str(base_min)), Decimal(str(head_min)))
        for base_min, head_min in round_minima(base, head, round_size, round_count)
    ]
    # Compare the reported decimal timings directly so an exact tie stays a tie.
    threshold_factor = 100 + Decimal(str(threshold_percent))
    exceeds_threshold = all(
        (100 * head_min).compare(threshold_factor * base_min) == 1
        for base_min, head_min in minima
    )
    return {
        "case": case,
        "base_ns": base_value,
        "head_ns": head_value,
        "delta_percent": percent_delta(Decimal(str(base_value)), Decimal(str(head_value))),
        "round_delta_percent": [percent_delta(base_min, head_min) for base_min, head_min in minima],
        "passed": not exceeds_threshold,
        "gated": True,
    }


def regression_failure(benchmark: str, row: dict[str, object], threshold_percent: float) -> str:
    formatted = ", ".join(f"{delta:+.2f}%" for delta in row["round_delta_percent"])
    return (
        f"{benchmark} / {row['case']}: every confirmation round exceeds "
        f"+{threshold_percent:.2f}% ({formatted})"
    )


def benchmark_case_differences(
    benchmark: str,
    base: dict[str, float],
    head: dict[str, float],
) -> tuple[bool, list[str], list[str]]:
    base_only = set(base) - set(head)
    head_only = set(head) - set(base)
    migration_permitted = benchmark == "rng_perf" and permitted_case_migration(base_only, head_only)
    if migration_permitted:
        return migration_permitted, [], []
    # Head-only cases are new coverage: reported as informational rows, not gated.
    # Base-only cases mean the PR dropped or renamed coverage: a hard failure.
    failures = []
    if base_only:
        failures.append(
            f"{benchmark}: benchmark cases differ "
            f"(base-only={sorted(base_only)}, head-only={sorted(head_only)})"
        )
    return migration_permitted, failures, sorted(head_only)


def compare_benchmark(
    benchmark: str,
    samples: dict[str, dict[str, list[float]]],
    threshold_percent: float,
    precise_slowdown_limit: float,
    round_size: int,
    round_count: int,
    retry_cases: set[str] | None = None,
) -> tuple[list[dict[str, object]], list[str]]:
    base = min_samples(samples["base"])
    head = min_samples(samples["head"])
    failures = (
        generic_joint_overhead_checks(samples["head"], round_size, round_count)[1]
        if benchmark == "rate_risk_perf" else []
    )
    common_cases = base.keys() & head.keys()
    if retry_cases is not None:
        missing = retry_cases - common_cases
        if missing:
            failures.append(f"{benchmark}: retry is missing initially failing cases: {sorted(missing)}")
    if not base:
        # An empty base side means the gated binary itself was absent on the base side (a present
        # binary always parses at least one case row): every head case is unguarded. Report the
        # state distinctly from case-level new coverage so an ungated green run stays visible.
        return ([not_gated_no_base_row(case, value) for case, value in sorted(head.items())], failures)
    migration_permitted, coverage_failures, new_coverage = benchmark_case_differences(benchmark, base, head)
    failures.extend(coverage_failures)
    rows = []
    if migration_permitted:
        rows.append(semantic_migration_row(base, head))
    for case in sorted(common_cases):
        row = comparison_row(
            case,
            samples["base"][case],
            samples["head"][case],
            threshold_percent,
            round_size,
            round_count,
        )
        rows.append(row)
        if not row["passed"]:
            if retry_cases is not None and case not in retry_cases:
                row.update(passed=True, kind="unconfirmed_retry")
            else:
                failures.append(regression_failure(benchmark, row, threshold_percent))
    for case in new_coverage:
        rows.append(new_coverage_row(case, head[case]))

    if benchmark == "rng_perf":
        failures.extend(check_precise_sobol_ratio(head, precise_slowdown_limit))
    return rows, failures


def check_precise_sobol_ratio(head: dict[str, float], limit: float) -> list[str]:
    ratio = precise_sobol_ratio(head)
    if ratio is None:
        return ["rng_perf: fast or precise opt-in Sobol case is missing"]
    if ratio <= limit:
        return []
    return [f"rng_perf / precise opt-in: {ratio:.2f}x fast exceeds {limit:.2f}x"]


def precise_sobol_ratio(head: dict[str, float]) -> float | None:
    if FAST_SOBOL_CASE not in head or PRECISE_SOBOL_CASE not in head:
        return None
    return head[PRECISE_SOBOL_CASE] / head[FAST_SOBOL_CASE]


def evaluate(
    collected: dict[str, dict[str, dict[str, list[float]]]],
    threshold_percent: float,
    precise_slowdown_limit: float,
    round_size: int,
    round_count: int,
    retry_cases: dict[str, set[str]] | None = None,
) -> tuple[dict[str, list[dict[str, object]]], list[str]]:
    comparisons = {}
    failures = []
    for benchmark, samples in collected.items():
        rows, benchmark_failures = compare_benchmark(
            benchmark,
            samples,
            threshold_percent,
            precise_slowdown_limit,
            round_size,
            round_count,
            retry_cases.get(benchmark) if retry_cases is not None else None,
        )
        comparisons[benchmark] = rows
        failures.extend(benchmark_failures)
    return comparisons, failures


def result_label(row: dict[str, object]) -> str:
    if row.get("kind") == "unconfirmed_retry":
        return "unconfirmed"
    if not row.get("gated", True):
        return "info"
    return "pass" if row["passed"] else "fail"


def markdown_comparison_rows(comparisons: dict[str, list[dict[str, object]]]) -> list[str]:
    lines = []
    for benchmark, rows in comparisons.items():
        for row in rows:
            round_changes = ", ".join(f"{delta:+.2f}%" for delta in row.get("round_delta_percent", [])) or "—"
            base_minimum = f"{row['base_ns'] / 1_000_000.0:.6f} ms" if row["base_ns"] is not None else "—"
            change = f"{row['delta_percent']:+.2f}%" if row["delta_percent"] is not None else "—"
            lines.append(
                f"| {benchmark} | {row['case']} | {base_minimum} | "
                f"{row['head_ns'] / 1_000_000.0:.6f} ms | {change} | "
                f"{round_changes} | {result_label(row)} |"
            )
    return lines


def has_semantic_migration(comparisons: dict[str, list[dict[str, object]]]) -> bool:
    return any(row.get("kind") == "semantic_migration" for rows in comparisons.values() for row in rows)


def has_new_coverage(comparisons: dict[str, list[dict[str, object]]]) -> bool:
    return any(row.get("kind") == "new_coverage" for rows in comparisons.values() for row in rows)


def not_gated_no_base_benchmarks(comparisons: dict[str, list[dict[str, object]]]) -> list[str]:
    return sorted(
        benchmark for benchmark, rows in comparisons.items() if any(row.get("kind") == "not_gated_no_base" for row in rows)
    )


def markdown_report(
    comparisons: dict[str, list[dict[str, object]]],
    failures: list[str],
    sample_count: int,
    round_count: int,
    threshold_percent: float,
    precise_ratio: float | None,
    precise_slowdown_limit: float,
    overhead_checks: list[dict[str, object]] | None = None,
) -> str:
    lines = [
        "## Parser benchmark regression gate" if PARSER_BENCHMARK in comparisons else "## Paired benchmark regression gate",
        "",
        f"{round_count} independent rounds of {sample_count} interleaved process-level samples; "
        f"failure requires every round to exceed +{threshold_percent:.2f}%.",
        "",
        "| Benchmark | Case | Base min | Head min | Change | Round changes | Result |",
        "|---|---|---:|---:|---:|---:|:---:|",
    ]
    lines.extend(markdown_comparison_rows(comparisons))
    if overhead_checks:
        lines.extend([
            "",
            "### Head generic joint overhead",
            "",
            f"Compare head aggregation with the same head's native node reference plus dense transform; "
            f"failure requires overhead above {GENERIC_JOINT_OVERHEAD_LIMIT_PERCENT:.2f}% in every best-of-N round.",
            "",
            "| Case | Head node reference | Head aggregate | Round overhead | Result |",
            "|---|---:|---:|---|:---:|",
        ])
        for row in overhead_checks:
            changes = ", ".join(f"{delta:+.2f}%" for delta in row["round_overhead_percent"])
            label = "pass" if row["passed"] else "fail"
            lines.append(
                f"| {row['case']} | {row['reference_ns'] / 1_000_000.0:.6f} ms | "
                f"{row['aggregate_ns'] / 1_000_000.0:.6f} ms | {changes} | {label} |"
            )
    if precise_ratio is not None:
        lines.extend(
            [
                "",
                f"Head Sobol precise opt-in / fast ratio: {precise_ratio:.2f}x "
                f"(limit {precise_slowdown_limit:.2f}x).",
            ]
        )
    if has_semantic_migration(comparisons):
        lines.extend(
            [
                "",
                "The informational Sobol migration row compares the historical "
                "`precise=true, polish=false` Acklam-only behavior with the new exact-CDF opt-in. "
                "Comparable cases use the 4% gate; precise opt-in uses the relative ceiling above.",
            ]
        )
    if has_new_coverage(comparisons):
        lines.extend(
            [
                "",
                "Rows marked (new coverage) are head-only benchmark cases added by the PR; "
                "they are reported for information and are not gated.",
            ]
        )
    ungated = not_gated_no_base_benchmarks(comparisons)
    if ungated:
        lines.extend(
            [
                "",
                f"Rows marked (not gated: no base binary) belong to benchmarks whose base build "
                f"lacked the gated binary ({', '.join(ungated)}); no base/head regression comparison was possible. "
                f"Head-only absolute cost checks still apply. "
                f"Add a base build containing the benchmark, or confirm the target is new to the gate.",
            ]
        )
    if failures:
        lines.extend(["", "### Failures", ""] + [f"- {failure}" for failure in failures])
    else:
        lines.extend(["", "All performance acceptance checks passed."])
    return "\n".join(lines) + "\n"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-root", type=Path, required=True)
    parser.add_argument("--head-root", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--summary-file", type=Path)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--benchmarks", nargs="+", choices=BENCHMARKS, default=list(BENCHMARKS))
    selection.add_argument(
        "--parser-suite", action="store_const", dest="benchmarks", const=[PARSER_BENCHMARK],
        help="Compare all parser workloads using script_perf --parser-only on both revisions.",
    )
    parser.add_argument("--samples", type=int, default=10)
    parser.add_argument("--confirmation-rounds", type=int, default=2)
    parser.add_argument("--threshold-percent", type=float, default=4.0)
    parser.add_argument("--precise-slowdown-limit", type=float, default=10.0)
    parser.add_argument(
        "--retry-identical-binaries", action="store_true",
        help="Retry relative timing failures once for byte-identical executables from verified static builds.",
    )
    args = parser.parse_args()
    if args.samples < 10:
        parser.error("--samples must be at least 10")
    if args.confirmation_rounds < 2:
        parser.error("--confirmation-rounds must be at least 2")
    return args


def write_results(
    collected: dict, args: argparse.Namespace, output_dir: Path,
    identities: dict | None = None, retry_cases: dict[str, set[str]] | None = None, prefix: str = "",
) -> tuple[dict, list[str], str]:
    comparisons, failures = evaluate(
        collected,
        args.threshold_percent,
        args.precise_slowdown_limit,
        args.samples,
        args.confirmation_rounds,
        retry_cases,
    )
    rng_head = min_samples(collected["rng_perf"]["head"]) if "rng_perf" in collected else {}
    precise_ratio = precise_sobol_ratio(rng_head)
    overhead_checks = (
        generic_joint_overhead_checks(collected["rate_risk_perf"]["head"], args.samples, args.confirmation_rounds)[0]
        if "rate_risk_perf" in collected else []
    )
    report = prefix + markdown_report(
        comparisons,
        failures,
        args.samples,
        args.confirmation_rounds,
        args.threshold_percent,
        precise_ratio,
        args.precise_slowdown_limit,
        overhead_checks,
    )
    results = {
        "samples": collected, "comparisons": comparisons,
        "generic_joint_overhead": overhead_checks, "failures": failures,
    }
    if identities is not None:
        results["binary_identity"] = identities
        results["retry_benchmarks"] = list(retry_cases) if retry_cases is not None else []
    (output_dir / "summary.md").write_text(report, encoding="utf-8")
    (output_dir / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    return comparisons, failures, report


def relative_timing_failures(comparisons: dict, threshold_percent: float) -> dict[str, list[str]]:
    failures = {}
    for benchmark, rows in comparisons.items():
        for row in rows:
            if row.get("gated", True) and not row["passed"]:
                failures.setdefault(benchmark, []).append(regression_failure(benchmark, row, threshold_percent))
    return failures


def retry_targets(comparisons: dict, failures: list[str], identities: dict, threshold_percent: float) -> list[str]:
    if not failures or not identities:
        return []
    relative = relative_timing_failures(comparisons, threshold_percent)
    # Structural failures and head-only absolute cost checks must never be retried.
    if set(failures) != set().union(*relative.values()):
        return []
    targets = []
    for benchmark in relative:
        identity = identities.get(benchmark, {})
        if identity.get("identical") and identity.get("static_build"):
            targets.append(benchmark)
    return targets


def verify_binary_identity(args: argparse.Namespace, identities: dict, output_dir: Path) -> None:
    current = binary_identity(args.base_root, args.head_root, args.benchmarks)
    (output_dir / "binary-identity.json").write_text(
        json.dumps({"before": identities, "after": current}, indent=2) + "\n", encoding="utf-8"
    )
    if current != identities:
        raise RuntimeError("Benchmark executable identity changed during sampling")


def compare_with_retry(args: argparse.Namespace, collected: dict, identities: dict | None) -> tuple[dict, list[str], str]:
    comparisons, failures, report = write_results(collected, args, args.output_dir, identities)
    targets = retry_targets(comparisons, failures, identities or {}, args.threshold_percent)
    if not targets:
        return comparisons, failures, report
    print(
        "::warning::Relative timing failed for byte-identical executables; "
        f"retrying {', '.join(targets)} once with unchanged sampling and thresholds. Initial evidence is retained.",
        flush=True,
    )
    (args.output_dir / "initial-results.json").write_bytes((args.output_dir / "results.json").read_bytes())
    (args.output_dir / "initial-summary.md").write_text(report, encoding="utf-8")
    retry_dir = args.output_dir / "retry"
    retry_dir.mkdir(exist_ok=True)
    retry_identities = {target: identities[target] for target in targets}
    retry = collect_samples(
        args.base_root, args.head_root, targets, args.samples * args.confirmation_rounds, retry_dir, retry_identities
    )
    verify_binary_identity(args, identities, retry_dir)
    write_results(retry, args, retry_dir, retry_identities)
    retry_cases = {
        target: {row["case"] for row in comparisons[target] if row["gated"] and not row["passed"]}
        for target in targets
    }
    prefix = (
        "## Initial comparison\n\n" + report + "\n## Final comparison after one unchanged-binary retry\n\n"
        f"Retried only {', '.join(targets)} with the original sampling and thresholds. "
        "Each retry process ran a fresh copy of its own build's executable, verified before and after execution. "
        "A relative timing failure must recur in the same case. Cases exceeding the threshold only on retry "
        "are marked unconfirmed. Initial results and raw outputs are retained alongside the full retry results "
        "under `retry/`.\n\n"
    )
    return write_results({**collected, **retry}, args, args.output_dir, identities, retry_cases, prefix)


def main() -> int:
    args = parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    base_config = build_configuration(args.base_root)
    head_config = build_configuration(args.head_root)
    if base_config and head_config:
        drift = configuration_drift(base_config, head_config)
        if drift:
            raise RuntimeError(f"base/head benchmark build configurations differ: {drift}")
    total_samples = args.samples * args.confirmation_rounds
    identities = binary_identity(args.base_root, args.head_root, args.benchmarks) if args.retry_identical_binaries else None
    if identities is not None:
        (args.output_dir / "binary-identity.json").write_text(
            json.dumps({"before": identities}, indent=2) + "\n", encoding="utf-8"
        )
    collected = collect_samples(args.base_root, args.head_root, args.benchmarks, total_samples, args.output_dir)
    if identities is not None:
        verify_binary_identity(args, identities, args.output_dir)
    comparisons, failures, report = compare_with_retry(args, collected, identities)
    if args.summary_file:
        with args.summary_file.open("a", encoding="utf-8") as summary:
            summary.write(report)
    ungated = not_gated_no_base_benchmarks(comparisons)
    if ungated:
        print(
            "::warning::Benchmark regression gate ran without base binaries for: "
            f"{', '.join(ungated)}. No base/head comparison was possible; head-only absolute cost checks still apply. See the "
            "(not gated: no base binary) rows in the summary.",
            flush=True,
        )
    print(report, end="")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
