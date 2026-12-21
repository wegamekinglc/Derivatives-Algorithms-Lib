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


def first_order(label, product, model, paths, *, valuation=None, **options):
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
    else:
        request = os.environ.get("DAL_AAD_ENGINE") or "JIT"
        print(f"{label} | first order, paths={paths} PV={values['PV']:.9f} | {request} request, "
              f"median {median(samples):.4f} ms (backend unreported)")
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
    print(f"{'Contract':<46} {'Paths':>10} {'PV':>15} {'Max risk diff':>14} {'AADET (ms)':>14} {'JIT (ms)':>14}")
    for (name, paths, a, times_a), (other, count, b, times_b) in zip(reference, candidate):
        if (name, paths) != (other, count):
            raise RuntimeError("Different contracts or path counts")
        difference = check_values(a, b)
        print(f"{name:<46} {paths:>10} {a['PV']:>15.9f} {difference:>14.5g} "
              f"{median(times_a):>14.4f} {median(times_b):>14.4f}")


if __name__ == "__main__":
    main(sys.argv[1:])
