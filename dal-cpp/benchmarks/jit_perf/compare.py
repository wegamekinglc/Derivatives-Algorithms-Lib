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
PRODUCTS = ("call", "digital", "asian", "lookback", "upout", "basket", "spread", "bermput", "bermcall", "bermstraddle")
RATES = ("gsr", "cap", "swaption", "gsr3")
GRADIENTS = ("scalar", "vector4", "vector", "vector16")
TASKS = RATES + ("curve",) + GRADIENTS + ("second", "shared")
PLAN = ([(name, 4, 16384) for name in PRODUCTS + RATES] +
        [(name, threads, 65536) for name in ("call", "asian") for threads in (1, 8)] +
        [("call", 1, 256), ("scalar", 1, 32), ("vector", 1, 32)] +
        [(name, 1, 1 if name == "curve" else 8192) for name in TASKS] +
        [(name, 1, 65536) for name in GRADIENTS + ("second",)])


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
    source = Path(__file__).resolve().parents[3]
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


def sample(binary, case, engine, cpus):
    name, threads, size = case
    command = ["/usr/bin/taskset", "-c", ",".join(map(str, cpus[:threads])), str(binary), name, engine, str(size)]
    env = dict(os.environ, DAL_NUM_THREADS=str(threads), DAL_AAD_ENGINE=engine)
    raw = capture(command, env=env)
    value = json.loads(raw)
    if (value["case"], value["threads"], value["paths"], value["engine"]) != (*case, engine):
        raise ValueError(f"wrong configuration for {case} {engine}")
    if value["warm_ms"] <= 0 or value["cold_ms"] <= 0 or value["peak_kib"] <= 0:
        raise ValueError(f"missing timing or memory for {case}")
    if (value["code_bytes"] > 0) != (engine == "JIT"):
        raise ValueError(f"unconfirmed generated code for {case} {engine}")
    return value


def verify(left, right):
    if len(left) != len(right) or not left:
        raise ValueError("inconsistent output dimension")
    for index, (a, b) in enumerate(zip(left, right)):
        if not math.isfinite(a) or not math.isfinite(b) or abs(a - b) > (1e-8 if index else 1e-9):
            raise ValueError(f"mismatch at {index}, {a} vs {b}")


def borderline(ratios):
    return any(1.02 <= r <= 1.06 for r in ratios) or min(ratios) <= 1.04 < max(ratios)


def verdict(ratios, failure):
    if min(ratios) > 1.04:
        return failure
    return "inconclusive" if max(ratios) > 1.04 else "within_limit"


def collect_block(binary, cpus, case, stream, rows, block):
    for pair in range(10):
        for arm in ENGINES[::1 if pair % 2 == 0 else -1]:
            row = sample(binary, case, arm, cpus)
            stream.write(json.dumps(dict(row, block=block, pair=pair)) + "\n")
            stream.flush()
            rows[arm].append(row)
        verify(rows["AADET"][0]["result"], rows["AADET"][-1]["result"])
        verify(rows["AADET"][0]["result"], rows["JIT"][-1]["result"])


def summarize(case, rows, ratios, rss_ratios):
    result = {"case": case, "round_jit_over_aadet": ratios,
              "round_rss_jit_over_aadet": rss_ratios,
              "status": verdict(ratios, "slower"), "memory_status": verdict(rss_ratios, "higher_rss")}
    for arm in ENGINES:
        result[arm] = {key: median(r[key] for r in rows[arm])
                       for key in ("cold_ms", "warm_ms", "compile_us", "peak_kib", "code_bytes", "worker_bytes")}
        result[arm]["min_ms"] = min(r["warm_ms"] for r in rows[arm])
    result["speedup"] = result["AADET"]["min_ms"] / result["JIT"]["min_ms"]
    return result


def block_ratio(rows, key, statistic):
    a, b = (statistic(row[key] for row in rows[arm][-10:]) for arm in ENGINES)
    return b / a


def run(binary, cpus, case, stream):
    rows = {arm: [] for arm in ENGINES}
    ratios, rss_ratios = [], []
    for block in range(4):
        collect_block(binary, cpus, case, stream, rows, block)
        ratios.append(block_ratio(rows, "warm_ms", min))
        rss_ratios.append(block_ratio(rows, "peak_kib", median))
        if block == 1 and not (borderline(ratios) or borderline(rss_ratios)):
            break
    return summarize(case, rows, ratios, rss_ratios)


def parse_plan():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cases", nargs="+", choices=PRODUCTS + TASKS)
    parser.add_argument("--cpus", type=int, nargs="+", help="one logical CPU per physical core")
    parser.add_argument("--check", action="store_true", help="return nonzero on increased warm time, peak RSS or inconclusive comparisons")
    args = parser.parse_args()
    build = args.build.resolve()
    binary = (build / "dal-cpp/benchmarks/jit_perf/jit_perf").resolve(strict=True)
    if binary.name != "jit_perf" or build not in binary.parents or not binary.is_file():
        parser.error("expected jit_perf inside the selected build tree")
    if "CMAKE_BUILD_TYPE:STRING=Release" not in (build / "CMakeCache.txt").read_text():
        parser.error("a Release build is required")
    cases = [c for c in PLAN if not args.cases or c[0] in args.cases]
    cpus = choose_cpus(parser, args.cpus, cases)
    return args, build, binary, cpus, cases


def choose_cpus(parser, requested, cases):
    allowed = sorted(os.sched_getaffinity(0))
    cpus = requested or allowed
    if not set(cpus) <= set(allowed) or len(set(cpus)) < max(c[1] for c in cases):
        parser.error("insufficient CPUs for the selected workload")
    return cpus


def main():
    args, build, binary, cpus, cases = parse_plan()
    args.output.mkdir(parents=True, exist_ok=False)
    before = identity(build, binary)
    info = {"host": platform.platform(), "cpus": cpus, "identity": before, "plan": cases}
    (args.output / "metadata.json").write_text(json.dumps(info, indent=2))
    results = []
    with (args.output / "raw.jsonl").open("x") as stream:
        for case in cases:
            row = run(binary, cpus, case, stream)
            results.append(row)
            print(*case, f'{row["speedup"]:.3f}x', row["status"], f'RSS {row["JIT"]["peak_kib"]/row["AADET"]["peak_kib"]:.3f}x',
                  row["memory_status"], flush=True)
    if identity(build, binary) != before:
        raise RuntimeError("source, build configuration or executable changed during sampling")
    (args.output / "summary.json").write_text(json.dumps(results, indent=2))
    return int(args.check and any(r[k] != "within_limit" for r in results for k in ("status", "memory_status")))


if __name__ == "__main__":
    sys.exit(main())
