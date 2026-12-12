import argparse
from dataclasses import dataclass
from pathlib import Path
from time import perf_counter_ns

from dal_benchmarks.harness import require
from dal_comparisons import scenarios, worker
from dal_comparisons.evidence import sha256, write_json


@dataclass
class Portfolio:
    dal: object
    trades: list
    market: object
    reference: list


def portfolio(size):
    from dal_comparisons import dal_adapter

    trades = scenarios.trades(size)
    native, market = dal_adapter.pricing_inputs(trades, 0.0)
    return Portfolio(dal_adapter.dal, native, market, [scenarios.pv(t) for t in trades])


def prices(inputs, plan):
    if plan is None:
        rows = inputs.dal.PriceRateTrades(trades=inputs.trades, market=inputs.market)
    else:
        rows = inputs.dal.PreparedRateTrades_Get_Prices(prepared=plan, market=inputs.market)
    return [row.pv if row.succeeded else float("nan") for row in rows]


def sample(inputs, calls, prepared, clock=perf_counter_ns):
    start = clock()
    plan = inputs.dal.PreparedRateTrades_New(trades=inputs.trades) if prepared else None
    results = [prices(inputs, plan) for _ in range(calls)] if calls else []
    elapsed = clock() - start
    require(elapsed > 0, "nonpositive benchmark duration")
    if prepared:
        require(plan is not None, "missing prepared portfolio")
    # A creation-only sample still has to produce a usable plan.
    for values in results or [prices(inputs, plan)]:
        scenarios.validate(values, inputs.reference)
    return elapsed


def measurements(inputs, reverse):
    yield "prepare", 0, sample(inputs, 0, True)
    for calls in (1, 2, 10, 100):
        for prepared in (reverse, not reverse):
            mode = "prepared" if prepared else "ordinary"
            yield mode, calls, sample(inputs, calls, prepared)


def series(inputs, samples, rounds):
    for rnd in range(rounds):
        # Validate a complete pass and two warmups before collecting samples.
        for index in range(-3, samples):
            reverse = (rnd + index) % 2 == 1
            for mode, calls, elapsed in measurements(inputs, reverse):
                if index >= 0:
                    yield dict(
                        size=len(inputs.trades),
                        round=rnd + 1,
                        sample=index + 1,
                        mode=mode,
                        calls=calls,
                        elapsed_ns=elapsed,
                    )


def main():
    parser = argparse.ArgumentParser(
        description="Measure IRS batch pricing including preparation."
    )
    parser.add_argument("--dal-package", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--size", choices=(32, 256), type=int)
    parser.add_argument("--samples", type=int, default=10)
    parser.add_argument("--rounds", type=int, default=2)
    parser.add_argument("--verify-only", action="store_true")
    args = parser.parse_args()
    require(
        args.samples >= 10 and args.rounds >= 2, "need at least ten samples and two rounds"
    )
    worker.load_dal(args.dal_package)
    from dal_benchmarks.runner import environment

    provenance = environment()
    require(
        provenance["cmake"].get("CMAKE_BUILD_TYPE:STRING") == "Release",
        "Release build required",
    )
    provenance["suite_sha256"][Path(__file__).name] = sha256(Path(__file__))
    records = []
    sizes = [args.size] if args.size else [32, 256]
    for size in sizes:
        inputs = portfolio(size)
        if args.verify_only:
            list(measurements(inputs, False))
        else:
            records.extend(series(inputs, args.samples, args.rounds))
    args.output_dir.mkdir(exist_ok=True, parents=True)
    report = dict(
        environment=provenance,
        sizes=sizes,
        verify_only=args.verify_only,
        samples=records,
    )
    write_json(args.output_dir / "results.json", report)


if __name__ == "__main__":
    main()
