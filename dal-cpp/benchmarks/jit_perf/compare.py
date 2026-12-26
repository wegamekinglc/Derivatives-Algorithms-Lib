"""Pair DAL engines in fresh, CPU-pinned processes. Kept separate from the branch regression suite."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
from statistics import median
import subprocess  # nosec B404
import sys

ENGINES = ("AADET", "JIT")
ISAS = ("AVX2", "AVX512")
ISA_PLAN = [("call", 1, 16384), ("upout250", 1, 4096), ("so_uoc", 1, 4096),
            ("portfolio_jacobian", 1, 16384), ("calibration_mc", 1, 16384)]
PRODUCTS = ("call", "digital", "asian", "lookback", "upout", "basket", "spread", "bermput", "bermcall", "bermstraddle")
RATES = ("gsr", "cap", "swaption", "gsr3")
WAVE_CASES = ("upout250", "lv_uoc", "hybrid_lv_gsr", "gsr_slv", "so_call", "so_uoc")
BUSINESS_CASES = ("forward_call", "lsmc_hard", "amc", "calibration_mc", "portfolio_weighted", "portfolio_jacobian")
SCRIPT_CASES = PRODUCTS + RATES + WAVE_CASES + BUSINESS_CASES
GRADIENTS = ("scalar", "vector4", "vector", "vector16")
TASKS = RATES + ("curve",) + GRADIENTS + ("second", "shared")
PLAN = ([(name, 4, 16384) for name in PRODUCTS + RATES] +
        [(name, threads, 65536) for name in ("call", "asian") for threads in (1, 8)] +
        [("call", 1, 256), ("scalar", 1, 32), ("vector", 1, 32)] +
        [(name, 1, 1 if name == "curve" else 8192) for name in TASKS] +
        [(name, 1, 65536) for name in GRADIENTS + ("second",)])
WAVE_PLAN = [("upout250", 1, 4096), ("upout250", 4, 16384),
             ("lv_uoc", 1, 4096), ("lv_uoc", 4, 16384),
             ("hybrid_lv_gsr", 1, 4096), ("gsr_slv", 1, 4096),
             ("so_call", 1, 16384), ("so_uoc", 1, 4096)]
BUSINESS_PLAN = [(name, 1 if name.startswith("portfolio_") else 4, 16384) for name in BUSINESS_CASES]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def capture(command, *, cwd=None, env=None):
    if command[0] not in ("/usr/bin/git", "/usr/bin/taskset"):
        raise ValueError("unsupported benchmark tool")
    # Only repository metadata and CPU-pinned build-tree benchmarks reach this point.
    return subprocess.check_output(command, shell=False, text=True, timeout=120, cwd=cwd, env=env)  # nosec B603  # nosemgrep


def identity(build, binary):
    paths = [binary, build / "CMakeCache.txt", Path(__file__)]
    paths.extend((build / "dal-cpp").glob("libdal_cpp.so"))
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    source = Path(next(line.split("=", 1)[1] for line in cache if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL=")))
    source = Path(capture(["/usr/bin/git", "rev-parse", "--show-toplevel"], cwd=source).strip())
    files = capture(
        ["/usr/bin/git", "ls-files", "-co", "--exclude-standard", "-z", "--", "CMakeLists.txt", "dal-cpp/CMakeLists.txt",
         "dal-cpp/dal", "dal-cpp/benchmarks/jit_perf", "dal-cpp/externals/xbyak", "dal-cpp/test-support"],
        cwd=source).split("\0")
    snapshot = hashlib.sha256()
    for name in sorted(filter(None, files)):
        path = source / name
        snapshot.update((name + "\0" + (digest(path) if path.is_file() else "deleted")).encode())
    return {"head": capture(["/usr/bin/git", "rev-parse", "HEAD"], cwd=source).strip(),
            "source_sha256": snapshot.hexdigest(), "files": {str(p): digest(p) for p in paths}}


def check_jit_diagnostics(value, case, engine):
    if case[0] not in SCRIPT_CASES:
        return
    expected = "DOUBLE" if engine == "AADET" and case[0] in ("forward_call", "lsmc_hard") else engine
    if value.get("backend") != expected or value.get("fallback"):
        raise ValueError(f"unexpected backend for {case} {engine}: {value.get('backend')} {value.get('fallback')}")
    if engine != "JIT":
        return
    if value["worker_bytes"] <= 0 or (case[0] == "calibration_mc" and not value.get("plan_reused")):
        raise ValueError(f"missing workspace or plan reuse for {case}")
    if value.get("isa") not in ("AVX2", "AVX512") or value.get("lanes") not in (4, 8):
        raise ValueError(f"missing structured JIT ISA metadata for {case}")


def check_isa(value, arm, case):
    if arm in ISAS and (value["isa"], value["lanes"]) != (arm, 4 if arm == "AVX2" else 8):
        raise RuntimeError(f"{arm} not available for {case}, got {value['isa']} x{value['lanes']}")


def sample(binary, case, arm, cpus):
    engine = "JIT" if arm in ISAS else arm
    name, threads, size = case
    command = ["/usr/bin/taskset", "-c", ",".join(map(str, cpus[:threads])), str(binary), name, engine, str(size)]
    env = dict(os.environ, DAL_NUM_THREADS=str(threads), DAL_AAD_ENGINE=engine)
    if arm in ISAS:
        env["DAL_JIT_ISA"] = arm
    value = json.loads(capture(command, env=env))
    check_isa(value, arm, case)
    if (value["case"], value["threads"], value["paths"], value["engine"]) != (*case, engine):
        raise ValueError(f"wrong configuration for {case} {engine}")
    if value["warm_ms"] <= 0 or value["cold_ms"] <= 0 or value["peak_kib"] <= 0:
        raise ValueError(f"missing timing or memory for {case}")
    if (value["code_bytes"] > 0) != (engine == "JIT"):
        raise ValueError(f"unconfirmed generated code for {case} {engine}")
    check_jit_diagnostics(value, case, engine)
    return value


def element_tolerance(index, a, wave):
    scale = max(1.0, abs(a))
    if index == 0:
        return 1e-9 * scale
    return (1e-7 if wave else 1e-8) * scale


def verify(left, right, wave=False):
    if len(left) != len(right) or not left:
        raise ValueError("inconsistent output dimension")
    for index, (a, b) in enumerate(zip(left, right)):
        if not math.isfinite(a) or not math.isfinite(b) or abs(a - b) > element_tolerance(index, a, wave):
            raise ValueError(f"mismatch at {index}, {a} vs {b}")


def borderline(ratios):
    return any(1.02 <= r <= 1.06 for r in ratios) or min(ratios) <= 1.04 < max(ratios)


def verdict(ratios, failure):
    if min(ratios) > 1.04:
        return failure
    return "inconclusive" if max(ratios) > 1.04 else "within_limit"


def collect_block(executions, cpus, case, stream, rows, block, pairs):
    wave = case[0] in WAVE_CASES
    for pair in range(pairs):
        for arm in tuple(rows)[::1 if pair % 2 == 0 else -1]:
            binary, mode = executions[arm]
            row = sample(binary, case, mode, cpus)
            stream.write(json.dumps(dict(row, arm=arm, block=block, pair=pair)) + "\n")
            stream.flush()
            rows[arm].append(row)
        reference = next(iter(rows.values()))[0]["result"]
        for samples in rows.values():
            verify(reference, samples[-1]["result"], wave)


def summarize(case, rows, ratios, rss_ratios):
    left, right = rows
    label = f"{right.lower()}_over_{left.lower()}"
    result = {"case": case, "round_" + label: ratios,
              "round_rss_" + label: rss_ratios,
              "status": verdict(ratios, "slower"), "memory_status": verdict(rss_ratios, "higher_rss")}
    for arm in rows:
        result[arm] = {key: median(r[key] for r in rows[arm])
                       for key in ("cold_ms", "warm_ms", "compile_us", "peak_kib", "code_bytes", "worker_bytes",
                                   "lanes", "forward_spills", "reverse_spills")}
        result[arm]["isa"] = rows[arm][0].get("isa", "")
        result[arm]["min_ms"] = min(r["warm_ms"] for r in rows[arm])
    result["speedup"] = result[left]["min_ms"] / result[right]["min_ms"]
    return result


def block_ratio(rows, key, statistic, pairs):
    a, b = (statistic(row[key] for row in rows[arm][-pairs:]) for arm in rows)
    return b / a


def run(executions, cpus, case, stream, pairs):
    rows = {arm: [] for arm in executions}
    ratios, rss_ratios = [], []
    for block in range(4):
        collect_block(executions, cpus, case, stream, rows, block, pairs)
        ratios.append(block_ratio(rows, "warm_ms", min, pairs))
        rss_ratios.append(block_ratio(rows, "peak_kib", median, pairs))
        if block == 1 and not (borderline(ratios) or borderline(rss_ratios)):
            break
    return summarize(case, rows, ratios, rss_ratios)


def resolve_binary(parser, build):
    binary = (build / "dal-cpp/benchmarks/jit_perf/jit_perf").resolve(strict=True)
    if binary.name != "jit_perf" or build not in binary.parents or not binary.is_file():
        parser.error("expected jit_perf inside the selected build tree")
    if "CMAKE_BUILD_TYPE:STRING=Release" not in (build / "CMakeCache.txt").read_text():
        parser.error("a Release build is required")
    return binary


def select_cases(args):
    suites = {"isa": ISA_PLAN, "core": PLAN, "wave": WAVE_PLAN, "business": BUSINESS_PLAN, "all": PLAN + WAVE_PLAN + BUSINESS_PLAN}
    base_plan = suites["all"] if args.cases and args.suite == "core" else suites[args.suite]
    return [c for c in base_plan if not args.cases or c[0] in args.cases]


def select_executions(parser, args):
    binary = resolve_binary(parser, args.build.resolve())
    supplied = (args.baseline_build is not None, args.fixed_isa is not None)
    if not any(supplied):
        arms = ISAS if args.suite == "isa" else ENGINES
        return {arm: (binary, arm) for arm in arms}
    if args.suite != "isa" or not all(supplied):
        parser.error("a fixed ISA comparison requires --suite isa, --baseline-build and --fixed-isa")
    baseline = resolve_binary(parser, args.baseline_build.resolve())
    if binary.samefile(baseline):
        parser.error("the baseline must be a separate build")
    return {"baseline": (baseline, args.fixed_isa), "candidate": (binary, args.fixed_isa)}


def parse_plan():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--suite", choices=("core", "wave", "business", "all", "isa"), default="core",
                        help="benchmark matrix preset (default: core)")
    parser.add_argument("--cases", nargs="+", choices=PRODUCTS + TASKS + WAVE_CASES + BUSINESS_CASES)
    parser.add_argument("--cpus", type=int, nargs="+", help="one logical CPU per physical core")
    parser.add_argument("--baseline-build", type=Path, help="compare two Release builds on one ISA")
    parser.add_argument("--fixed-isa", choices=ISAS, help="required instruction set for both builds")
    parser.add_argument("--check", action="store_true", help="return nonzero on increased warm time, peak RSS or inconclusive comparisons")
    args = parser.parse_args()
    executions = select_executions(parser, args)
    cases = select_cases(args)
    if not cases:
        parser.error("no selected cases in this suite")
    cpus = choose_cpus(parser, args.cpus, cases)
    return args, executions, cpus, cases


def choose_cpus(parser, requested, cases):
    allowed = sorted(os.sched_getaffinity(0))
    cpus = requested or allowed
    if not set(cpus) <= set(allowed) or len(set(cpus)) < max(c[1] for c in cases):
        parser.error("insufficient CPUs for the selected workload")
    return cpus


def fingerprints(args, executions):
    if not args.baseline_build:
        return identity(args.build.resolve(), next(iter(executions.values()))[0])
    return {"baseline": identity(args.baseline_build.resolve(), executions["baseline"][0]),
            "candidate": identity(args.build.resolve(), executions["candidate"][0])}


def main():
    args, executions, cpus, cases = parse_plan()
    args.output.mkdir(parents=True, exist_ok=False)
    before = fingerprints(args, executions)
    arms = tuple(executions)
    pairs = 40 if args.baseline_build else 10
    info = {"host": platform.platform(), "arms": arms, "cpus": cpus, "identity": before, "plan": cases,
            "pairs_per_block": pairs, "fixed_isa": args.fixed_isa}
    (args.output / "metadata.json").write_text(json.dumps(info, indent=2))
    results = []
    with (args.output / "raw.jsonl").open("x") as stream:
        for case in cases:
            row = run(executions, cpus, case, stream, pairs)
            results.append(row)
            print(*case, f'{row["speedup"]:.3f}x', row["status"], f'RSS {row[arms[1]]["peak_kib"]/row[arms[0]]["peak_kib"]:.3f}x',
                  row["memory_status"], flush=True)
    if fingerprints(args, executions) != before:
        raise RuntimeError("source, build configuration or executable changed during sampling")
    (args.output / "summary.json").write_text(json.dumps(results, indent=2))
    return int(args.check and any(r[k] != "within_limit" for r in results for k in ("status", "memory_status")))


if __name__ == "__main__":
    sys.exit(main())
