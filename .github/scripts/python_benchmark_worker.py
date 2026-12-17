#!/usr/bin/env python3
"""Load one explicitly selected DAL build in a fresh benchmark process."""

import argparse
import hashlib
import json
import sys
import time
from importlib.machinery import EXTENSION_SUFFIXES
from pathlib import Path
from tempfile import TemporaryDirectory


def package_sources(root):
    sources = {}
    for path in sorted(root.rglob("*.py")):
        if not path.is_file() or "__pycache__" in path.relative_to(root).parts:
            continue
        if not path.resolve().is_relative_to(root):
            raise ValueError(f"DAL Python package source escaped the selected build: {path}")
        sources[path.relative_to(root).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return sources


def verify_package_sources(root, before):
    after = package_sources(root)
    if before != after:
        changed = sorted(
            path for path in before.keys() | after.keys()
            if before.get(path) != after.get(path)
        )
        raise ValueError(f"DAL Python package sources changed during sampling: {', '.join(changed)}")
    for name, module in sys.modules.items():
        if name != "dal" and not name.startswith("dal."):
            continue
        verify_module_path(root, before, getattr(module, "__file__", None))


def verify_module_path(root, sources, filename):
    if filename is None:
        return
    path = Path(filename)
    if not path.is_relative_to(root) or not path.resolve().is_relative_to(root):
        raise ValueError(f"DAL import escaped the selected build: {path}")
    if (
        path.relative_to(root).as_posix() not in sources
        and not filename.endswith(tuple(EXTENSION_SUFFIXES))
    ):
        raise ValueError(f"DAL import has no Python package source: {path}")


def record_elapsed(output, started, package_root, sources_before):
    # Per-worker wall time makes timeout headroom erosion visible in the
    # archived raw reports. Optional top-level field: the gate's validate_report
    # ignores unknown keys, so older checkers keep accepting the report.
    path = output / "results.json"
    report = json.loads(path.read_text(encoding="utf-8"))
    report["elapsed_seconds"] = round(time.monotonic() - started, 3)
    try:
        if sources_before is not None:
            verify_package_sources(package_root, sources_before)
            report["environment"]["dal_package_sha256"] = sources_before
    except (OSError, ValueError) as error:
        report["status"] = "failed"
        report["error"] = str(error)
        raise
    finally:
        path.write_text(
            json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8"
        )


def main():
    started = time.monotonic()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", type=Path, required=True)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--inventory", action="store_true")
    parser.add_argument("--case", action="append", default=[])
    parser.add_argument("--aa-diagnostic", action="store_true")
    args = parser.parse_args()
    if args.aa_diagnostic:
        # Read source in A/A even when a build already has bytecode caches.
        with TemporaryDirectory() as cache:
            sys.pycache_prefix = cache
            sys.dont_write_bytecode = True
            return run(args, started)
    return run(args, started)


def verify_dal_import(dal, package_root):
    if not any(
        str(dal._dal.__file__).endswith(suffix) for suffix in EXTENSION_SUFFIXES
    ):
        raise ValueError("DAL benchmark requires the compiled native extension")
    for path in (dal.__file__, dal._dal.__file__):
        if not Path(path).resolve().is_relative_to(package_root):
            raise ValueError(f"DAL import escaped the selected build: {path}")


def run(args, started):
    package = args.package.resolve()
    package_root = package / "dal"
    if not (package_root / "__init__.py").is_file():
        raise ValueError(f"build-tree DAL package missing: {package}")
    sources_before = (
        package_sources(package_root) if args.aa_diagnostic and not args.inventory else None
    )
    sys.path[:0] = [str(package), str(args.suite.resolve())]
    import dal

    verify_dal_import(dal, package_root)
    from dal_benchmarks.cases import build_cases
    from dal_benchmarks.runner import main as run_benchmarks

    if args.inventory:
        args.output.mkdir(parents=True, exist_ok=True)
        manifest = [case.description() for case in build_cases(smoke=False)]
        (args.output / "inventory.json").write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
        )
        return 0
    options = ["--samples", "1", "--warmups", "2", "--output-dir", str(args.output)]
    for name in args.case:
        options.extend(["--case", name])
    exit_code = run_benchmarks(options)
    record_elapsed(args.output, started, package_root, sources_before if exit_code == 0 else None)
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
