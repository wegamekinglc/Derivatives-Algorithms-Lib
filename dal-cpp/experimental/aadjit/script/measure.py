"""Matched DAL Script MC measurements. Use an idle Linux x86-64 machine."""

import argparse
import hashlib
import itertools
import json
import math
import os
from pathlib import Path
import platform
import subprocess
import time

SOURCE = Path(__file__).resolve().parent
ENGINES = ("adept", "aadet", "jit")
WORKERS = (1, 4, 8)
ORDERS = tuple(itertools.permutations(ENGINES))
SAMPLES = 10
ROUNDS = 2


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def capture(*args, **kw):
    return subprocess.check_output(args, text=True, **kw)


def environment(build, suite="script"):
    source = SOURCE.parent / suite
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    for entry in ("CMAKE_BUILD_TYPE:STRING=Release", "CMAKE_GENERATOR:INTERNAL=Ninja",
                  "DAL_CPP_BUILD_BENCHMARKS:BOOL=ON", "DAL_BUILD_PUBLIC:BOOL=OFF",
                  f"CMAKE_HOME_DIRECTORY:INTERNAL={SOURCE.parent}"):
        if entry not in cache:
            raise ValueError(f"Expected {entry}")
    files = [*SOURCE.glob("*.cpp"), *SOURCE.glob("*.hpp"), SOURCE / "CMakeLists.txt", Path(__file__),
             SOURCE.parent / "CMakeLists.txt", SOURCE.parent / "jit.hpp", SOURCE.parent / "workload.hpp",
             SOURCE.parent.parent / "primalreplay" / "replaygraph.hpp"]
    libraries = [build / "libadept_scalar.a", build / "dal/dal-cpp/libdal_cpp.a", build / "script/libscript_common.a"]
    if suite == "extended":
        files.extend([*source.glob("*.cpp"), *source.glob("*.hpp"), source / "CMakeLists.txt"])
        libraries.append(build / "extended/libextended_common.a")
    binaries = {arm: digest(build / suite / f"{suite}_{arm}") for arm in ENGINES}
    commands = [row for row in json.loads((build / "compile_commands.json").read_text())
                if Path(row["file"]).parent == source]
    compiler = next(row.split("=", 1)[1] for row in cache if row.startswith("CMAKE_CXX_COMPILER:"))
    return dict(suite=suite, revision=capture("git", "-C", SOURCE, "rev-parse", "HEAD").strip(),
                sources={str(p): digest(p) for p in files}, binaries=binaries, commands=commands,
                libraries={str(p): digest(p) for p in libraries},
                compiler=capture(compiler, "--version").splitlines()[0], kernel=platform.release(),
                cpu=next(s for s in Path("/proc/cpuinfo").read_text().splitlines() if s.startswith("model name")),
                affinity=sorted(os.sched_getaffinity(0)), build=str(build))


def sample(build, case, paths, threads, cpus, arm, suite):
    env = dict(os.environ, DAL_NUM_THREADS=str(threads), OMP_NUM_THREADS="1")
    raw = capture("taskset", "-c", ",".join(map(str, cpus[:threads])), build / suite / f"{suite}_{arm}",
                  case, str(paths), env=env)
    row = json.loads(raw)
    if (row["product"], row["paths"], row["threads"]) != (case, paths, threads):
        raise ValueError(row)
    if len(row["result"]) != 5 or not all(map(math.isfinite, row["result"])):
        raise ValueError(row)
    if not (row["warm_ns"] > 0 and row["peak_rss_kib"] > 0 and row["cold_ns"] > row["script_ns"] > 0):
        raise ValueError(row)
    return raw, row


def collect(build, output, cpus, case, paths, suite):
    rows = []
    reference = None
    orders = list(range(len(WORKERS)))
    for i in range(SAMPLES * ROUNDS):
        order = ORDERS[(i // 2) % len(ORDERS)]
        for j in orders:
            threads = WORKERS[j]
            triple = {}
            for arm in (order if i % 2 == 0 else reversed(order)):
                raw, row = sample(build, case, paths, threads, cpus, arm, suite)
                (output / f"{i:02d}-{threads}-{arm}.json").write_text(raw)
                triple[arm] = row
            if reference is None:
                reference = triple
            for arm in ENGINES:
                row = triple[arm]
                for actual, expected in zip(row["result"], reference["aadet"]["result"]):
                    if abs(actual - expected) > 2e-10 * max(1.0, abs(actual), abs(expected)):
                        raise ValueError(f"PV or Greek mismatch {output} {arm} {actual} vs {expected}")
                if row["steps"] != reference["aadet"]["steps"]:
                    raise ValueError("Inconsistent simulation dimensions")
                if suite == "extended" and (row["training_ns"] > 0) != case.startswith("berm"):
                    raise ValueError("Unexpected LSMC training measurement")
            code = reference["jit"]["code_bytes"]
            workspace = reference["jit"]["used_bytes"] - code
            if (code <= 0 or workspace <= 0 or triple["jit"]["code_bytes"] != code or
                    triple["jit"]["used_bytes"] != code + threads * workspace):
                raise ValueError("Expected one JIT program and separate workspaces")
            rows.append(dict(index=i, threads=threads, engines=triple, load=os.getloadavg()))
        orders = orders[1:] + orders[:1]
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--suite", choices=("script", "extended"), default="script")
    args = parser.parse_args()
    suite = args.suite
    build = args.build.resolve()
    before = environment(build, suite)
    cpus = before["affinity"]
    if len(cpus) != max(WORKERS):
        raise ValueError("Use taskset with eight distinct physical cores")
    cases = capture(build / suite / f"{suite}_jit", "--list").splitlines()
    if len(set(cases)) != len(cases) or len(cases) < 10:
        raise ValueError("Expected at least ten distinct products")
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output / "environment.json").write_text(json.dumps(before, indent=2))
    pattern = "^(AadJitTest|ScriptJitTest|ExtendedJitTest)" if suite == "extended" else "^(AadJitTest|ScriptJitTest)"
    tests = capture("ctest", "--test-dir", build, "-R", pattern, "-V", "--no-tests=error")
    if suite == "extended":
        for threads in (1, 8):
            tests += capture("taskset", "-c", ",".join(map(str, cpus[:threads])),
                             build / "extended/extended_jit_tests", env=dict(os.environ, DAL_NUM_THREADS=str(threads)))
    (args.output / "tests.txt").write_text(tests)
    jobs = [(c, 16384) for c in cases]
    if suite == "script":
        jobs.extend([("call", 1024), ("phoenix", 1024)])
    else:
        jobs.extend([("basket", 1024), ("bermput", 1024), ("swaption", 1024)])
    for case, paths in jobs:
        dest = args.output / f"{case}-{paths}"
        dest.mkdir()
        print(time.strftime("%H:%M:%S"), dest.name, flush=True)
        rows = collect(build, dest, cpus, case, paths, suite)
        (dest / "results.json").write_text(json.dumps(rows, indent=2))
    if before != environment(build, suite):
        raise RuntimeError("Source or binary changed during measurement")
    (args.output / "complete.json").write_text(json.dumps(jobs))


if __name__ == "__main__":
    main()
