"""Time backend translation units and relinks against the measured DAL build."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shlex
from tempfile import TemporaryDirectory
import time

from measure import ENGINES, ORDERS, ROUNDS, SAMPLES, SOURCE, capture, digest, environment


def link_command(build, suite, arm):
    lines = capture("ninja", "-C", build, "-t", "commands", f"{suite}_{arm}").splitlines()
    link = shlex.split(next(line for line in lines if f" -o {suite}/{suite}_{arm} " in line))
    if link[:2] != [":", "&&"] or link[-2:] != ["&&", ":"]:
        raise ValueError("Unexpected Ninja linker command")
    link = [s for s in link[2:-2] if not s.startswith("-Wl,--dependency-file=")]
    return link


def commands(build, meta, arm, scratch):
    suite = meta["suite"]
    source = SOURCE.parent / suite
    unit = next(row for row in meta["commands"] if Path(row["file"]) == source / f"{arm}.cpp")
    compile_args = shlex.split(unit["command"])
    obj = str(scratch / f"{arm}.cpp.o")
    compile_args[compile_args.index("-o") + 1] = obj
    link = link_command(build, suite, arm)
    exe = scratch / f"{suite}_{arm}"
    link[link.index("-o") + 1] = str(exe)
    # Each archive contains exactly the backend object. Keep the measured build untouched.
    prefix = "extended_mc" if suite == "extended" else "mc"
    link[link.index(f"{suite}/lib{prefix}_{arm}.a")] = obj
    return compile_args, link, exe


def run_lane(cpu, lane, build, meta, output):
    env = dict(os.environ, CCACHE_DISABLE="1")
    with TemporaryDirectory(dir=output) as tmp:
        jobs = {arm: commands(build, meta, arm, Path(tmp)) for arm in ENGINES}
        for i in range(2 * lane, SAMPLES * ROUNDS, SAMPLES):
            order = ORDERS[(i // 2) % len(ORDERS)]
            for j in (i, i + 1):
                for arm in (order if j == i else reversed(order)):
                    compile_args, link, exe = jobs[arm]
                    sample = {"index": j, "arm": arm, "cpu": cpu, "commands": [compile_args, link]}
                    peak = 0
                    for key, command in (("compile_ns", compile_args), ("link_ns", link)):
                        start = time.perf_counter_ns()
                        log = capture("taskset", "-c", str(cpu), "/usr/bin/time", "-f", "%M", *command,
                                      cwd=build, env=env, merge_errors=True)
                        sample[key] = time.perf_counter_ns() - start
                        sample[key + "_log"] = log
                        peak = max(peak, int(log.splitlines()[-1]))
                    sample["build_ns"] = sample["compile_ns"] + sample["link_ns"]
                    sample["compiler_kib"] = peak
                    sample["hash"] = digest(exe)
                    if sample["hash"] != meta["binaries"][arm]:
                        raise ValueError(f"Different executable for {arm}")
                    (output / f"{j:02d}-{arm}.json").write_text(json.dumps(sample, indent=2))
                    print(time.strftime("%H:%M:%S"), cpu, j, arm, round(sample["build_ns"] / 1e9, 2), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    args = parser.parse_args()
    meta = json.loads((args.run / "environment.json").read_text())
    build = Path(meta["build"])
    cpus = meta["affinity"][:SAMPLES // 2]
    if environment(build, meta["suite"]) != meta or not (args.run / "complete.json").is_file():
        raise ValueError("Use the completed runtime study with the same build and CPU set")
    output = (args.run / "build").resolve()
    output.mkdir()
    (output / "sampler.txt").write_text(digest(Path(__file__)))
    # One sequential job per core. Reverse each matched triple on that core.
    with ThreadPoolExecutor(len(cpus)) as pool:
        futures = [pool.submit(run_lane, cpu, i, build, meta, output) for i, cpu in enumerate(cpus)]
        for future in futures:
            future.result()
    if environment(build, meta["suite"]) != meta:
        raise RuntimeError("Source or binary changed during build timing")
    rows = [json.loads(p.read_text()) for p in sorted(output.glob("*.json"))]
    (output / "results.json").write_text(json.dumps(rows, indent=2))


if __name__ == "__main__":
    main()
