"""Collect matched, single-process samples from an isolated Release Ninja build."""

import argparse
import hashlib
import itertools
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import time


ENGINES = ("adept", "aadet", "jit")
CASES = ((1, 65536), (12, 4), (12, 256), (12, 1024), (12, 65536), (52, 65536))
SCALING_CASES = ((1, 65536), (12, 1024), (12, 65536), (52, 65536))
ROUNDS = 2
SAMPLES = 10
SOURCE = Path(__file__).resolve().parent


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def capture(*args, env=None):
    process = subprocess.run(args, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if process.returncode:
        raise RuntimeError(f"Failed command {args}\n{process.stdout}")
    return process.stdout


def metadata(build):
    cache = (build / "CMakeCache.txt").read_text()
    for expected in ("CMAKE_BUILD_TYPE:STRING=Release", "CMAKE_GENERATOR:INTERNAL=Ninja",
                     f"CMAKE_HOME_DIRECTORY:INTERNAL={SOURCE}", "DAL_CPP_BUILD_BENCHMARKS:BOOL=ON"):
        if expected not in cache.splitlines():
            raise ValueError(f"Expected {expected}")
    files = [*SOURCE.glob("*.cpp"), *SOURCE.glob("*.hpp"), SOURCE / "CMakeLists.txt", Path(__file__),
             SOURCE.parent / "primalreplay" / "replaygraph.hpp"]
    compiler = next(line.split("=", 1)[1] for line in cache.splitlines() if line.startswith("CMAKE_CXX_COMPILER:"))
    return {
        "revision": capture("git", "-C", SOURCE, "rev-parse", "HEAD").strip(),
        "sources": {f.name: digest(f) for f in files},
        "build": str(build), "source": str(SOURCE), "kernel": platform.release(),
        "compiler": capture(compiler, "--version").splitlines()[0],
        "cmake": capture("cmake", "--version").splitlines()[0],
        "cpu": next(line for line in Path("/proc/cpuinfo").read_text().splitlines() if line.startswith("model name")),
        "affinity": sorted(os.sched_getaffinity(0)), "threads": "per sample", "places": os.environ["OMP_PLACES"],
        "binaries": {arm: digest(build / f"{arm}_study") for arm in ENGINES},
        "libraries": {p.name: digest(p) for p in (build / "libadept_scalar.a", build / "dal/dal-cpp/libdal_cpp.a")},
        "commands": [row["command"] for row in json.loads((build / "compile_commands.json").read_text())
                     if Path(row["file"]) == SOURCE / "study.cpp"],
    }


def compile_sample(build, arm, raw):
    target = f"{arm}_study"
    # Invalidate only this consumer, keeping the prebuilt DAL and Adept libraries.
    (build / "CMakeFiles" / f"{target}.dir" / "study.cpp.o").unlink()
    start = time.perf_counter_ns()
    log = capture("/usr/bin/time", "-f", "%M", "cmake", "--build", build, "--target", target, "-j1")
    elapsed = time.perf_counter_ns() - start
    raw.write_text(log)
    return {"build_ns": elapsed, "compiler_kib": int(log.splitlines()[-1])}


def run_sample(build, arm, raw, steps, paths, workers):
    env = dict(os.environ, DAL_NUM_THREADS=str(workers), OMP_NUM_THREADS=str(workers))
    output = capture(build / f"{arm}_study", str(steps), str(paths), str(workers), env=env)
    raw.write_text(output)
    row = json.loads(output)
    if row["threads"] != workers or row["cpus"] != sorted(os.sched_getaffinity(0))[:workers]:
        raise ValueError(f"Unexpected worker affinity in {raw}")
    if (row["steps"], row["paths"]) != (steps, paths) or len(row["result"]) != 5:
        raise ValueError(f"Unexpected result in {raw}")
    if not all(math.isfinite(x) for x in row["result"]) or not 0 < row["used_bytes"] <= row["reserved_bytes"]:
        raise ValueError(f"Invalid prices, risks or memory in {raw}")
    return row


def compare(triples):
    error = 0.0
    for values in zip(*(triple[arm]["result"] for triple in triples for arm in ENGINES)):
        spread = max(values) - min(values)
        if spread > 2e-10 * max(1.0, *map(abs, values)):
            raise ValueError(f"Price or risk mismatch {values}")
        error = max(error, spread)
    return error


def collect(build, output, case, identities, counts):
    names = {}
    results = {}
    for workers in counts:
        name = f"{case[0]} steps, {case[1]} paths, {workers} threads" if case else "build"
        names[workers] = name
        results[name] = {"samples": [], "max_error": 0.0}
        (output / "raw" / name).mkdir(parents=True)
    orders = tuple(itertools.permutations(ENGINES))
    for i in range(ROUNDS * SAMPLES):
        order = orders[(i // 2) % len(orders)]
        shift = i % len(counts)
        for workers in counts[shift:] + counts[:shift]:
            name = names[workers]
            triple = {}
            for arm in (order if i % 2 == 0 else reversed(order)):
                path = output / "raw" / name / f"{i:02d}-{arm}.txt"
                if case:
                    triple[arm] = run_sample(build, arm, path, *case, workers)
                else:
                    triple[arm] = compile_sample(build, arm, path)
                    if digest(build / f"{arm}_study") != identities[arm]:
                        raise RuntimeError(f"Binary changed for {arm}")
            results[name]["samples"].append(triple)
        if case:
            reference = results[names[1]]["samples"][0]
            error = compare([reference, *(data["samples"][-1] for data in results.values())])
            for data in results.values():
                data["max_error"] = max(data["max_error"], error)
                data["load_average"] = os.getloadavg()
                for arm in ENGINES:
                    first, last = reference[arm], data["samples"][-1][arm]
                    if last["code_bytes"] != first["code_bytes"]:
                        raise ValueError("Generated code size changed with worker count")
                    if arm == "jit" and last["used_bytes"] != first["code_bytes"] + last["threads"] * (first["used_bytes"] - first["code_bytes"]):
                        raise ValueError("Expected one JIT code buffer and one workspace per worker")
    return results


def minima(rows, arm, key):
    return [min(row[arm][key] for row in rows[i:i + SAMPLES]) for i in range(0, len(rows), SAMPLES)]


def report(results):
    lines = ["# AADET, Adept and AVX2 JIT", "",
             "Each timing uses the best of two rounds of ten interleaved processes. "
             "Memory shows the median and maximum high-water mark in KiB. "
             "Cold includes construction. All run times exclude random number generation.", ""]
    for name, data in results.items():
        rows = data["samples"]
        lines.extend([f"## {name}", ""])
        if name != "build":
            lines.extend([f"Maximum absolute difference across price and risks is {data['max_error']:.3g}.", ""])
        for arm in ENGINES:
            first = rows[0][arm]
            rss = [r[arm]["compiler_kib" if name == "build" else "peak_rss_kib"] for r in rows]
            memory = f"peak RSS median {statistics.median(rss):g} KiB, maximum {max(rss)} KiB"
            if name != "build":
                memory += (f", payload {first['used_bytes']} B, capacity {first['reserved_bytes']} B, "
                           f"code within payload {first['code_bytes']} B, object {first['object_bytes']} B")
            lines.append(f"- {arm} {memory}.")
        lines.append("")
        for key in (("build_ns",) if name == "build" else ("setup_ns", "emit_ns", "cold_ns", "warm_ns")):
            best = {arm: minima(rows, arm, key) for arm in ENGINES}
            lines.append(f"**{key}**")
            lines.append("")
            for arm, times in best.items():
                if min(times) > 0:
                    lines.append(f"- {arm} {min(times):.1f} ns overall, rounds {times[0]:.1f} and {times[1]:.1f}.")
                if arm != "jit" and min(times) > 0:
                    delta = [(j / a - 1) * 100 for a, j in zip(times, best["jit"])]
                    verdict = "faster" if max(delta) < -4 else "slower" if min(delta) > 4 else "inconclusive"
                    lines.append(f"  Relative speed of the JIT arm {min(times) / min(best['jit']):.3f}x, "
                                 f"round deltas {delta[0]:+.2f}% and {delta[1]:+.2f}% ({verdict}).")
            lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--scaling", action="store_true", help="Compare 1, 4 and 8 workers using the same built binaries")
    args = parser.parse_args()
    build = args.build.resolve()
    counts = (1, 4, 8) if args.scaling else (1,)
    cpus = sorted(os.sched_getaffinity(0))
    if len(cpus) != max(counts):
        raise ValueError(f"Pin the runner to {max(counts)} distinct AVX2 cores with taskset")
    places = ",".join("{" + str(cpu) + "}" for cpu in cpus)
    os.environ.update(OMP_DYNAMIC="FALSE", OMP_PLACES=places, OMP_PROC_BIND="close", CCACHE_DISABLE="1")
    before = metadata(build)
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output / "environment.json").write_text(json.dumps(before, indent=2) + "\n")
    check = capture("ctest", "--test-dir", build, "-R", "^AadJitTest", "--no-tests=error", "--output-on-failure")
    (args.output / "tests.txt").write_text(check)
    results = {}
    for case in (SCALING_CASES if args.scaling else (*CASES, None)):
        print(case or "build", flush=True)
        results.update(collect(build, args.output, case, before["binaries"], counts))
        (args.output / "results.json").write_text(json.dumps(results, indent=2) + "\n")
    if before != metadata(build):
        raise RuntimeError("Source or build drift during measurement")
    (args.output / "summary.md").write_text(report(results))


if __name__ == "__main__":
    main()
