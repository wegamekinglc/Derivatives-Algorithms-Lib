# Script parser benchmarks

Build the core with `DAL_CPP_BUILD_BENCHMARKS=ON` in Release mode. To inspect
one build, run the following commands from the repository root.

```bash
cmake --build build/Release-linux --target script_perf
DAL_NUM_THREADS=4 build/Release-linux/dal-cpp/benchmarks/script_perf/script_perf --parser-only
```

The default invocation also measures evaluation and compilation. Each parser
row reports the duration of one complete operation, including destruction of
the output. The driver validates the result counts before printing the row.

| Workload                  | Timed operation                                                                                                                          |
|---------------------------|------------------------------------------------------------------------------------------------------------------------------------------|
| Weekly barrier schedule   | Preprocess a table, parse the resolved events, or construct a complete product                                                           |
| Single event              | Start with a fresh parser for a vanilla payment, dated fixing, day count, 128 nested parentheses, 64 loop iterations or long identifiers |
| 32 events                 | Reuse one parser across distinct, repeated or lagged payments, releasing each tree before the next event                                 |
| 32 alternating events     | Keep all trees alive while switching between two strikes, then measure full product construction separately                              |
| 8, 64 and 512 assignments | Compare a cursor over pre-lexed tokens with whole-text parsing, retaining all statements in both cases                                   |
| 512 assignments           | Measure the public owning `Lex` call alone                                                                                               |

The cursor always receives the end of the entire input. Passing a known
statement boundary would hide repeated processing of the remaining tokens.
The driver times whole-text parsing and lexing before it allocates the cursor's
token buffer. Otherwise, the unused buffer can change allocator behavior
during the other measurements. The two parse paths use different token
representations, so their difference does not measure lexer time.

## Comparing revisions

Use [isolated builds](../../../.codex/references/benchmark-workflow.md#baseline-and-isolation)
with the same configuration, compiler and pinned dependencies. Copy only the
driver into the disposable baseline checkout. Build each executable against
its own revision of the library. The commands below assume the current
directory is the candidate checkout.

```bash
driver=dal-cpp/benchmarks/script_perf/script_perf.cpp
cp "$driver" "$baseline_source/$driver"
cmake --build "$baseline_build" --target script_perf
cmake --build "$head_build" --target script_perf
DAL_NUM_THREADS=4 python3 .github/scripts/check_benchmark_regressions.py \
  --parser-suite --base-root "$baseline_build" --head-root "$head_build" \
  --output-dir "$perf_root/parser-paired" --samples 10 --confirmation-rounds 2 \
  --threshold-percent 4 --retry-identical-binaries
```

Scheduled Linux runs compare the default branch with its first parent. The
check alternates process order and compares the minimum time per workload
in each round. A slowdown must exceed 4% in both rounds to fail. The check
also rejects a missing baseline, missing required rows and invalid samples.
When adding a workload, include its name in `PARSER_CASES` in
`.github/scripts/check_benchmark_regressions.py`.

The C++ tests cover cursor storage, dense token buffers and repeated and
alternating event allocations independently of the timing measurements.
