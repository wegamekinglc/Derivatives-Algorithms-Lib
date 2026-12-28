"""Time the same first-order script valuation under two process-level AAD requests."""

from concurrent.futures import ProcessPoolExecutor
from contextlib import redirect_stdout
from io import StringIO
import json
import math
from multiprocessing import get_context
import os
from pathlib import Path
import runpy
from statistics import median
import sys
from time import perf_counter_ns

from table_format import format_ms, format_speedup, print_table


EXAMPLES = Path(__file__).resolve().parent
SUPPORTED = {
    "001.european.py",
    "002.uoc.py",
    "003.snowball.py",
    "013.exercise_bermudan.py",
    "014.gsr_swap_swaption.py",
    "017.native_aad_risk.py",
    "024.lsmc_second_order.py",
    "025.mc_volga.py",
    "030.policy_risk.py",
    "autocallables/001.classic_snowball.py",
    "autocallables/002.stepdown_snowball.py",
    "autocallables/003.lockout_snowball.py",
    "autocallables/004.phoenix.py",
    "autocallables/005.memory_phoenix.py",
    "autocallables/006.stepdown_memory_phoenix.py",
    "autocallables/007.airbag_snowball.py",
    "autocallables/008.capital_protected.py",
    "autocallables/009.upside_participation.py",
    "autocallables/010.worst_of_phoenix.py",
}


def measure_first_order(label, product, model, paths, *, valuation=None, **options):
    import dal

    simulation = dal.MonteCarloSettings_(enable_aad=True, compiled=True, **options)

    def price():
        return dal.MonteCarlo_ValueWithSettings(product, model, paths, valuation=valuation, simulation=simulation)

    values = price()
    samples = []
    for _ in range(4):
        start = perf_counter_ns()
        result = price()
        samples.append((perf_counter_ns() - start) / 1e6)
        check_values(values, result)
    if os.environ.get("DAL_EXAMPLE_COMPARE_AAD"):
        print("AAD_SAMPLE " + json.dumps([label, paths, values, samples], allow_nan=False))
    return values, median(samples)


def print_first_order_table(rows, *, title="First-order Monte Carlo AAD performance"):
    if os.environ.get("DAL_EXAMPLE_COMPARE_AAD") or not rows:
        return
    engine = os.environ.get("DAL_AAD_ENGINE") or "JIT"
    print_table(
        title,
        ["Contract", "Paths", "PV", "Engine", "Median (ms)"],
        [[label, f"{paths}", f"{values['PV']:.8f}", engine, format_ms(ms)] for label, paths, values, ms in rows],
        alignments=["<", ">", ">", "<", ">"],
        min_widths=[24, 8, 14, 8, 12],
    )


def first_order(label, product, model, paths, *, valuation=None, print_summary=True, **options):
    values, med_ms = measure_first_order(label, product, model, paths, valuation=valuation, **options)
    if print_summary:
        print_first_order_table([(label, paths, values, med_ms)])
    return values


def risk_names(reference, result):
    risks = [key for key in result if key.startswith("d_")]
    if reference.keys() != result.keys() or not risks or set(result) != {"PV", *risks}:
        raise RuntimeError("Missing or inconsistent first-order inputs")
    return risks


def check_values(reference, result):
    risks = risk_names(reference, result)
    for name, value in result.items():
        tolerance = 1e-9 if name == "PV" else 1e-8
        if not math.isfinite(value) or not math.isclose(value, reference[name], abs_tol=tolerance, rel_tol=0):
            raise RuntimeError(f"First-order mismatch for {name}: {reference[name]} vs {value}")
    return max(abs(result[key] - reference[key]) for key in risks)


def example_path(filename):
    requested = Path(filename).resolve()
    for name in SUPPORTED:
        script = EXAMPLES / name
        if requested == script and script.is_file():
            return script
    raise SystemExit(f"Unsupported comparison example: {filename}")


def collect_samples(engine, script, arguments):
    # Set the preference in a fresh worker before the example imports dal.
    os.environ["DAL_AAD_ENGINE"] = engine
    os.environ["DAL_EXAMPLE_COMPARE_AAD"] = "1"
    sys.path.insert(0, str(script.parent))
    sys.argv = [str(script), *arguments]
    with redirect_stdout(StringIO()) as output:
        try:
            runpy.run_path(str(script), run_name="__main__")
        except SystemExit as exit_status:
            # Some examples use sys.exit(main()) even on success.
            if exit_status.code not in (None, 0):
                raise
    return [json.loads(line.removeprefix("AAD_SAMPLE ")) for line in output.getvalue().splitlines()
            if line.startswith("AAD_SAMPLE ")]


def run_example(engine, script, arguments):
    # A separate spawned process per engine keeps DAL initialization and the code cache isolated.
    with ProcessPoolExecutor(max_workers=1, mp_context=get_context("spawn")) as worker:
        return worker.submit(collect_samples, engine, script, arguments).result()


def main(args):
    if not args:
        raise SystemExit("Usage: python compare_aad.py EXAMPLE.py [arguments]")
    script = example_path(args[0])
    reference = run_example("AADET", script, args[1:])
    candidate = run_example("JIT", script, args[1:])
    if not reference or len(reference) != len(candidate):
        raise RuntimeError("Expected matching first-order example measurements")
    print("Requested engines only. The Python price map does not report execution or fallback.")
    rows = []
    for (name, paths, a, times_a), (other, count, b, times_b) in zip(reference, candidate):
        if (name, paths) != (other, count):
            raise RuntimeError("Different contracts or path counts")
        difference = check_values(a, b)
        med_a, med_b = median(times_a), median(times_b)
        speedup = format_speedup(med_a / med_b) if med_b > 0 else "-"
        rows.append([name, str(paths), f"{a['PV']:.9f}", speedup, f"{difference:.5g}", f"{med_a:.4f}", f"{med_b:.4f}"])
    print_table(
        "First-order AAD comparison (AADET vs JIT)",
        ["Contract", "Paths", "PV", "AADET/JIT", "Max risk diff", "AADET (ms)", "JIT (ms)"],
        rows,
        alignments=["<", ">", ">", ">", ">", ">", ">"],
        min_widths=[32, 8, 14, 10, 14, 12, 12],
    )


if __name__ == "__main__":
    main(sys.argv[1:])
