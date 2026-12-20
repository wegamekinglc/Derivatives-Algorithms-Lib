# DAL AAD JIT implementation plan

The user requested a selectable JIT peer to AADET, a JIT default, numerical
coverage and paired performance protection. The scope is all DAL AAD tasks, including script pricing,
curve calibration, implicit solves, vector risk and higher derivatives.
Preserve functional coverage, scenario semantics and the meaning of every risk.
Prioritize runtime and peak memory. API and ABI changes are permitted when they improve performance.

## Delivery sequence and acceptance

1. **Selection and diagnostics.** Use `AAD::SetDefaultEngine`, nested `EngineScope_` and `MonteCarloSettings_::aadEngine_` with
   JIT as the default. Read `DAL_AAD_ENGINE` for process-wide defaults and
   support explicit AADET per request. Validate the name, preserve selection
   in prepared objects, and honor raw and prepared calls. Report the executed
   engine, reason for fallback, compile time, code and worker bytes and cache hit.
   AADET must never attempt native compilation when selected. Preserve passive
   pricing, weighted and higher-order estimators. Rebuild affected callers.
2. **Native first-order program.** Bound graph size and live workspaces. Emit
   four double lanes of primal and reverse code using a private assembler on
   Linux x86-64 with runtime AVX2 detection. Keep the rest of DAL at its baseline
   ISA. Write pages before sealing executable, share immutable code across
   workers and isolate scratch memory. Cache at most one program per calling
   thread. Compare complete operation and literal sequences and bind every
   current market input afresh. Check structural eligibility before execution
   and discard all partials if runtime guards reject a lane. Preserve original validation errors. Test an emitter-disabled build.
3. **Simulation dispatch.** Lower the actual compiled DAL events and model
   observations. Support Black–Scholes, correlated assets, active contract
   constants, scalar arithmetic, extrema, assignments, payments and common
   path dependence. Use the existing RNG and ordered chunks. Test value sums,
   mean gradients, names, unused inputs, non-multiple-of-four tails, ties,
   changed markets, concurrent calls, cache invalidation and fallback.
   Preserve raw script and custom collector equality with general JIT
   sweeps. Use the prepared API for whole-path generation.
4. **Optimal exercise.** Reuse the native fit and disjoint pricing offset.
   Admit frozen scalar spot regression with validated coefficients and event
   widths. Use the same base replay for retrained risk, then add the policy
   bump contributions. Keep conditional, multidimensional, checkpointed and
   randomized-replicate cases on the generic reverse JIT. Verify
   replay against AADET for puts, calls and straddles. Preserve training
   errors and avoid duplicate training.
5. **General reverse sweeps.** Compile contiguous reverse windows on native
   recordings and specialize scalar and vector seeds. Preserve order, sparse
   seeds, nonfinite derivatives, marks and implicit callbacks. Capture scope
   at thread-pool submission. Keep live recording for arbitrary C++ branches.
   Exercise the real curve solver and compare complete outputs. Preserve
   every market sensitivity on both whole-path and general reverse kernels.
6. **Performance and shipping.** Register a core-only benchmark and paired
   runner. Compare actual JIT and AADET on identical products and draws.
   Check the executed backend and all risks before accepting timings. Cover
   short and longer traces, a multi-asset payoff and frozen policy with small
   and large path counts, single and multiple workers. Capture cold and
   repeated times, code generation, RSS and per-worker memory. Use two
   interleaved rounds of ten processes, minima and a 4% threshold. Keep raw
   results and executable hashes. Run selected existing tests and the core
   suite, including disabled builds. Document reproducible commands, defaults
   and limitations.
7. **Higher derivatives and validation.** Cover dedicated differentiated
   reverse loops as well as ordinary tape users. Retain checked arithmetic
   and compensated summation. Verify lifecycle, nested requests, blocked
   Jacobians, repeated sweeps and CPU fallback. A tape of local derivatives
   at one market point cannot authorize general primal replay.

## Risks and release decisions

- A silent fallback can produce a spurious speedup. Test actual execution and
  reject fallback during paired timing. Use AADET on unsupported machines,
  or if code generation is unavailable. Unsupported path operations use general sweeps.
- Keep the existing native compiler and pricing validation authoritative.
  Differential tolerance is 1e-9 for mean values and 1e-8 for risks on the
  fixed fixtures, with separate central differences away from kinks.
  Require bitwise stability across worker counts for ordered chunks.
- Use new core JIT tests for execution and selection, existing script tests
  for compiled and tree equivalence, error contracts and ordered sums.
  Keep the production benchmark in dal-cpp. No public-facade dependency or
  mandatory changes to existing pricing calls. Use scalar and vector recordings for tape dispatch, real curve calibration
  for Jacobians and the script comparison for compiled replay. Exclude
  passive-only matrix and PDE benchmarks.
- Do not switch unsupported modes merely to improve coverage counts.
  Continue to publish explicit limits until their numerical and timing
  gates pass. Platform-specific performance is measured on the current host.

## Measurement scope

- The new engine comparison uses one Release binary with explicit AADET as
  requested. Measure ten script payoffs at four workers, the one-step and
  path-dependent boundary at one and eight workers, and a small scalar case
  with cold compilation. Add three two-factor GSR products with whole-path
  compilation on one and four workers.
  Test curve, scalar, vector and both second-order sweeps at one worker as
  those fixtures contain no parallel work. Compare every returned component
  before accepting an observation. Repeat borderline measurements.
- For the existing regression checks, `tape_perf` covers common reverse
  windows and `jacobian_perf` covers calibration row widths. Use the
  merge-base against master. The new paired experiment is separate from
  the scheduled allowlist. Rate-risk portfolio orchestration, passive
  pricing, PDE, random generation and matrix implementations are unchanged.

The first baseline comparison identified three scalar segmented-path timings
above 4% in both rounds. Specialize the common small arities and repeat
`tape_perf` and `jacobian_perf` (both execute scalar windows). Repeat the
paired GSR, curve and scalar tasks for this kernel. Rerun the independent
paired plan if the linked code layout changes so the report has coherent
binary identity. Keep the initial results separate.

The long64 segmented result remained just above 4% after unrolling.
Isolated four-round measurements on one core changed direction. Check
paired-weight propagation with ordered aliased stores, then use twenty
samples per side per round for tape timings on this WSL2 host. Keep the
same 4% requirement. Include Jacobians for the modified scalar kernel.

The smoke driver executes registered commands directly on unsupported
platforms. Treat an unavailable JIT comparison as an explicit CTest skip
and successful capability detection for that driver. Rebuild and repeat the
new comparison after this change to the CLI. Verify that the gate binaries
and library match the measured hashes before reusing the separate results.

## Next stage

- Move GSR discount observations, numeraires and stochastic state advances into
  the path kernel. Use the prepared passive model on paths. Record the active
  model after parallel reduction and propagate coefficient sensitivities to all
  exposed inputs. Cover bond, cap, swaption, delayed payments, parameter changes,
  bridge draws, concurrent work and unsupported instructions. Benchmark GSR at one and four workers.
- Reuse a calibration graph across iterates only when both its topology and
  current inputs are known. Check exact solver outputs and count graph reuse.
  Benchmark the 23-instrument fixture. Test all maturities and a second quote set. Keep the generic tape for unsupported cases.
- Inspect per-window overhead and segmented replay. Measure long256 full,
  segmented and warm replay on pinned CPUs. Run tape_perf and jacobian_perf
  against the existing merge-base with two interleaved rounds of twenty.
  Retain all raw data. No change to sample thresholds or benchmark definitions.
- Recheck the linked engines on a consistent Release build. Exercise disabled
  code generation, core tests and calibration, script and checkpoint contracts.
  Exclude unrelated passive and matrix benchmarks.
- Every whole-path product uses the changed reverse workspace. Include all 13
  products on four workers and the one/eight-worker boundaries. Gate warm
  minima and block median peak RSS separately at 4%. Replay stress covers
  contributions aliased to states and zero-valued active contributions.
  Keep code size, lane bytes and cold compilation time visible.

The first paired run passed the RSS checks. Scalar recurrence time crossed
the 4% line in one of four blocks. Load the pair of seeds directly and
specialize the third edge. Recheck the scalar recurrence and the tape suite
including aliases and checkpoints. Recollect paired timings on the linked
binary because every case depends on the updated library.

Core tests exposed a bitwise parity failure between normal GSR evaluation
and its passive-constant variant. Send both through the same compiled path,
preserve the opt-in during the final recording and test reuse. Repeat the
paired checks and the core suite after relinking. Keep the initial evidence.
Add a three-factor swap-rate option using passive constants and a differentiated
strike to the engine comparison on one and four workers. This case closes the
specific gap found by the compatibility test.

### Compact storage and replay workspaces

Keep the scalar and vector seed channels independent and retain the 65536
edge limit per expression. Store a local derivative and its destination in
one stream. Limit a release node to 32 bytes on x64. Account for live,
occupied, reserved and cleanup bytes in native recording, checkpoint and
blocked script budgets. Check aliasing, non-finite lanes, partial sweeps,
rewinds, allocation failures and graph output / guard lifetimes.

Compare against the preserved preceding Release build as well as AADET in
the candidate. Run tape_perf for scalar/vector recording, sweeps and
checkpoints, jacobian_perf for shared curve and Jacobian callers. Use the
existing paired jit_perf workloads because every first-order caller uses
the tape, including model prefixes and exercise training. Include the
independent second-order implementations as controls. Verify all prices,
sensitivities and exercise decisions on the selected thread counts. Report
recording/compilation, warm time, working bytes and process peaks separately.
Exclude unrelated RNG, PDE solver throughput and external POC backends.

The first same-engine comparison shows a 20.6% regression for the
eight-worker call despite an improvement on one worker. Move the price
and risk reduction off adjacent shared chunk slots. Preserve path addition
order and count private risk storage. Recheck the paired call, digital and
Asian workloads first. Then rerun the script callers of Evaluate and check
the numerical results of tail, multi-chunk and multi-worker runs. Capture
the final binary identity for the branch gates. The profiling-only high-water
assertion also counts streams, so build with profiling and lifetime diagnostics.

The native gate found +28.93% and +31.56% in the dense 24-by-23
AnalyticJacobian reference. Its seed activates four of about 250 nodes.
The narrow harvest and production Jacobian cases passed. Skip all-positive-zero
groups inside a bounded scalar sweep. Cover partial ranges, mixed signed
zeros, subnormal seeds, a live prefix, repeated traversal and block tails.
Repeat jacobian_perf and tape_perf because both call this sweep. Relinking
the core affects the runtime identity of the paired runs. Repeat the paired
checks on final binaries, keeping the original results and the isolated
scalar check (one initial round measured +4.009% against AADET).

Full-group zero probing improved the dense reference but slowed both sizes
of production curve harvesting. A consumed residual can leave a nonzero
adjoint on an intermediate leaf. Stop precisely at the first nonzero slot
and resume normal dispatch there, preserving the leaf. Keep the same six
Jacobian cases for repair, then retest the sweep callers.

The second sparse sweep passed all six Jacobian cases, but the host had
another active C++ build. Treat that attempt as diagnostic only. Repeat
the paired acceptance checks with no concurrent compilation after the
latest core suite, and retain the initial failure and retry outcomes.

The other compilation jobs continued, so preserve the per-sample host load,
pin each benchmark as planned, and report the loaded-host qualification.
The native 36 checks passed. In the two separate 30-configuration screens,
seven single-worker comparisons had rounds on opposite sides of 4%. Confirm
only these pairs with the same binaries, on the least busy sibling pair
observed over five seconds before sampling. Use two rounds of 20 interleaved
process pairs, the original reduction and the strict 4% threshold. Keep every
initial verdict even if the confirmation is clear.

## Native recording and differentiated reverse

Use space already in a scalar node for its first derivative and a checked
32-bit displacement to the destination. Preserve full addresses for distant
targets, raw recording and vector slots. Keep the logical arity, exact edge
order, consumed-seed handling, diagnostics and clear/rewind boundaries.
Count physical storage separately from logical edges. In the pointwise
second-order arena, derive consecutive statement outputs from the input
prefix. Preserve manually seeded Dupire roots, checked resume and wide replay.

Freeze the last verified JIT build in build/jit7-before. For node recording,
traversal and Jacobian callers use the default tape_perf and jacobian_perf
cases. Check jit_perf scalar/vector short and long traces, curve fitting and
the training/replay paths of a Bermudan and GSR. Use second and shared for
pointwise and independent control, plus the financial second-order Greeks
for Dupire and analytic coverage. Exclude unrelated solvers, RNG, whole-path
code generation and third-party POCs. Use the normal interleaved minima
and strict two-round 4% rule. Preserve raw timings, identities and numeric
outputs. Check both engines, full core, diagnostics and JIT-disabled mode.

To isolate the recording cost from propagation, use an additional diagnostic
for the same unary and three-operand traces while rebuilding the callers.
Record wall times per phase and exact edge and capacity counts. Discard
loaded-host timings for acceptance. Use the existing production benchmarks
for the gate. The new 65,536-step second-order case checks a row array
larger than the small retention tier. Compile the same jit_perf driver
against the pre-change headers and shared library for matched statistics.

The AADET script comparator records ordinary scalar edges on every path.
Check all 14 products numerically against the frozen executable for both
engines at 16,387 paths and four workers (a partial lane group and a partial
chunk). Keep timing selection limited to training, rates and native tasks.
Use the frozen merge-base archive for the native 20-pair regression gate.

The initial long pointwise trace reduced retention but increased peak RSS
5.0–5.3% in four consecutive rounds. Its three arrays grow independently.
Admit and replace the largest weights before growing the two index buffers
so the old weights and new index capacities do not overlap. Check an exact
budget on the 65,536-step graph, then remeasure the affected pointwise
cases. Check a neighboring length for growth-boundary effects. Preserve the
first screen. Recheck the selected tasks on the final linked binaries.

Weight-first growth passes the admission test but both 65,536 and 65,537
retain a 5% process-peak regression. Use realloc for trivial index and dual
arrays so the allocator can grow in place. Keep conservative overlap
admission, rollback on failure and typed new[] for nontrivial wide values.
Recheck the same three cases and include 32,768 and 98,304 steps to cover
adjacent allocation sizes and the 8 MiB release policy.

The differentiated reverse uses one cursor for both the weights and
indices. The five targeted pairs passed with this change. Recheck the
selected JIT and native comparisons on the final linked binaries. For
unresolved comparisons only, select idle physical cores over five seconds
and run two further rounds of 20 alternating pairs on fixed cores. Retain
all screening results.

Four warm path minima crossed 4% in the first native round. Isolate only
short full and segmented, long64 segmented and cashflows segmented via the
existing tape_perf --segmented-path interface. Keep both rounds on the
original binaries and repeat 20 pairs twice with fixed affinity against
the merge base and the preceding JIT. Compare value and gradients, minimum
times and capacities. The isolated run excludes preceding tape benchmarks
so it provides additional evidence, not a replacement for the native gate.

Both native rounds failed these four warm paths. The optimizer outlined
the active path step. Check a cold block rollover in an isolated build of
the caller before a full rebuild. Confirm the change on all four paths,
then rerun the selected suite on final binaries if the repair is retained.

Isolated measurements reproduced the short full path regression against
both baselines. Isolating block rollover or limiting binary compression
alone did not fix it. Store the second destination and weight in the
node for scalar sums and differences with a unit first weight. Preserve
the general layout for multi-result, distant or raw edges. Check aliases,
scaled sums, repeated checkpoint sweeps and both engines. Keep block
rollover and ordinary pair allocation out of the hot sum path. The focused
caller build passed all four comparisons. Relink and repeat scoped tests,
comparisons, native gate and the four isolated checks. The first-order
header affects all callers, including the linked second-order controls.

For the two-edge form also verify the analytic price and derivatives of
alternating scaled sums at 32 steps, across a node block and at 65,536
steps. Compare live and retained bytes against the frozen JIT, with a
vector control. This is an untimed storage and numerical check.

On the final binaries the 65,536-step vector screen needed confirmation.
The separate 65,536-step pointwise boundary screen crossed 4% on two
rounds while the main comparison stayed below. Recheck the latter with
the same 20-pair protocol. The long64 warm segmented path was within
threshold against the merge base but exceeded 4% in both comparisons to
the prior JIT on CPU 14. Recheck only this pair on CPUs 11 and 14, the
main and isolated cores, with two rounds of 40 pairs. Keep both results
and the full gate, and report disagreement on the virtualized host.

The preceding JIT comparison reproduced a 6–8% long64 segmented-warm
slowdown on both CPUs. The branch gate passed. Isolate per-step checks
and update counters per segment without changing operation order, the
number of callbacks, failures or memory budgets. Run the same four path
pairs before retaining a repair. Verify the numeric, script segmented
path and segmented MC callers. The shared library is relinked, so rerun
the scoped final comparisons with restored JIT settings.

The selected calibration minima pass, but its warm median is +4.4%
against the previous JIT. Inspect this single case separately with
two 40-pair rounds on the original CPU after the native gate.

Devirtualization in the single-translation-unit check did not carry over
to the linked executable. Both linked follow-ups show an 8–9% long64
regression versus the preceding JIT. Preserve the static kernel type
through the two step loops and verify base-reference callers, exact
results, counters and checkpoint capacity. Repeat the linked four paths
and the two fixed cores first. Check all segmented callers in both modes
and repeat the same acceptance subset on the final linked build.

The final 32-step full-warm control against the prior JIT was mixed on
CPU 2 (+2.44% and +5.52%), while both merge-base comparisons passed.
Repeat just this control with two 40-pair rounds on the same CPU after
the native gate. Keep the initial two results alongside the recheck.

## Vector lanes and whole-path workspaces

Use the verified preceding Release executable and library in build/jit14/prior.
Reproduce the unresolved 65,536-step eight-channel recurrence against the
earlier frozen JIT before changing the sweep. Use an untimed control for
scalar slots, inactive blocks and checkpoints. Clear contiguous adjoint
ranges without chasing one pointer per node. Inspect the eight-lane
reverse loop for extra source reads and branches. Keep finite checks,
alias order and sparse seed handling. Compare vector 8,192 and 65,536
through jit_perf, plus scalar and curve controls for shared clearing.
Run tape_perf and jacobian_perf against the verified merge-base archive
with two rounds of 20 pairs. Both use the native tape. Unrelated solvers,
third-party engines, Python and Excel are outside these C++ changes.

For script JIT remove reverse work independent of active inputs. Reuse
registers for reverse temporaries before spilling, retaining ordered
updates and all required guard values. Test exact adjoints including
unused inputs, repeated and aliased operands, full and partial packs.
Use all 14 prepared scripts for numerical checks at four workers and
16,387 paths. Time call (size and thread boundaries), Asian (long path),
basket (correlation), upout (branch guards), bermput (LSMC), GSR and
gsr3 (factor coefficients) against the previous JIT and the same build's
AADET, using the existing interleaved runner, minimum time, median RSS,
runtime compilation and worker bytes. Verify script_mc_perf as a smoke
check. Confirm any mixed timing or RSS cases independently in two rounds
of 20 alternating pairs on a quiet CPU set. Keep all raw measurements.

The script generator materializes repeated interval factors and the
worker revisits each guard once per lane. Share only permanently live
identical market values. Preserve four-lane payoff and gradient order.
Check guards as a pack, including denominator zero, degree thresholds,
nonfinite values and partially filled lanes. The selected barrier, basket,
Asian, GSR and short-call cases cover these steps. Keep the previous
timing screen only as diagnostic because another compiler was active.
In a clean recheck with the verified copy, the long vector minimum
varied from +0.25% to +3.78% across four rounds and RSS was within 1%.
Use fresh, identical-layout copies for both sides of the timing comparison
to control file mapping effects. Record peak RSS independently of tape bytes.

The first correct linked build passes the scoped comparisons after
confirmation. The reverse generator still copies every newly computed
register contribution through YMM1. Emit the first write directly into
its allocated register. Keep the old contribution live for accumulation,
especially for x*x. Recheck code size, numerics and the same performance
subset because all entry points link the new library. Include randomized
graph differential checks for reuse across branches and repeated packs.

The final eight-worker Asian screen has a 23.7% higher warm median
despite a 4.6% lower minimum. Four-worker call and Bermudan put cold
medians also grew by 5.9% and 4.1%. Repeat only these three pairs with
the same executable identities and initial CPUs in two 40-pair rounds.
For the conflicting eight-worker Asian case add two 40-pair rounds on
freshly selected idle cores to distinguish the affinity effect. Preserve
the first screen and all repeats including cold, warm and RSS statistics.

## Scalar operand storage and reverse dispatch

For scalar expressions with two independent weights use checked displacements
to both targets. In a three-input addition, a unit operand and a neighboring
weighted operand can be implicit. Keep the node within 32 bytes on x64.
Read and update targets in expression order, including duplicate destinations.
Use the ordinary representation for out-of-range offsets, raw records, vector
seeds and unsupported shapes. Check logical edge counts, live and retained
bytes, repeated reverse with both engines, marks, distant operands, aliases,
signed zero, nonfinite weights and fallback. Preserve recording diagnostics.

Freeze the verified prior JIT at build/jit15/prior. For changes to node.hpp,
tape.hpp, expr.hpp and tapejit.cpp, compare the short and long scalar and
vector recurrences, curve fitting, GSR and Bermudan training with the previous
JIT and the same build's AADET. Use the existing paired sampling, two-round
4% minimum-time gate and RSS checks. Confirm mixed results with two 20-pair
rounds on quiet cores. Use tape_perf and jacobian_perf on the original
merge-base and the new build for recording, reverse, widths and checkpoint
boundaries. Use isolated diagnostics to separate phase cost and retained from
live payload for single- and three-input traces. Verify all 14 script cases
at four workers with 16,387 paths numerically. Exclude independent pointwise
and shared second-order timings, unrelated solver, RNG and binding benchmarks
and external POCs. Test the portable build and diagnostics separately.

A run of three-input updates can read a scalar seed immediately after the
preceding store. Try keeping that contribution in a register in an isolated
emitter only when neither later destination aliases it. Compare against the
first compact layout on the same short and long scalar traces and a curve
control, after the random graph differential. Keep the shorter emitter if
the extra instructions do not improve warm runs. Check all affected
configurations on the retained build.

Four-worker GSR has conflicting minima after two 20-pair confirmation
rounds. Remeasure only this case in two 40-pair rounds on the original
affinity and two on newly selected idle CPUs. Preserve both earlier samples
and the 4% threshold. Report remaining conflicts as inconclusive.

The first round for the 32-step full-warm path was over the limit. Use
the tape_perf --segmented-path selector on this case to separate the
merge-base, verified previous build and current code, each with its
own shared library. Run two interleaved rounds of 40 triples on one
pinned CPU and check every value and gradient. Inspect the scalar sum
dispatch if confirmed. Keep the original gate results.

The short path was slower in both the gate and the isolated check. Group
weighted-pair writes with their allocation, let sums fall through the scalar
dispatch and keep the budget's first tape and the scope's state inline.
Check first admission, detached and readmitted workers, cleanup reservations
and admission failures. Verify memory use with an allocation counter.
Rebuild all header consumers and run the same numerical and performance
selection, including tape_perf and jacobian_perf. Tape capacity is used in
LSMC training, segmented paths and blocked reverse work, already represented
in these tests. Exclude unrelated scratch-buffer allocation and solvers.

## Packed multi-result updates

For a vector expression of the form `x*y + z` with a trailing unit weight,
test packing both weights into one edge slot at widths 4, 8 and 16. Use the
adjoint vector of the immediately preceding node for the first destination
only after checking the node address. Check both signed node offsets before encoding.
Keep the scalar slot independent, use full edges outside the supported
layout and leave the raw API unchanged. Preserve operand order, zero and
nonfinite handling, live storage counts, marks and both engines.

Compare the verified build frozen in build/jit16/prior with the rebuilt
JIT, and compare JIT with AADET in the same build. Use jit_perf vector
at 8,192 and 65,536 steps for recording through reverse. Measure recording
and reverse separately and include widths 4 and 16 plus a nonadjacent
control. The shared Number_ writer warrants the scalar recurrence, a curve,
GSR and Bermudan control, and numerical checks on 14 script products.
Use tape_perf for active-constant fallback, widths and segmented paths,
and jacobian_perf for the common scalar writer. Retain the two-round 4%
thresholds, paired sampling, compile time, memory, numeric outputs and
build identities. Exclude independent second-order kernels, external
POCs, bindings, random generators and unrelated solvers. Test disabled
code generation, diagnostics and cross-engine reuse of a recording.

The initial vector-displacement experiment added about 5% to the short
scalar loop. In a mixed workload, separately allocated vector blocks were
too far apart for packing after the first block. Share the scalar node
distance checks, retrieve destination vectors through those nodes and
keep compact writes out of the scalar hot path. Repeat the targeted
scalar/vector screen and explicitly force distant allocations.

The node layout restored the short scalar timing. Use fixed-size vector
allocation and keep rare nonfinite branches outside the dense update.
Add vector4 and vector16 to jit_perf alongside vector (eight lanes). Check
the recurrence and both partial derivatives in every lane against a
closed form outside the timed region. Compile this driver with the
frozen headers and library as well as the candidate so the new sizes
are paired on identical inputs. Keep the earlier executable separately.

The production vector recurrence is serial and the multi-worker scripts
mostly use whole-path code. To check parallel use of the changed writer
directly, run four pinned, independent 65,536-step eight-lane gradients
per batch. Verify all lanes, thread-local tapes and shared compilation
counts. Measure cold and repeated wall time, retained bytes and process
peak in two interleaved rounds with 20 process sets each. This supplements
the existing regression gate.

Four-worker Bermudan put timings against the previous JIT still straddle
4% after two 20-pair rounds. Retain the initial and confirmation data
and remeasure only this comparison with two 40-pair rounds each on the
original CPU list and a fresh set. Do not change the threshold or any
numerical checks. Report unresolved disagreement explicitly.

The short full-warm scalar check in the first native round measured
601 ns on the ancestor and 659 ns on the candidate. Isolate that case
on the ancestor, previous JIT and candidate with the existing selector,
two rounds of 40 triples and an exact value and gradient check. Preserve
the original gate verdict independently of the diagnostic.

The gate also failed both active-constant recording loops. GCC emitted
an out-of-line FromExpr call for every three-input step. Compare sizing
and inlining variants on the existing traces and the active-constant
caller before a full rebuild. The 32-step full-warm selector was also
slower than the previous build in both rounds. Check scalar seed access
and the same selector. Retain the original evidence and verify all
affected paths on the rebuilt binaries. The first four-worker driver
read an identical inherited maximum RSS for each process. Read Linux
VmHWM from the new process image, as jit_perf does, and repeat with
the corrected memory measurement.

The isolated sum and trailing-unit variant restored inlining in BuildChain
and passed the focused short selector while retaining the vector speedup.
Keep this specialization limited to sums. Preserve the explicit tape
overload used by forward-over-reverse. Rebuild all header users. Rerun
the same scoped acceptance set and include the original short selector,
the gradient drivers and full forward-over-reverse value, derivative and
allocation tests. Exclude independent second-order performance.

The final process RSS for the previous JIT grew by about 8 MiB even
for the unchanged scalar control. The newer binary did not show this.
Keep the original pairs. Inspect anonymous and file-backed RSS for the
same binaries and for byte-identical copies on the same filesystem.
Repeat the scalar 8,192-step control, three long vector widths and
four-worker eight-lane workload only, with identical launch order
controls and at least two rounds of 20 process sets. Report the matched
copy measurements separately from the original process peaks. Use
retained capacity to attribute the storage change. The short four-lane
JIT median is above AADET despite lower minima. Repeat that comparison
on the same CPU and a separately selected CPU to gauge variability.

## Short recording lifecycle

Use the verified build frozen in build/jit17/prior as the incremental
baseline. Keep one node block when clearing an unbudgeted tape. Later
appends must reconstruct every live node, including zeroing adjoints.
Clear must reset marks, release additional blocks and preserve reverse
event and diagnostic lifetime semantics. Leave explicit budgeted node
replacement and ordinary BlockList default initialization intact.

Return the mode guard by value with sole ownership, movable construction
and early reset. Existing auto callers keep the same lifetime. On cold
entry reserve cleanup before any tape allocation. On warm entry check
the actual returning tape payload and cleanup space together under the
budget mutex. Keep all other workers charged, including detached ones.
No partial admission may survive a failure.

Use allocation probes for empty and grown clears and scalar/vector mode
switches. Verify stale charge refresh, exact and insufficient budgets,
cold failure, concurrent workers, guard transfer, reset and exception
unwinding. Rebuild affected callers and test portable, diagnostic and
JIT configurations. Check 14 script products with 16,387 paths, the
random graph and special-value comparisons and the existing curve checks.

For mode selection and clears compare cold and warm 32-step native full
and segmented runs, an allocation-counted lifecycle driver and the
existing 8,192 and 65,536 step scalar and eight-lane kernels. Include
the four-worker eight-lane case for thread-local lifecycle. Check a
curve, GSR and Bermudan control for shared recording and worker plumbing.
Use fresh equivalent file copies for both releases and compare AADET
within the current build. Keep both process timings and RSS. Preserve
two 20-pair rounds and the 4% gate for tape_perf and jacobian_perf versus
the merge base, plus the existing short selector with 40 triples per
round. Confirm mixed outcomes with two 20-pair rounds on quiet CPUs.
Do not repeat independent second-order, RNG, other widths' performance,
external POCs or wrapper performance. The engine dispatch, vector kernels,
model arithmetic and binding implementations are unchanged.

The 32-step selector in tape_perf includes a budget and kernel work but
does not pair both engines in one build. Include the same short length
on the existing scalar and eight-lane jit_perf recurrences, with their
closed form checks and full sampling. Keep all other benchmark plans.

Retaining the oldest node block increased physical slots in the mixed
graph check by 25,108 because later allocations crossed the signed
offset range after a clear. Retain the newest node block on unbudgeted
clear, even when already rewound. Verify the selected block and fresh
node fields explicitly. Repeat the graph check at default and two
controlled allocator thresholds. Release the deliberately distant block
in the test driver between layouts. Preserve the numerical and allocation
checks. Use the same selected cases on the final header rebuild.

The first Release core run exposed a retained-memory failure when a
three-factor GSR worker switches to passive constants. Keep the exact
occupied-byte and whole-block assertions. Probe the block addresses and
physical edges before and after the switch. Restore fresh node storage
when changing to a shared passive sink trims a multi-block graph. Verify
the narrow switch with default and fixed allocator thresholds and both
engines, including the budgeted path. Check the existing GSR3 selector
in addition to the original timed cases because it uses this mode.
Rebuild affected callers and verify the new shared library throughout.

Both four-worker GSR controls cleared the two additional 20-pair
rounds against the previous JIT. Only the new 32-step eight-lane
comparison against AADET still crossed the threshold inconsistently.
Repeat that case alone with two 40-pair rounds at the original
affinity and on a newly selected idle core. Preserve every result.
The direct short-graph probe and the standard recurrence disagree on
the engine ordering. Check 32 consecutive batches of 128 warm calls of
the original eight-lane Gradient helper with its original per-call
timer, clearing and output allocation. Use the same CPU as the first
comparison and two 40-pair rounds. Report this duration diagnostic
separately from the unmodified standard benchmark.

## Edge capacity and short vector sweeps

Use the verified build in build/jit18/prior for the incremental
comparison. Reduce the routine edge allocation to 8,192 entries,
bounding fresh x64 Release capacity at 512 KiB. Keep contiguous
reservations through 65,536 entries, including raw records. Account
for real physical block sizes in the budget, live diagnostics and
LSMC checkpoints. Reuse blocks across rewind, preserve marks and
refund failed allocations. Preserve adjoint width through 32,768.
Check 32-step eight-lane time by process and across 4,096 calls.
Use experiments to select any additional vector change.

BlockList and Tape affect scalar and vector graph construction,
capacity scopes, segmented paths, curve Jacobians and script workers.
Check narrow and wide requests, default and custom budgets, diagnostic
lifetimes, sanitizer builds, both engine configurations and the
existing GSR storage oracle under three allocator layouts. Use 20
analytic input shapes, the prior randomized and special-value drivers,
forced distant blocks, and 14 script products with four workers and
16,387 paths. Rebuild clients. Use tape_perf and jacobian_perf with
the branch gate, and pair jit_perf scalar and eight-lane short, medium
and long recordings, curve, GSR, GSR3 and Bermudan put against both
the prior JIT and current AADET. Include four concurrent eight-lane
gradients and the 32-step timing windows. Repeat mixed comparisons on
idle CPUs. Retain two 20-pair gate rounds and the 4% threshold. Exclude
unrelated higher-order storage, RNG, binding performance, passive PDE
and external POCs. They do not use this stream or reverse kernel.

The native code cache currently keeps one entire assembler per compiled
shape. Test the retained C++ allocations and executable protection for
all fixed kernels before changing ownership. Keep the finalized code
in an owned 4 KiB buffer. Discard the assembler and labels on return.
Ensure every supported width fits, CPU and engine gating still apply,
threads reuse the same kernels, and byte counts track emitted code.
Include second and shared in the paired measurements because both
visitor shapes and the dual kernel share this cache. Preserve the
dynamic code generator for graph-specific Script MC programs.

For adjacent eight-lane packed updates, prototype forwarding the first
destination after ordered accumulation. Validate alias, exceptional
weight, leaf, block and checkpoint exits before timing. Compare the
same 32-step window and 8,192/65,536-step Gradient on alternating
processes. Keep only a repeatable improvement. Do not preheat the CPU
or change the selection of either engine.

The 2 MiB LSMC bumped-fit rejection now succeeds in Release. Measure
both admission boundaries on a fresh thread and compare all named
risks with a generous budget. Preserve an explicit post-pricing
rejection and retry. Under a forced 8 KiB mmap threshold the shuffled
GSR passive switch showed 23,344 instead of 121,440 bytes saved. Log
physical edge counts and actual block distances in that sequence,
including mixed heap and mapped blocks. Check both engine preferences
and rerun affected tests before accepting timings. Keep the numerical
checks and the original packed-layout capacity and occupancy checks.

The address trace showed 26,627 occupied edge slots for ordinary GSR
and 32,758 for the shared sink with a mixed heap and mmap layout.
Both compact graphs use 26,622 slots. Keep the exact block assertion,
the exact byte delta for compact ranges and a positive saving in all
layouts. Independently count physical slots including skipped tails
for all three recordings. Add LsmcCheckpoint to both build modes
because the existing 257-path fixture fits in 2 MiB. Check 513 paths
for post-pricing rejection, then recover with 64 MiB. Rerun the core
suite after relinking the tests to include both modified fixtures.

The initial pairs show a greater than 4% warm median increase for
four-worker GSR and 32-step width eight despite passing minima. The
short vector also has a higher median than AADET. Repeat these three
comparisons on the same and freshly selected CPUs with two 40-pair
rounds each. Preserve first results. Repeat the two bundled probes
because all three scalar direct-call minima were split and four-worker
gradient cold start increased. Use the same drivers, two 40-triplet
rounds, with identical checks. The 8,192-step second-order selector
has already had its two 20-pair confirmation rounds, both within 4%.

Idle ranking selected CPU 4 twice for the single-thread tests.
Check just the two short vector contrasts on a disjoint physical
core. Both four-thread runs show increased cold time despite the
warm improvement. Keep the four-thread harness, 40 triplets per
round and original CPU set fixed. Compare glibc's two allocator
thresholds used in the layout tests to locate allocator sensitivity.
These are explanatory controls only. Do not change process defaults.

## Cold multithreaded recordings

The previous four-worker measurement showed a 9.7–11.8% increase
in first-call time on 65,536-step eight-lane gradients. Isolate
allocation, recording and reverse costs, including page faults and
retained storage. Prototype smaller ordinary arrays on the same
allocator. Use the existing numbered recurrence, first check all 17
outputs, one shared kernel and engine selection, then compare cold
and repeated calls at four and eight workers. Keep a change only
if repeatable startup gains justify any costs on hot calls or RSS.
Do not change global allocator policy or prewarm the kernel.

Preserve 65,536 operands, 32,768 adjoints, zero and alias semantics,
checkpoint ranges, capacity rollback, accurate profiling, retained
LSMC charges and blocked replay estimates. Use narrow and maximum
width tests plus exact and partial block boundaries. If a shared
header changes, rebuild affected binaries, both engine configurations
and the Linux binding probes. Verify scalar and vector randomized
graphs, nonfinite and distant layouts, sanitizers, GSR heap layouts
and 14 four-worker scripted products with 16,387 paths.

Pair against the immediately preceding JIT and current AADET on
scalar and eight-lane recordings at 32, 8,192 and 65,536 steps.
Include curve calibration for Jacobian storage, a Bermudan put for
LSMC and both GSR models for model preprocessing and passive constants.
Apply the repository 4% two-round gate to tape_perf and jacobian_perf.
Keep the adjacent short-call and direct allocation probes. Exclude
second-order arenas, unrelated RNG, binding performance and external
POCs, which do not use these native first-order block lists.

On the two initial CPU sets, downsizing every stream halved the
four-thread cold time but showed mixed warm minima after eight
repetitions. Compare 64-byte vector alignment and a longer timed
window on the cold finalists before choosing the storage. Retain
the original eight-batch metric for final comparisons.

All-stream candidates had higher warm medians at eight repetitions.
Test the vector-only change with 64 and 96 KiB blocks, with and
without 64-byte alignment. Retain the 128 KiB node and edge arrays
if the narrower change protects warm throughput. Exercise exact
width limits and live-tail clearing on any selected implementation.

The same 2 MiB LSMC probe now admits both the original 257-path
case and the 513-path rejection fixture with either engine. Locate
an interior rejection point where initial training still fits and
only a bumped fit is refused. Keep the original budget, verify price
and risk parity at 513 paths, and require a successful retry after
a rejection. Recheck just the affected checkpoint and budget cases.

The new rounding rule can leave a partial tail at widths just over
4,096 and 8,192, outside the randomized small-width sweep. Check
values, every gradient lane and capacity on both sides of these
boundaries plus the largest supported rows on a fixed short graph.
This is an untimed storage check with no change to the timing matrix.

The first 64 KiB vector trial reduced four- and eight-worker cold
medians, but the single-thread 65,536-step vector benchmark retained
8,585,216 bytes and exceeded the 4% warm limit in all four rounds
and both confirmation rounds. Its standalone worker harness used only
7,667,712 bytes per thread. Stop this trial before branch timing.
Compare the *initialized* benchmark layout to the worker harness,
checking address reach and edge use. Recheck the affected scalar and
vector sizes with forced heap and mapped layouts. The 12-node 4,097-
and 8,193-lane storage checks grew to 1 and 1.8125 MiB. Bound this
tail waste without reducing supported widths. For a shared header
repair repeat the original acceptance set on freshly built binaries.
Keep the first trial for diagnosis only.

The repaired 32-step eight-lane case against AADET exceeded 4% in
both initial rounds but both confirmation minima favored JIT. Both
sets of medians favored AADET. Repeat this case alone, two rounds of
40 pairs on the initial core and on a freshly selected core. Retain all
outcomes alongside the independent 4,096-call window experiment.

The host sampled a concurrent compiler during both primary threaded
runs and its load changed during the branch comparison. Repeat just
the four- and eight-worker eight-batch probes on newly sampled cores,
with the same two rounds of 40 triplets, to assess whether the startup
effect depends on the original CPU choice or host activity. Retain
both CPU sets, all observations and compiler samples.
