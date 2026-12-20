"""Collect additional independent pairs for inconclusive comparisons."""

import argparse
import json
from pathlib import Path

from summarize import FIELDS, ROUNDS, SAMPLES, WORKERS, read, summarize
from measure import environment, sample


def verify(row, entry, case, a):
    if any(abs(v-entry[k]) > 2e-10 * max(1.0, abs(v)) for v, k in zip(row["result"], FIELDS)):
        raise ValueError(f"Result changed for {case} {a}")


def collect_pairs(folder, meta, case, n, t, entry):
    build, arm = Path(meta["build"]), entry["engine"]
    pairs = []
    for i in range(SAMPLES * ROUNDS):
        pair = {}
        for a in ((arm, "jit") if i % 2 == 0 else ("jit", arm)):
            raw, row = sample(build, case, n, t, meta["affinity"], a, "extended")
            (folder / f"{i:02d}-{a}.json").write_text(raw)
            verify(row, entry, case, a)
            pair[a] = row
        pairs.append(pair)
    return pairs


def inconclusive(entry):
    return [p for p in ("warm", "cold") if entry[p + "_jit_verdict"] == "inconclusive"]


def confirm(run):
    meta = read(run / "environment.json")
    build = Path(meta["build"])
    if meta["suite"] != "extended" or environment(build, "extended") != meta:
        raise ValueError("Expected the original binaries, sources and CPU set")
    out = run / "confirmation"
    out.mkdir()
    checks = []
    for case, n in read(run / "complete.json"):
        for t in WORKERS:
            group = summarize(run, case, n, t, FIELDS)
            for entry in group[:-1]:
                phases = inconclusive(entry)
                if not phases:
                    continue
                arm = entry["engine"]
                folder = out / f"{case}-{n}-{t}-{arm}"
                folder.mkdir()
                pairs = collect_pairs(folder, meta, case, n, t, entry)
                checks.append(dict(case=case, paths=n, threads=t, arm=arm, phases=phases, pairs=pairs))
                print(folder.name, phases)
    if environment(build, "extended") != meta:
        raise ValueError("Benchmark inputs changed during confirmation")
    (out / "results.json").write_text(json.dumps(checks, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    confirm(parser.parse_args().run)
