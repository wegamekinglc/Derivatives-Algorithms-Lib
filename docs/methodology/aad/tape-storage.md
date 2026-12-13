# Tape Storage and Capacity

Tape snapshots distinguish live graph payload, occupied blocks and retained
capacity. Capacity includes storage available for reuse after rewinding. See
[the capacity scope API](../../../dal-cpp/dal/math/aad/tapecapacity.hpp) and
[request profiling](profiling.md) for measuring complete valuations.

## Native Tape Storage

The native `Tape_` in `dal-cpp/dal/math/aad/tape.hpp` owns separate block lists
for nodes, local derivatives, operand-adjoint pointers, and multi-result
adjoints. `RecordNode<N_>` reserves one node and, for nonzero `N_`, `N_`
derivative and pointer entries. Multi-result mode also reserves and zeroes the
node's result-adjoint slots. These allocations use the receiving tape object,
including for a caller-owned tape.

Each node block holds 4,096 nodes. Appending nodes with `RecordNode` alone
leaves at most 4,095 unused slots in the last block of a fresh nonempty tape.
A mark or reverse event at a full block boundary can allocate an empty block
in advance. Rewind can retain additional blocks for reuse.
Derivatives and operand pointers each use blocks of 65,536
entries, and vector adjoints use blocks of 32,768 doubles. `ZeroAdjoints`
walks the live part of each node block in recording order, clearing the scalar
slot and, in multi-result mode, all vector lanes.

All arities share the same allocator. The three-input specialization uses
compiler-specific attributes to prevent inlining the allocation call; it
does not change the storage or recording rules. A block list
advances when the next reservation does not fit, reuses an existing next block
after rewind, and allocates a block when needed. Mark and rewind therefore
support storage reuse without promising allocation-free AAD evaluation.
`dal-cpp/tests/math/aad/test_tape.cpp` covers independent stream rollover,
reuse, aliased operands, multiple results, and caller-owned tapes.

`AAD::MeasureTape(tape)` in `dal/math/aad/statistics.hpp` explicitly scans a
native recording for its node and edge counts. It reports three storage measures:

- `liveBytes_`: node objects, recorded edge derivatives/pointers, and logical
  vector-adjoint slots for the current uniform recording mode.
- `occupiedBytes_`: storage through each block-list cursor, including skipped
  block tails and any retained cursor in an inactive storage stream.
- `capacityBytes_`: currently allocated block arrays and owned reverse-event
  storage, including capacity retained after rewind. Event storage includes
  descriptors, the lazy owner, event-table capacity and numeric caches. Scalar
  list bookkeeping and allocator overhead are excluded.

`reverseEvents_` counts recorded operators and `reverseEventCapacityBytes_`
reports their currently owned storage separately. `reverseScratchPeakBytes_`
records the largest simultaneous numeric scratch reservation above a retained
event cache during reverse, including admitted allocations that subsequently
fail. It resets on complete clear/rewind. The scalar
`liveBytes_`, `occupiedBytes_` and `blocks_` measures exclude event storage;
the scratch high-water value is not another retained-capacity contribution.

`blocks_` counts current blocks, rather than cumulative allocations. In a window
that only grows storage, the block-count increase measures new block allocations;
it does not count allocations elsewhere in a valuation. Empty tapes retain one
block per storage stream. A snapshot is neither a high-water counter nor process
RSS. Capture it at the relevant graph boundary to observe current capacity, and measure RSS
separately. Call the scan on the owning thread while recording and reverse work
are stopped. It maintains no per-node counters in normal execution.

The native `tape_perf` and `jacobian_perf` executables accept `--diagnostics` to
print these snapshots outside timed loops. Use their default invocation for
throughput comparisons. Tape cases include active/passive constants and vector
widths 1, 4, 10, 16, 32 and 64, with analytic value/gradient checks. The historical
`100K nodes` case labels remain for regression continuity; the diagnostic node
count describes the actual fused graph, including active constants.
Jacobian cases retain the synthetic full-clearing reference and additionally
call `HarvestCurveJacobian` for 23-by-24 and 95-by-96 Jacobians. Proven-prefix
harvesting uses a dependency range established by the fixture itself.

`jacobian_perf --structural` compares scalar and vector harvesting on these same
graphs. Each residual uses at most four consecutive columns, so four colors
suffice. The dense cases use widths 1, 4, 8 and 16. The colored cases use
one or four lanes. Width 1 uses scalar storage. The harvest timer reuses a
recorded graph and includes matrix recovery. The full timer also registers
inputs, records the graph and closes the scope. Colored full requests build
the supports, plan the coloring and bind the inputs inside that timer.
Both paths verify every matrix entry against the formula. Production curves
require their own dependency proof before they can use this compression.
