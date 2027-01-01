#!/usr/bin/env python3
"""Prepare historical benchmark drivers for the paired gate without changing the core."""

import argparse
import difflib
import hashlib
import json
from pathlib import Path


SOURCE_PATH = Path("dal-cpp/benchmarks/rate_risk_perf/genericjointbenchmarks.cpp")
LEGACY_MESSAGE = "Generic joint steady-state overhead exceeds 20 percent"
LEGACY_ASSERTION = f'            REQUIRE(overhead <= 20.0, "{LEGACY_MESSAGE}");\n'
PDE_PATH = Path("dal-cpp/benchmarks/pde_perf/pde_perf.cpp")
# Only this exact transition replaces the unstable three-year explicit rollback.
LEGACY_PDE_SHA256 = "a03e6ab89e3db92ff7a7864552645ceea5b782af392800ae8342b4ebc953afb1"
CORRECTED_PDE_SHA256 = "e9096708968745b8a67736d6cf5fb5fd3362019df6a0371dd4751184fc18390d"


def baseline_source(source_root: Path, path: Path) -> Path:
    source = (source_root / path).resolve()
    if not source.is_relative_to(source_root):
        raise ValueError("Benchmark source escapes the baseline source root")
    return source


def apply_adjustment(source: Path, path: Path, original: bytes, prepared: bytes,
                     evidence_dir: Path, patch_name: str) -> None:
    evidence_dir.mkdir(parents=True, exist_ok=True)
    patch = "".join(difflib.unified_diff(
        original.decode("utf-8").splitlines(keepends=True), prepared.decode("utf-8").splitlines(keepends=True),
        fromfile=f"a/{path.as_posix()}", tofile=f"b/{path.as_posix()}",
    ))
    (evidence_dir / patch_name).write_text(patch, encoding="utf-8")
    manifest = {
        "source": path.as_posix(),
        "adjusted": original != prepared,
        "original_sha256": hashlib.sha256(original).hexdigest(),
        "prepared_sha256": hashlib.sha256(prepared).hexdigest(),
    }
    (evidence_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    if original != prepared:
        source.write_bytes(prepared)
    print(json.dumps(manifest), flush=True)


def prepare_baseline(source_root: Path, evidence_dir: Path) -> None:
    source_root = source_root.resolve()
    source = baseline_source(source_root, SOURCE_PATH)
    original = source.read_bytes()
    text = original.decode("utf-8")
    if text.count(LEGACY_MESSAGE) != text.count(LEGACY_ASSERTION) or text.count(LEGACY_ASSERTION) > 1:
        raise ValueError("Unrecognized historical timing assertion; baseline was not edited")
    prepared = text.replace(LEGACY_ASSERTION, "").encode("utf-8")

    pde = baseline_source(source_root, PDE_PATH)
    baseline = pde.read_bytes()
    current = (Path(__file__).resolve().parents[2] / PDE_PATH).read_bytes()
    if baseline != current and (
        hashlib.sha256(baseline).hexdigest() != LEGACY_PDE_SHA256
        or hashlib.sha256(current).hexdigest() != CORRECTED_PDE_SHA256
    ):
        raise ValueError("Unrecognized PDE benchmark change; baseline was not edited")

    apply_adjustment(source, SOURCE_PATH, original, prepared, evidence_dir, "timing-assertion.patch")
    apply_adjustment(pde, PDE_PATH, baseline, current, evidence_dir / "pde", "explicit-rollback.patch")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    args = parser.parse_args()
    prepare_baseline(args.source_root, args.evidence_dir)


if __name__ == "__main__":
    main()
