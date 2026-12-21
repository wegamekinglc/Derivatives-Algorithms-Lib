# Tape Storage and Capacity

Tape snapshots distinguish live graph payload, occupied blocks and retained
capacity. Capacity includes storage available for reuse after rewinding. See
[the capacity scope API](../../../dal-cpp/dal/math/aad/tapecapacity.hpp) and
[request profiling](profiling.md) for measuring complete valuations.

## Native Tape Storage

The native `Tape_` in `dal-cpp/dal/math/aad/tape.hpp` owns separate block lists
for nodes, edges and multi-result adjoints. The raw `RecordNode<N_>` API reserves one
node and `N_` adjacent entries in `edges_`. Each raw `TapeEdge_` holds a local
derivative and its destination address. Raw recorders must fill both fields
before propagation. Multi-result mode also reserves and zeroes the
node's result-adjoint slots. These allocations use the receiving tape object,
including for a caller-owned tape.

A scalar node can hold a local derivative and a signed 32-bit displacement
to its destination. The displacement is measured in bytes from the node's
scalar adjoint. A naturally aligned destination leaves three low bits
available to distinguish these inline representations.

- A sum or difference such as `x + a*y` uses the unit weight of the first
  operand. The node stores the second destination and its derivative.
- A weighted pair such as `x*y` has two displacements and two derivatives.
  The second displacement occupies the word otherwise used for the arity.
- For `x*y + z`, `z + x*y` and `z - x*y`, the unit contribution from `z`
  comes last or first in expression order. When `x` is the immediately
  preceding node in memory, its destination is implicit. Both remaining
  displacements and both nontrivial derivatives fit in the node.

The recorder checks both distances before encoding a pair. Where a compact
scalar form does not fit, it can still keep the first edge in the node and
write the rest to the edge stream.

At widths 4, 8 and 16, a vector expression such as `x*y + z` can store both
local derivatives in one edge slot. The first operand must occupy the
immediately preceding node in memory. Two signed 32-bit byte displacements
identify the other nodes. Each destination node supplies its own vector
address, so adjoint blocks can be far apart. Other vector expressions and
raw records use full edges. Both engines update destinations in expression
order even when several operands share an adjoint.

`NumArguments()` counts all operands. `StoredEdges()` counts physical entries
in the edge stream. An eligible eight-lane update has three operands and
one entry. Its live payload on x64 without diagnostics is 112 bytes, including
the 32-byte node, 16-byte pair of derivatives and 64 bytes of adjoints.
Keep recorded nodes at their original addresses until the last sweep.
Recompile C++ clients with the same tape headers as the library. The
recording and reverse code must agree on the node encoding.

Each node block holds `AAD::BLOCK_SIZE` (2,048) nodes. Appending nodes
with `RecordNode` alone leaves at most 2,047 unused slots in the last
block of a fresh nonempty tape.
On x64 without lifetime diagnostics a node uses 32 bytes and an edge
uses 16 bytes. The scalar adjoint stays in the node even in vector mode.
An ordinary edge block holds `AAD::DATA_SIZE` (8,192) entries. An
ordinary vector block holds `AAD::ADJ_BLOCK_SIZE` (8,192) doubles.
Vector arrays start on 64-byte boundaries, so an eight-lane recording
keeps each row on one cache line on x64.

The limits for a contiguous row are `AAD::MAX_NODE_EDGES` (65,536)
operands and `AAD::ADJ_SIZE` (32,768) adjoints. If the row does not
fit, the tape reuses the first large enough block after the cursor.
New edge arrays round up to a multiple of 8,192 entries. Vector rows
up to `AAD::ADJ_BLOCK_INCREMENT` (1,024) lanes use ordinary blocks.
For wider rows, the tape takes enough whole rows to cover at least
8,192 doubles and rounds the allocation up to a multiple of 1,024
doubles. For example, two 4,097-lane rows fit in a 9,216-double block.
A maximum-width row needs a 256 KiB array in addition to the first
64 KiB vector block.

A fresh x64 tape without lifetime diagnostics holds 256 KiB of arrays,
comprising 64 KiB each for nodes and adjoints and 128 KiB for edges.
The edge and vector streams initialize only the slots used by a recording.
`Clear` retains their first blocks and returns any additional blocks. Outside a capacity
scope it keeps the most recently allocated node block, even after a rewind.
This helps subsequent allocations stay within range of compact offsets.
Each append constructs a fresh node with zero adjoints. Clearing invalidates
all old nodes and resets the mark, even when addresses are reused.

When enabling passive constants trims a recording with multiple node
blocks, the worker starts with a fresh block. This helps keep the shared
constant sink within reach of compact offsets as the recording grows.

With a capacity scope active, clearing replaces the node block. This
replacement also serves the switch to passive constants. The cleanup
budget covers the overlap between the old and new node storage. A fresh
worker reserves cleanup space before allocating its first tape.

A capacity budget stores the first tape's charges directly. Additional worker
tapes have separate entries with stable addresses. Each scope owns its
accounting state. Closing a scope releases its cleanup reservation but keeps
the tape's cached capacity charged. On readmission the budget checks the
returning tape's current storage and its requested cleanup space together.
This accounts for blocks released while detached. Charges for other tapes
stay in place. Use the same budget and scope headers as the linked library.

`ZeroAdjoints` clears the scalar slot on every live node. When the vector
width divides `AAD::ADJ_BLOCK_INCREMENT` exactly, it clears the contiguous
vector stream up to its current cursor in a separate pass. Other widths
use the vector attached to each node to skip unused block tails.

At a full block boundary, `Mark` saves the current position without reserving
another block. A block list advances when the next reservation does not fit,
reusing a retained block after rewind or allocating one if needed. Iterators
treat the end of one block and the start of the next as the same position.
Recording a reverse event can still reserve a successor to a full node block.

`AAD::MeasureTape(tape)` in `dal/math/aad/statistics.hpp` explicitly scans a
native recording for its node and edge counts. It reports three storage measures:

- `liveBytes_`: node objects, separately stored edge entries, and logical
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

`blocks_` counts current blocks. Each edge or vector block owns a separate
array. Use `capacityBytes_` to account for the actual block
sizes, including any wide rows retained after a rewind. Capture the
snapshot on the owning thread at the relevant graph boundary while recording
and reverse work are stopped. The scan maintains no per-node counters
during execution. Measure peak process RSS separately.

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
