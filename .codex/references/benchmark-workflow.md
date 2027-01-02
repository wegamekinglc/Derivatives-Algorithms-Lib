# DAL Benchmark Regression Workflow

Use this reference after correctness tests pass to compare a finished branch with a baseline or
to advise on benchmark coverage. Performance measurement is an out-of-band quality sweep, not a
substitute for correctness review.

## Contents

- [Project benchmark context](#project-benchmark-context)
- [Change-scoped acceptance](#change-scoped-acceptance)
- [Regression gate and module map](#regression-gate-and-module-map)
- [Baseline and isolation](#baseline-and-isolation)
- [Release builds](#release-builds)
- [Paired measurement](#paired-measurement)
- [Scheduled workflow reproduction](#scheduled-workflow-reproduction)
- [Python A/A timing controls](#python-aa-timing-controls)
- [Manual DAL-469 diagnostic](#manual-dal-469-diagnostic)
- [Threshold and verdict](#threshold-and-verdict)
- [Report contract](#report-contract)
- [Coverage advisory](#coverage-advisory)
- [Boundaries and cleanup](#boundaries-and-cleanup)

## Project Benchmark Context

- DAL is a C++17 quantitative-finance library with Automatic Adjoint Differentiation.
- `dal-cpp/benchmarks/` contains standalone executables, one directory per target.
- CTest registers the core benchmark suite under the `benchmark` label, which
  `build_linux.sh` excludes from its normal test pass. The separate
  [native comparison worker](../../dal-cpp/benchmarks/native_query_comparison/CMakeLists.txt)
  runs through `dal-python/benchmarks/run_native_queries.py`.
- `DAL_CPP_BUILD_BENCHMARKS` defaults to `ON` in `dal-cpp/CMakeLists.txt`. The
  `base` preset disables it and `full-dev` enables it. Set it explicitly to `ON`
  for paired core builds. The [facade benchmarks](../../dal-public/benchmarks/README.md)
  have their own option, `DAL_PUBLIC_BUILD_BENCHMARKS`.
- The scheduled Linux job smoke-runs the core suite on the head build.
  Its paired native regression gate covers the nine targets in
  `.github/scripts/check_benchmark_regressions.py`.
- Installed binaries under `build/stage/.../bin/` change only after `cmake --install`. They can
  be stale after a rebuild and are not valid for branch-versus-baseline comparison.

Read current shared build options in `CLAUDE.md`, the benchmark target inventory in
`dal-cpp/benchmarks/CMakeLists.txt`, and the executable gate in
`.github/scripts/check_benchmark_regressions.py`. These are current repository files; no legacy
Claude artifact is required.

## Change-Scoped Acceptance

For every development task, select cases by the changed paths and their callers before
building or sampling. The default is the smallest defensible set, including affected
algorithms, public entry points, and relevant size/mode boundaries. A shared-header edit
requires dependency and caller analysis; it does not automatically require all targets or
every Cartesian product of parameters. Record the mapping and exclusions in the PR or
active performance report.

During a repair, rerun affected cases only. Broaden the selection for a concrete new
failure, changed dependency/configuration, or coverage gap, and record that reason first.
Do not require full-matrix acceptance at every PR or merge. Keep each selected case's
calibrated sample counts, interleaving, noise controls and threshold unchanged. Increase
samples only for a borderline or noisy result.

Reuse prior evidence when immutable baseline/dependency/configuration provenance and
executable hashes establish that it still applies. Rebuild affected binaries, verify their
identity, and retain the original raw evidence. A changed binary needs measurement of its
affected paths; a documentation-only change needs no new timing. Record excluded cases
as outside this change's scope, never as newly measured passes.

The scheduled full-suite workflow remains a repository monitoring tool. Required
exact-head CI remains required; local development acceptance uses the scoped selection.

## Regression Gate And Module Map

The scheduled regression gate allows these nine executables. For development acceptance,
select the affected subset with `--benchmarks`:

- `tape_perf`: native AAD tape clear, rewind, zero-adjoint, and propagation operations.
- `jacobian_perf`: curve-calibration Jacobian sweeps and dense/row-width harvesting.
- `pde_perf`: `ThetaScheme_` Crank-Nicolson rollback for a 200 by 200 European-call workload.
- `rng_perf`: Sobol normal and uniform filling over 100K paths.
- `interp_perf`: cubic interpolation with 50 knots and 10K query points.
- `krylov_perf`: conjugate-gradient solve for a 500 by 500 SPD tridiagonal system.
- `banded_perf`: banded tridiagonal matrix-vector multiplication at size 10K.
- `cholesky_perf`: dense Cholesky decomposition of a 200 by 200 SPD matrix.
- `rate_risk_perf`: rate pricing, node-risk aggregation, and steady-state quote-risk aggregation
  for single-curve, joint-XCCY, and staged-XCCY-basis provenance, including production portfolio
  shapes with analytic and bumped inverses at N=5/10/16.

Do not add another executable to the regression verdict ad hoc. The paired gate rejects names
outside this allowlist.

The [script parser suite](../../dal-cpp/benchmarks/script_perf/README.md) runs separately
with `--parser-suite`. Both builds use the head's `script_perf` driver and their own core
libraries. Only the front-end rows selected by `--parser-only` enter this comparison.

Other benchmark targets provide smoke coverage. These include `matrix_perf` and targets such
as `script_mc_perf`, `curve_calibration_perf`, `xccy_perf`, `ycinstrument_perf`,
`threadpool_perf`, and `quote_risk_perf`. Run them as informational evidence only when the
changed path or user request calls for them.

Python-facing changes also have a separate paired suite and gate. Select affected groups from
`dal-python/benchmarks/README.md`; the scheduled workflow runs
`.github/scripts/check_python_benchmark_regressions.py` with paired, best-of-N and noise-control
rules. Native-only coverage does not replace Python evidence for Python-facing paths.

## Baseline And Isolation

Unless the user names a specific baseline, use the merge base of the branch
under test and the latest remote `master`. Capture both commit IDs before building.

```bash
git fetch origin master || exit 1
head_ref=$(git rev-parse HEAD)
baseline_ref=$(git merge-base "$head_ref" FETCH_HEAD)
```

If the user supplies a baseline, resolve it with `git rev-parse <baseline>` and record that SHA
instead. Do not compare against a moving branch name after measurement begins.

Create separate detached source worktrees and separate out-of-tree build directories:

```bash
perf_root=$(mktemp -d)
head_source="$perf_root/head-source"
baseline_source="$perf_root/baseline-source"
head_build="$perf_root/head-build"
baseline_build="$perf_root/baseline-build"

git worktree add --detach "$head_source" "$head_ref"
git worktree add --detach "$baseline_source" "$baseline_ref"
```

Use equivalent initialized dependencies in both source worktrees. If submodules are absent,
report the build as blocked or initialize both worktrees identically when that checkout mutation
is authorized. Never reuse the active branch build directory for either side.

Record both source SHAs, compiler identity, CMake version, generator, CPU model, AAD backend,
thread settings, and relevant environment variables. Use the same machine and settings for both
builds.

## Release Builds

Prepare the isolated baseline checkout before configuring it:

```bash
python3 "$head_source/.github/scripts/prepare_benchmark_baseline.py" \
  --source-root "$baseline_source" \
  --evidence-dir "$perf_root/baseline-timing-adjustment"
```

Preparation leaves the baseline core library untouched. It removes the recognized generic
joint single-process timing assertion and preserves numerical checks and operation counters.
For the known unstable explicit rollback driver it applies the exact corrected driver so both
cores price the same two-year call in 2,000 steps. CN and implicit retain three years and
200 steps. The explicit price is checked against Black-Scholes outside the timed region.
Do not compare corrected timings with historical non-finite results.

An unfamiliar timing assertion or an unrecognized difference between PDE drivers fails
preparation. Matching PDE drivers require no edit. The evidence directory retains each
patch and both source hashes, with the PDE records under `pde/`.

Configure both sides as Release builds with benchmarks explicitly enabled. Keep `-S` and `-B`
visible so there is no ambiguity about which source produced which binary:

```bash
cmake --preset=Release-linux -S "$head_source" -B "$head_build" -DDAL_CPP_BUILD_BENCHMARKS=ON
cmake --preset=Release-linux -S "$baseline_source" -B "$baseline_build" -DDAL_CPP_BUILD_BENCHMARKS=ON

cmake --build "$head_build" --target tape_perf jacobian_perf --parallel "$(nproc)"
cmake --build "$baseline_build" --target tape_perf jacobian_perf --parallel "$(nproc)"
```

Build both sides on the same machine without changing compiler, CPU governor, native-architecture
flags, AAD backend, thread count, or other cache options between them. If a special option is
needed, pass the identical value to both configure commands and record it.

Confirm benchmark enablement in both `CMakeCache.txt` files:

```bash
rg '^DAL_CPP_BUILD_BENCHMARKS:BOOL=ON$' \
  "$head_build/CMakeCache.txt" "$baseline_build/CMakeCache.txt"
```

Run only build-tree binaries:

```text
<build-root>/dal-cpp/benchmarks/<benchmark>/<benchmark>
```

For example:

```bash
"$head_build/dal-cpp/benchmarks/tape_perf/tape_perf"
"$baseline_build/dal-cpp/benchmarks/tape_perf/tape_perf"
```

Do not use `bin/<benchmark>`, `build/stage/.../bin/<benchmark>`, or a path from an earlier build.

## Paired Measurement

Single process runs are diagnostic only. Never issue a regression verdict from one run.

For every selected executable or case:

1. Run the branch and baseline on the same otherwise-idle machine.
2. Collect at least ten process-level samples per side.
3. Interleave the sides and alternate which side runs first, cancelling slow environmental
   drift.
4. Retain every executable output and every parsed case duration.
5. Reduce each side to its best-of-N minimum. Timing samples are right-skewed; the minimum is
   least contaminated by scheduler, cache, and page-fault delays.
6. If a result is borderline, collect more paired samples and inspect distribution shape or a
   corroborating statistical test. Do not replace the gate reduction with mean or median.

Set `DAL_NUM_THREADS` consistently for both sides. The scheduled workflow uses `DAL_NUM_THREADS=4`.

On a shared runner, VM, WSL2 host, thermally unstable machine, or visibly busy workstation,
record the environment as noisy. If additional samples do not stabilize the minima, the verdict
is `inconclusive`, not `regression`.

## Scheduled Workflow Reproduction

The executable gate defaults to ten samples, two confirmation rounds, and a 4% threshold.
The scheduled Linux workflow passes those values explicitly at 06:00 and 18:00
Asia/Shanghai each day. It compares the latest default-branch commit with its
first parent. Two rounds of ten means twenty interleaved process samples per
case and side. The workflow can also be dispatched manually.

Reproduce the scheduled full gate against isolated build roots when diagnosing that
workflow. For development acceptance, pass the affected target subset explicitly; for
example, a tape/adjoint change can start with:

```bash
python3 "$head_source/.github/scripts/check_benchmark_regressions.py" \
  --base-root "$baseline_build" \
  --head-root "$head_build" \
  --output-dir "$perf_root/paired-results" \
  --benchmarks tape_perf jacobian_perf \
  --samples 10 \
  --confirmation-rounds 2 \
  --threshold-percent 4
```

The script:

- alternates base/head first position on every outer sample;
- validates complete sample counts;
- reduces each confirmation round and the combined samples with `min`;
- fails a comparable case only when every confirmation round exceeds +4%;
- treats base-only case removal/renaming as a hard coverage failure;
- reports head-only cases as new informational coverage;
- checks the head's six generic joint aggregation/reference pairs against the 20% overhead
  ceiling using the same best-of-ten confirmation rounds, even without a comparable baseline;
- applies the current Sobol precise-opt-in/fast ratio ceiling; and
- writes raw command outputs, `results.json`, and `summary.md` under the output directory.

Use the script's nonzero exit as the scheduled benchmark result, but still inspect and report
its raw samples and failures.

The Linux and Windows benchmark jobs upload `benchmark-results/` for 30 days. Both artifacts
contain `environment.json` with source SHAs, runner and CPU identity, toolchain, AAD backend, and
thread settings. Linux additionally retains each smoke run's `/usr/bin/time --verbose` resource
record and the paired gate's raw outputs, `results.json`, and `summary.md`.

Linux builds the full head benchmark inventory for smoke coverage. The historical
baseline builds the nine gated native targets and `_dal`, then builds `script_perf`
for the separate parser comparison. The parser results and raw samples are in
`benchmark-results/parser-paired/`.

Both jobs use `.github/scripts/run_benchmarks.py` to discover smoke cases through CTest's
JSON inventory and execute each registered command, including its arguments and working
directory. Test names identify evidence files; they need not match executable names. The
`script_mc_compiled_soa_profile` case runs `script_mc_perf --compiled-soa weekly 32 65 1 steady`.
The retained `ctest-tests.json` records the discovered commands. The runner
uses build-tree binaries, saves each test's output and verdict in `.txt` and
`.status` files, and finishes the remaining cases before failing the step.
For a `WILL_FAIL` test the runner saves the status before inversion in
`.raw.status`. A positive return code passes the test. Zero or negative
return codes fail it, as do timeouts and launch errors caught directly by
the runner. With `--resource-usage`, the runner sees the return code from
`/usr/bin/time`. If that wrapper cannot start the benchmark and returns 127,
the `WILL_FAIL` test passes.

The scheduled native gate enables `--retry-identical-binaries`. It records executable
SHA-256 identities before and after sampling. When both CMake caches confirm
`BUILD_SHARED_LIBS=OFF` and all failures concern relative timing, it retries each
failing target whose base/head executables are byte-identical once with the same
sample count, rounds and thresholds. Each retry process runs a fresh copy of
its own build-tree executable in a private directory under the retry output.
This avoids reusing the same files and gives both sides equal-length launch
paths. The gate checks each copy against the original SHA-256 before and after
execution and removes it after the sample. Copying and hashing happen outside
the measured workload.

Changes to other targets do not affect retry eligibility. Their original
measurements and failures remain in the combined result. Changed executables,
missing or shared build modes, missing coverage, process errors and head-only
absolute cost failures are not eligible.
Identity drift is a hard error. A relative timing failure still fails the job
when the same case exceeds the threshold in every confirmation round of both
attempts. A case that exceeds the threshold only on retry is marked
`unconfirmed` in the final comparison, with `kind` set to `unconfirmed_retry` in
JSON. The retry must provide samples for each initially failing case.
When a retry occurs, `initial-results.json`, `initial-summary.md` and the original raw
outputs preserve the first verdict. The `retry/` directory contains the second attempt,
including `retry/results.json`. The final report identifies the retried targets and combines
their new samples with the other targets' initial samples. The summary and workflow warning
explicitly disclose the first failure.
The command-line default keeps the original single-attempt behavior.

The Python gate exposes the same opt-in retry for relative timing failures when both native
modules have identical SHA-256 hashes. It preserves the initial verdict and raw reports, repeats
the original interleaved sampling and paired-support checks, and rejects native, interpreter or
thread-configuration drift between attempts. Changed modules and repeated failures remain fatal.

Linux also retains historical benchmark driver adjustments in
`baseline-timing-adjustment/`. Smoke runs retain numerical and operation-counter checks;
the generic joint timing ceiling is enforced by the paired Linux gate.

The Linux job requires the current head's full Python suite and the same head benchmark
workload tests on both native builds. The historical baseline's own full Python suite is
diagnostic: its output and exit status are retained in `python-baseline-tests/`, and a failure
emits a warning. Historical defects outside the shared workloads do not block measuring a fix;
head-suite failures and either build's shared-workload failures still stop the comparisons.

## Python A/A Timing Controls

When the formal Python A/B step fails, CI runs two A/A controls after the gated
comparisons. The baseline control uses the original baseline build as `base`, and
the head control uses the original head build as `base`. In both controls, `head`
is a copy of that build's DAL package and CMake cache in a separate build root.
See the [scheduled workflow](../../.github/workflows/benchmarks.yml).

Each control collects two rounds of ten interleaved process pairs, alternating which
arm runs first, and evaluates both slowdown directions on those same samples. A case
emits a warning only when the same arm's round minimum exceeds the other arm's by
strictly more than 4% in both rounds and at least 9 of 10 matched pairs exceed 4%
in that direction in each round.

In `results.json`, each `aa_warnings` entry gives the case, the `slower_arm` (`base`
or `head`), round minima, percentage slowdowns and paired support. For each round,
`round_delta_percent` is 100 × (slower minimum − faster minimum) / faster minimum.
The paired check uses the faster arm's time in each matched pair as its reference.
Each `round_minima_ns` pair is ordered `[base, head]` regardless of the slower arm.

Use separate, fixed build roots for the two arms. The diagnostic requires matching
Git source commits and byte-identical native extensions. For each measured process,
the worker snapshots the relative paths and SHA-256 hashes of DAL package `.py`
files before importing DAL. After sampling it verifies the file set and hashes
again and checks that loaded DAL modules come from the selected build root. Both
snapshots are outside the timed workloads. Process reports retain the verified
snapshot in `environment.dal_package_sha256`, which must match across all samples
and both arms. The two snapshots can miss changes that are reverted between them.
Finish builds and package copies before sampling and keep both build roots fixed
until the control completes.

A valid control exits 0 and emits warnings for qualifying timing imbalances. An identity,
preflight or sample validation failure marks the control as failed, exits 1 and
leaves `aa_warnings` empty. Consult `summary.md` and the per-process reports and
logs under `raw/`. The formal A/B gate retains its own result, failure evidence and
one retry for eligible relative timing failures with byte-identical native modules.

## Manual DAL-469 Diagnostic

The [benchmark workflow](../../.github/workflows/benchmarks.yml) has a
manual mode for the historical DAL-469 comparison. When authorized to
start this remote diagnostic, use the workflow on `master`.

```bash
gh workflow run benchmarks.yml --ref master -f mode=dal-469
```

[`--ref` selects the workflow version](https://cli.github.com/manual/gh_workflow_run).
Scheduled runs and manual `mode=scheduled` retain the full Linux/Windows jobs.
The diagnostic job runs separately on `ubuntu-24.04` and fixes both sources to
`72b3d15e04a9a42859b3f3b264b0f4ea635ddb20` and
`d7eaefb7808ba32aecc870b7babc7cc9e7fc650a`; there are no arbitrary SHA, case,
command, sampling or threshold inputs.

The job attempts GCC 14.2.0's original Ubuntu package and selects Python 3.13.17
and CMake 3.31.6. Actual CPU/ISA, toolchain and differences are retained. Hosted
Ubuntu does not guarantee the original EPYC model. The original artifact from
run `40411137529` is optional: missing/expired evidence, missing AVX-512, an
interpreter mismatch, or a SIGILL/import failure selects same-runner rebuilds
for both Python sides. Both original module hashes must match before execution;
a numerical correctness failure fails preparation instead of triggering fallback.
The original tape binaries were not retained, so tape always uses paired rebuilds.

Only `tape_perf` and the first eight head Python cases are measured. The native
executable has no case selector, so its existing cases and assertions remain
intact. The Python prefix preserves four RNG cases, script parsing and all three
vanilla-double evaluator modes, at full scale. Both comparisons retain two
best-of-ten rounds and the strict 4% rule; Python retains its 90% paired-support
condition. The existing samplers/evaluator and identical-binary retry policy are
unchanged. Correctness preflights precede sampling. Target failures remain job
failures even when the other target or subsequent profiles succeed.

The `dal-469-diagnostic-<run>-<attempt>` artifact uploads even after failure and
contains source/dependency identities, actual environment, caches/compile commands,
binary hashes before/after sampling, replayable binaries/packages, raw process
outputs and per-target exit codes. Profiling runs follow all gate samples and
retain GNU time resource counters, optional perf hotspots and libmemusage
allocation totals. SIGILL probes can additionally retain a GDB instruction/stack
record. Missing profiler access is recorded rather than changing permissions or
clearing a gate failure. Profiling is process-wide and intrusive; its timings are
not gate samples. A diagnostic pass on different hardware never clears the
historical CI failure.

## Threshold And Verdict

The repository's calibrated policy is a strict +4% threshold in every one of two independent
best-of-ten confirmation rounds. Historical same-binary calibration found roughly 1% average
best-of-N noise and a maximum just under 4%; shared-runner single-process swings can be around
plus or minus 6%. The 4% two-round rule operationalizes that evidence conservatively.

If any round's percentage change is at or below `--threshold-percent`, the
comparable case passes the native relative timing check for that attempt.

Classify each comparable benchmark case:

- `regression`: every confirmation round is above +4%, or the executable gate reports another
  hard acceptance failure.
- `no-change`: the gate passes and neither direction has a sustained material delta.
- `improvement`: branch minima are consistently and materially lower.
- `inconclusive`: the build, dependency state, machine noise, incomplete samples, or changing
  environment prevents a defensible comparison.

Do not relabel a passing 2-4% movement as a regression. Do not let one large run override stable
best-of-N minima.

## Report Contract

The report must contain:

- branch and baseline SHAs and how the baseline was selected;
- isolated source and build paths;
- Release configuration, benchmark enablement, compiler, CPU, AAD backend, thread count, and
  whether the machine was quiet;
- sample count per side, interleaving order, reduction (`min`), round count, and threshold;
- changed paths, selected cases, excluded coverage and any reason for expanding the selection;
- for every selected benchmark and case: baseline minimum, branch minimum, percentage delta, both
  confirmation-round deltas, and verdict;
- paths to retained raw outputs, `results.json`, and `summary.md`;
- any informational benchmark results outside the nine-target gate;
- the coverage advisory; and
- one overall verdict: `no regression`, `regression found` with named cases, or `inconclusive`
  with the blocking reason.

Never hide noisy or missing measurements behind an overall pass. Distinguish a failed performance
acceptance gate from an environment that could not produce a valid measurement.

For a completed native comparison, use the final `results.json` in the output directory.
An empty top-level `failures` list indicates a pass. Each row in `comparisons[<benchmark>]`
has a `passed` flag. For comparable cases, `delta_percent` is a JSON number calculated from
the overall base and head minima. `round_delta_percent` is an array of JSON numbers calculated
from the minima of each round, in sampling order. The threshold comparison and reported
percentages use the same decimal timings.

## Coverage Advisory

Re-read the branch diff and identify changed hot paths: AAD sweeps, calibration loops, matrix
kernels, interpolation queries, random/path generation, PDE stepping, script evaluation, and
thread-pool operations.

Map each path first to the nine-target module map above, then to real current targets in
`dal-cpp/benchmarks/CMakeLists.txt`. If a current executable already exercises the path, advise
extending its cases or workload rather than adding a near-duplicate target.

When no executable covers the path, advise a focused target under
`dal-cpp/benchmarks/<name>_perf/` with a concrete problem size, iteration count, and expected
duration comparable to neighboring targets. Coverage advice is non-blocking unless the user or
controlling acceptance criteria make it a requirement.

Do not edit or create the benchmark in advisory mode. If implementation is requested, hand off to
`dal-implementer` and preserve its isolated-worktree and test discipline.

## Boundaries And Cleanup

- Do not benchmark before correctness tests pass.
- Do not compare one run, non-interleaved machines, different build types, or different compiler
  and CPU settings.
- Do not use stale installed binaries or reuse one side's build directory for the other.
- Keep the nine-target native gate and the separate parser suite scoped to their allowlists.
- Do not edit production or benchmark code during pure measurement.
- Do not commit, push, change PR state, submit a review, resolve threads, or merge.
- Do not assert a regression when the environment is noisy or the samples are incomplete.

After the report is durable, remove the detached worktrees with `git worktree remove` and remove
only the validated temporary performance root. Preserve raw results when the user wants them
retained.
