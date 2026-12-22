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


def print_table(title, headers, rows, *, alignments=None, min_widths=None, banner=False):
    text_rows = [[str(cell) for cell in row] if row is not None else None for row in rows]
    ncols = len(headers)
    if alignments is None:
        alignments = ["<"] + [">"] * (ncols - 1)
    if min_widths is None:
        min_widths = [0] * ncols

    widths = [max(min_widths[j], len(headers[j])) for j in range(ncols)]
    for row in text_rows:
        if row is None:
            continue
        if len(row) != ncols:
            raise ValueError(f"Row width {len(row)} does not match header width {ncols}")
        for j, cell in enumerate(row):
            widths[j] = max(widths[j], len(cell))

    gutter = "  "
    total_width = sum(widths) + len(gutter) * (ncols - 1)
    sep = "-" * total_width

    def render(cells):
        return gutter.join(f"{cell:{align}{width}}" for cell, align, width in zip(cells, alignments, widths))

    if title:
        if banner:
            bwidth = max(total_width, len(title) + 4)
            print("\n" + "=" * bwidth)
            print(f"  {title}")
            print("=" * bwidth + "\n")
        else:
            print(f"\n{title}")
    print(render(headers))
    print(sep)
    for row in text_rows:
        if row is None:
            print(sep)
        else:
            print(render(row))
    print(sep)


def print_performance_table(rows, *, title="Performance summary"):
    """Print rows of (stage, engine, workload, elapsed_ms[, note]) in a fixed-width table."""
    if not rows:
        return
    normalized = []
    for row in rows:
        if len(row) == 4:
            stage, engine, workload, ms = row
            note = ""
        elif len(row) == 5:
            stage, engine, workload, ms, note = row
        else:
            raise ValueError("Performance row must have 4 or 5 elements")
        normalized.append((stage, engine or "", workload or "", ms, note or ""))

    has_engine = any(r[1] for r in normalized)
    has_workload = any(r[2] for r in normalized)
    has_note = any(r[4] for r in normalized)

    headers = ["Stage"]
    aligns = ["<"]
    mins = [24]
    if has_engine:
        headers.append("Engine")
        aligns.append("<")
        mins.append(10)
    if has_workload:
        headers.append("Workload")
        aligns.append(">")
        mins.append(14)
    headers.append("Elapsed (ms)")
    aligns.append(">")
    mins.append(12)
    if has_note:
        headers.append("Notes")
        aligns.append("<")
        mins.append(12)

    body = []
    for stage, engine, workload, ms, note in normalized:
        cells = [stage]
        if has_engine:
            cells.append(engine or "-")
        if has_workload:
            cells.append(workload or "-")
        cells.append(format_ms(ms))
        if has_note:
            cells.append(note or "-")
        body.append(cells)

    print_table(title, headers, body, alignments=aligns, min_widths=mins)
