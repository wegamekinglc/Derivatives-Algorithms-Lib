"""Combine frozen M3 controls with the rolling-principal cashflow oracle."""

import argparse
from decimal import Decimal, localcontext
import hashlib
import json
from pathlib import Path


def literal(value):
    return f"{Decimal(value):.30e}L"


def mtm_values(case):
    values = case["values"]
    if len(values) != 4 or not all(value["passed"] for value in values):
        raise ValueError(f"Unqualified MTM reference: {case['id']}")
    return [{"oracle": rows, "wide": value["wide"], "e_oracle": value["oracle_indicator"]}
            for value, rows in zip(values, zip(*case["oracle_refinements"]), strict=True)]


def expectation_lines(record, cases):
    mode, leg, direction, *scenario = record["id"].split("-")
    zero = scenario[0] == "zero"
    nonflat = "nonflat" in scenario
    flags = [leg == "foreign", direction == "receive", zero, nonflat]
    yield '            {"' + mode + '", ' + ", ".join(str(flag).lower() for flag in flags) + ", {{"
    values = record["values"]
    if mode == "MARK_TO_MARKET":
        curve = "nonflat" if nonflat else "zero" if zero else "flat"
        values = mtm_values(cases[f"{curve}/{mode}/{leg}/{direction}"])
    for value in values:
        replay = abs(Decimal(value["wide"][1]) - Decimal(value["wide"][0]))
        data = [value["oracle"][2], value["e_oracle"], value["wide"][1], replay]
        yield "                {{" + ", ".join(literal(x) for x in data) + "}},"
    yield "            }}},"


def generate(gate_path, oracle_path):
    raw = gate_path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != GATE_SHA256:
        raise ValueError("Expected the original qualified M3 gate input")
    records = json.loads(raw)
    cases = {case["id"]: case for case in json.loads(oracle_path.read_text())["cases"]}
    lines = ["#pragma once", "", "#include <array>", "", "namespace Dal::TestXccyExecution {",
             "    struct Expectation_ {", "        const char* mode_;", "        bool foreign_, receive_, zero_, nonflat_;",
             "        std::array<std::array<long double, 4>, 4> quantities_;", "    };",
             "    inline constexpr std::array<Expectation_, 30> EXPECTATIONS{{"]
    for record in records:
        identity = record["id"]
        if "synthetic" in identity or identity.endswith(("small", "zero-a", "fx-only")):
            continue
        lines.extend(expectation_lines(record, cases))
    lines += ["    }};", "    inline const auto& Expectations() { return EXPECTATIONS; }", "} // namespace Dal::TestXccyExecution", ""]
    return "\n".join(lines)


GATE_SHA256 = "0cabea620823b1b9c061ccae69df61251d9d41b3b0cd4f90baba17791e680d97"

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gate", type=Path)
    parser.add_argument("oracle", type=Path, help="Qualified xccy_acceptance_reference.py output")
    parser.add_argument("output", type=Path)
    arguments = parser.parse_args()
    with localcontext() as context:
        context.prec = 100
        arguments.output.write_text(generate(arguments.gate, arguments.oracle), encoding="utf-8")
