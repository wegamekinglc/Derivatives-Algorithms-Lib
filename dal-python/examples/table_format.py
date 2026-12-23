"""Aligned fixed-width table formatting and high-resolution timing helpers for Python examples."""

import os
from statistics import median
from time import perf_counter_ns

from float_format import format_float


def current_aad_engine():
    return os.environ.get("DAL_AAD_ENGINE") or "JIT"


def format_ms(value):
    return format_float(value, 3)


def format_speedup(ratio):
    return f"{format_float(ratio, 2)}x"


def measure_ms(fn):
    start = perf_counter_ns()
    result = fn()
    return result, (perf_counter_ns() - start) / 1e6


def measure_median_ms(fn, *, warmup=1, rounds=5):
    result = None
    for _ in range(warmup):
        result = fn()
    samples = []
    for _ in range(rounds):
        start = perf_counter_ns()
        result = fn()
        samples.append((perf_counter_ns() - start) / 1e6)
    return result, median(samples)


def _compute_widths(headers, text_rows, min_widths):
    ncols = len(headers)
    widths = [max(min_widths[j], len(headers[j])) for j in range(ncols)]
    for row in text_rows:
        if row is None:
            continue
        if len(row) != ncols:
            raise ValueError(f"Row width {len(row)} does not match header width {ncols}")
        for j, cell in enumerate(row):
            widths[j] = max(widths[j], len(cell))
    return widths


def _print_title(title, total_width, banner):
    if not title:
        return
    if banner:
        bwidth = max(total_width, len(title) + 4)
        print("\n" + "=" * bwidth)
        print(f"  {title}")
        print("=" * bwidth + "\n")
    else:
        print(f"\n{title}")


def _render_row(cells, alignments, widths, gutter="  "):
    return gutter.join(f"{cell:{align}{width}}" for cell, align, width in zip(cells, alignments, widths))


def print_table(title, headers, rows, *, alignments=None, min_widths=None, banner=False):
    text_rows = [[str(cell) for cell in row] if row is not None else None for row in rows]
    ncols = len(headers)
    alignments = alignments if alignments is not None else ["<"] + [">"] * (ncols - 1)
    min_widths = min_widths if min_widths is not None else [0] * ncols

    widths = _compute_widths(headers, text_rows, min_widths)
    total_width = sum(widths) + 2 * (ncols - 1)
    sep = "-" * total_width

    _print_title(title, total_width, banner)
    print(_render_row(headers, alignments, widths))
    print(sep)
    for row in text_rows:
        print(sep if row is None else _render_row(row, alignments, widths))
    print(sep)


def _normalize_perf_row(row):
    if len(row) == 4:
        stage, engine, workload, ms = row
        return stage, engine or "", workload or "", ms, ""
    if len(row) == 5:
        stage, engine, workload, ms, note = row
        return stage, engine or "", workload or "", ms, note or ""
    raise ValueError("Performance row must have 4 or 5 elements")


def _perf_columns(normalized):
    has_engine = any(r[1] for r in normalized)
    has_workload = any(r[2] for r in normalized)
    has_note = any(r[4] for r in normalized)
    specs = [("Stage", "<", 24)]
    if has_engine:
        specs.append(("Engine", "<", 10))
    if has_workload:
        specs.append(("Workload", ">", 14))
    specs.append(("Elapsed (ms)", ">", 12))
    if has_note:
        specs.append(("Notes", "<", 12))
    return (has_engine, has_workload, has_note), specs


def _format_perf_cells(row, flags):
    stage, engine, workload, ms, note = row
    has_engine, has_workload, has_note = flags
    cells = [stage]
    if has_engine:
        cells.append(engine or "-")
    if has_workload:
        cells.append(workload or "-")
    cells.append(format_ms(ms))
    if has_note:
        cells.append(note or "-")
    return cells


def print_performance_table(rows, *, title="Performance summary"):
    """Print rows of (stage, engine, workload, elapsed_ms[, note]) in a fixed-width table."""
    if not rows:
        return
    normalized = [_normalize_perf_row(row) for row in rows]
    flags, specs = _perf_columns(normalized)
    headers = [s[0] for s in specs]
    aligns = [s[1] for s in specs]
    mins = [s[2] for s in specs]
    body = [_format_perf_cells(row, flags) for row in normalized]
    print_table(title, headers, body, alignments=aligns, min_widths=mins)
