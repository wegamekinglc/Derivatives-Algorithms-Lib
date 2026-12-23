import argparse
from dataclasses import dataclass
from datetime import date
import math
from pathlib import Path
import sys


@dataclass(frozen=True)
class Case:
    slug: str
    title: str
    coupon: float = 0.12
    knock_in: float = 0.65
    knock_out: float = 1.0
    first_call: int = 1
    step_down: float = 0.0
    phoenix: bool = False
    memory: bool = False
    airbag: bool = False
    protected: bool = False
    participation: float = 0.0
    worst_of: bool = False


CASES = {
    case.slug: case
    for case in (
        Case("classic_snowball", "Classic snowball"),
        Case("stepdown_snowball", "Step-down snowball", knock_out=1.05, step_down=0.015),
        Case("lockout_snowball", "Six-month lockout snowball", first_call=6),
        Case("phoenix", "Phoenix conditional coupon", phoenix=True),
        Case("memory_phoenix", "Phoenix with coupon memory", phoenix=True, memory=True),
        Case("stepdown_memory_phoenix", "Step-down memory Phoenix", knock_out=1.05, step_down=0.015, phoenix=True, memory=True),
        Case("airbag_snowball", "Airbag snowball", airbag=True),
        Case("capital_protected", "Capital-protected autocall", coupon=0.04, phoenix=True, protected=True),
        Case("upside_participation", "Upside-participating autocall", coupon=0.06, knock_out=1.2, participation=1.0),
        Case("worst_of_phoenix", "Two-asset worst-of Phoenix", phoenix=True, worst_of=True),
    )
}


TODAY = date(2026, 1, 2)
OBSERVATIONS = tuple(date(2026 + month // 12, month % 12 + 1, 2) for month in range(1, 13))
RATE = 0.02
VOL = 0.20
SMOOTH = 0.001


def coupon_or_knock_in(case, period):
    if not case.phoenix:
        return [f"if performance < {case.knock_in:.12f} then is_ki = 1 end"]
    coupon = case.coupon * period
    script = [f"unpaid = unpaid + {coupon:.12f}"] if case.memory else []
    amount = "unpaid" if case.memory else f"{coupon:.12f}"
    payment = f"pay PAYS alive * {amount}"
    if case.memory:
        payment += " unpaid = 0"
    script.append(payment if case.protected else f"if performance >= 0.8 then {payment} end")
    return script


def maturity_events(case, accrued):
    script = []
    if case.protected:
        redemption = "1"
    elif case.phoenix:
        script.append(f"is_ki = 0 if performance < {case.knock_in:.12f} then is_ki = 1 end")
        redemption = "1 - is_ki + is_ki * MIN(performance, 1)"
    else:
        downside = f"MIN(performance / {case.knock_in:.12f}, 1)" if case.airbag else "MIN(performance, 1)"
        redemption = f"(1 - is_ki) * {1.0 + case.coupon * accrued:.12f} + is_ki * {downside}"
        if case.participation:
            redemption += f" + {case.participation:.12f} * MAX(performance - 1, 0)"
    script.append(f"pay PAYS alive * ({redemption})")
    return script


def build_events(case):
    dates = [TODAY, *OBSERVATIONS]
    events = ["alive = 1 is_ki = 0 unpaid = 0"]
    previous = TODAY
    for month, observation in enumerate(OBSERVATIONS, start=1):
        accrued = (observation - TODAY).days / 365.0
        period = (observation - previous).days / 365.0
        performance = "MIN(FIX(EQ[A]) / 100, FIX(EQ[B]) / 120)" if case.worst_of else "SPOT()"
        script = [f"performance = {performance}", *coupon_or_knock_in(case, period)]
        if month >= case.first_call:
            barrier = max(0.85, case.knock_out - case.step_down * (month - 1))
            redemption = 1.0 if case.phoenix else 1.0 + case.coupon * accrued
            script.append(f"if performance >= {barrier:.12f} then pay PAYS alive * {redemption:.12f} alive = 0 end")
        if month == 12:
            script.extend(maturity_events(case, accrued))
        events.append("\n".join(script))
        previous = observation
    return dates, events


def simulation_settings(case, aad, second_order):
    import dal

    settings = dal.MonteCarloSettings_(method="sobol", use_bb=False, enable_aad=aad, smooth=SMOOTH, compiled=True)
    if aad and second_order:
        settings.second_order_inputs = (
            ["spot:EQ[A]", "spot:EQ[B]", "vol:EQ[A]"] if case.worst_of else ["spot", "vol"]
        )
    return settings


def value(case, paths, *, second_order=True, compare=False, timings=None):
    import dal

    dal.EvaluationDate_Set(dal.Date_(TODAY.year, TODAY.month, TODAY.day))
    dates, events = build_events(case)
    product = dal.Product_New([dal.Date_(d.year, d.month, d.day) for d in dates], events)
    if case.worst_of:
        model = dal.CorrelatedBSModelData_New(
            ["EQ[A]", "EQ[B]"], [100.0, 120.0], [VOL, 0.25], [0.0, 0.0], RATE,
            dal.DoubleMatrix_([[1.0, 0.4], [0.4, 1.0]]),
        )
    else:
        model = dal.BSModelData_New(1.0, VOL, RATE, 0.0)
    if compare:
        from compare_aad import first_order

        first_order(case.title, product, model, paths, smooth=SMOOTH)
    results = {}
    for name, aad in (("plain", False), ("aad", True)):
        simulation = simulation_settings(case, aad, second_order)
        if timings is not None:
            from table_format import measure_median_ms

            result, elapsed_ms = measure_median_ms(
                lambda: dal.MonteCarlo_ValueWithSettings(product, model, paths, simulation=simulation),
                warmup=1,
                rounds=3,
            )
            timings[name] = elapsed_ms
        else:
            result = dal.MonteCarlo_ValueWithSettings(product, model, paths, simulation=simulation)
        if not all(math.isfinite(number) for number in result.values()):
            raise ValueError(f"{case.slug}: non-finite {name} result")
        results[name] = result
    return results


def run(slug):
    parser = argparse.ArgumentParser(description=CASES[slug].title)
    parser.add_argument("--paths", type=int, default=16384)
    args = parser.parse_args()
    if not 1 <= args.paths <= 2147483647:
        parser.error("--paths must be in [1, 2147483647]")
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from float_format import format_float
    from table_format import current_aad_engine, print_performance_table, print_table

    case = CASES[slug]
    timings = {}
    results = value(case, args.paths, compare=True, timings=timings)
    rows = [
        ["MC double", format_float(results["plain"]["PV"], 6)],
        ["MC AAD (smoothed barriers)", format_float(results["aad"]["PV"], 6)],
    ]
    for key, number in results["aad"].items():
        if key != "PV":
            rows.append([key, format_float(number, 6)])
    print_table(
        f"{case.title}; notional 1; ACT/365F; {args.paths} Sobol paths",
        ["Method / input derivative", "PV / derivative"],
        rows,
        alignments=["<", ">"],
        min_widths=[32, 18],
    )
    print_performance_table(
        [
            ("MC double (primal)", "Primal", f"{args.paths} Sobol paths", timings["plain"], "median of 3"),
            ("MC AAD + 2nd-order", current_aad_engine(), f"{args.paths} Sobol paths", timings["aad"], "median of 3"),
        ]
    )
    print("Derivatives hold contract terms fixed; rate/vol/div inputs are decimal units.")
