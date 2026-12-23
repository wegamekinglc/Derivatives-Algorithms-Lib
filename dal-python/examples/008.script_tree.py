# -*- coding: utf-8 -*-
"""Visualize a script product with the width-aware Unicode tree dump.

``Product_DebugTree`` renders the parsed product as a human-friendly tree:
statements collapse to inline math while they fit the width budget
(``width``, default 125) and expand into box-drawing branches otherwise;
``if`` branches are marked with ``▶`` (then) / ``▷`` (else) and fuzzy
comparisons show their smoothing as ``⟨ε=0.1⟩``. ``ascii=True`` switches to
a pure-ASCII fallback for constrained consoles.

Unicode output needs a UTF-8 terminal (on Windows, Windows Terminal or
``chcp 65001``). Machine consumers should use ``Product_DebugJson`` instead.
"""

import sys

from dal import *
from table_format import measure_median_ms, print_performance_table, print_table

if sys.platform == "win32":
    #  Render the box-drawing glyphs on a UTF-8 capable Windows console
    sys.stdout.reconfigure(encoding="utf-8")

event_dates = [
    # macro definition for `BARRIER` and `STRIKE` constants
    "BARRIER",
    "STRIKE",
    # initialization
    Date_(2022, 9, 25),
    # monitor periods -- quarterly over one year keeps the demo output compact
    "START: 2022-09-25\nEND: 2023-09-25\nFREQ: 3M",
    # final payoff
    Date_(2023, 9, 25),
]
events = [
    "150.00",
    "120.00",
    "alive = 1",
    "IF spot() > BARRIER:0.1 THEN alive = 0 END",
    "IF spot() > BARRIER:0.1 THEN alive = 0 END uoc pays alive * MAX(spot() - STRIKE, 0.0)",
]

EvaluationDate_Set(Date_(2022, 9, 25))
product, parse_ms = measure_median_ms(lambda: Product_New(event_dates, events), warmup=1, rounds=5)

wide, wide_ms = measure_median_ms(lambda: Product_DebugTree(product), warmup=1, rounds=5)
narrow, narrow_ms = measure_median_ms(lambda: Product_DebugTree(product, width=40), warmup=1, rounds=5)
ascii_tree, ascii_ms = measure_median_ms(lambda: Product_DebugTree(product, ascii=True, width=40), warmup=1, rounds=5)

print("=== Unicode tree (width = 125) ===")
print(wide)

print("=== Unicode tree (width = 40) ===")
print(narrow)

print("=== ASCII tree (width = 40) ===")
print(ascii_tree)

print_table(
    "Script tree rendering summary",
    ["Render mode", "Lines", "Chars"],
    [
        ["Unicode (width=125)", len(wide.splitlines()), len(wide)],
        ["Unicode (width=40)", len(narrow.splitlines()), len(narrow)],
        ["ASCII (width=40)", len(ascii_tree.splitlines()), len(ascii_tree)],
    ],
    alignments=["<", ">", ">"],
    min_widths=[22, 8, 8],
)
print_performance_table(
    [
        ("Product_New (parse + compile)", "Script", "UOC quarterly", parse_ms, "median of 5"),
        ("Product_DebugTree (wide)", "Unicode", "width=125", wide_ms, "median of 5"),
        ("Product_DebugTree (narrow)", "Unicode", "width=40", narrow_ms, "median of 5"),
        ("Product_DebugTree (ASCII)", "ASCII", "width=40", ascii_ms, "median of 5"),
    ]
)
