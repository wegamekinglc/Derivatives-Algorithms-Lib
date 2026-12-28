# Script Engine

This note describes the script-engine pipeline that turns a human-readable events
table into an evaluable expression tree, and the visitor passes that transform it
before simulation or valuation. The implementation lives in `dal-cpp/dal/script/`.

## Contents

- [Architecture](#architecture)
- [Parser and AST](#parser-and-ast)
- [Vectors and Bounded Loops](#vectors-and-bounded-loops)
- [Events and Schedules](#events-and-schedules)
  - [Payment lag](#payment-lag)
- [Public C++ Settings](#public-c-settings)
- [Historical Fixing Preparation](#historical-fixing-preparation)
- [Core Double/Tree Fixing Valuation](#core-doubletree-fixing-valuation)
- [Early-Exercise Valuation (LSMC)](#early-exercise-valuation-lsmc)
- [Core AAD/Tree Fixing Valuation](#core-aadtree-fixing-valuation)
- [Preprocessing Pipeline](#preprocessing-pipeline)
- [Domain Processor](#domain-processor)
- [Constant Condition Processor](#constant-condition-processor)
- [Fuzzy Evaluator](#fuzzy-evaluator)
- [Pipeline Ordering](#pipeline-ordering)
- [Simulation and Evaluation](#simulation-and-evaluation)
- [Visitor Machinery](#visitor-machinery)
- [Examples](#examples)
- [Product Archive and Diagnostics](#product-archive-and-diagnostics)
- [Core Calibration Contracts](#core-calibration-contracts)
- [Product Debug Outputs](#product-debug-outputs)
- [See Also](#see-also)

## Architecture

The script engine is split into two independent halves connected by a well-defined
interface:

1. **Preprocessor** (`dal-cpp/dal/script/preprocessor.hpp`) — resolves the
   "definition" half of an events table: constant variables, numeric vectors,
   textual macros, and schedules. Produces dated event descriptions. Does not build an AST and knows
   nothing about nodes.

2. **Parser** — consumes the preprocessor's output and builds the AST (expression
   tree) of `Node_` objects. Operates independently of the preprocessor, so the two
   halves can be developed and unit-tested in isolation.

After parsing, a sequence of **visitor passes** (domain analysis, constant-condition
folding, evaluation) walks the AST to prepare and execute it.

## Parser and AST

`Parser_` (`dal-cpp/dal/script/parser.cpp`) consumes a token stream produced by
the lexer (`dal-cpp/dal/script/lexer.cpp`) and builds an expression tree of
`Node_` objects (`dal-cpp/dal/script/node.hpp`). Every node holds a vector of
child expressions in `arguments_`, so arithmetic, conditions, assignments, and
control flow all share one polymorphic hierarchy.

Each parse returns an independent tree. The parser allocates nodes in blocks
and releases each block when its last node is destroyed. A visitor can move a
subtree out of its parent and retain it after the parser is gone.

For repeated short events with identical spelling, a parser can reuse a
sequence of node constructors. It binds the current source row and event date
to the new tree on each call. Events with `FIX`, delayed payments or `FOR`
still go through the grammar so index resolution, payment dates and loop
limits are checked on every call. Merged rows keep their full origin map.

### Lexer

The parser reads token text through views into the event string. The public
`Lex` function (`dal-cpp/dal/script/lexer.hpp`) uses the same scanner and returns
positioned `Token_` values that own their text, including the complete spelling
of an `IndexLiteral_`. `SourceLocation_` records the offset and one-based line
and column in the expanded event text. The preprocessor supplies the one-based
table row and expanded event date. `Tokenize` produces strings directly for
schedule parsing.

The lexer preserves bracket contents, FX slashes, and EQ delivery suffixes as
one index literal. Scalar numeric literals accept decimal notation and a signed
exponent such as `1e-7` or `2.5E+3`. A simple `name[constant]` token outside `FIX` becomes a vector
entry; `FIX` continues to parse named market indices. Commas and parentheses inside brackets remain name content;
the index argument ends at a comma or closing parenthesis outside the brackets.
Nested brackets, quotes, unmatched brackets, and unsupported script characters
raise errors. The shared `IndexLiteralRanges` scan also identifies the regions
that the preprocessor protects from substitution.

### Precedence Levels

The parser implements expressions as a cascade of precedence levels, each
delegating to the next tighter level:

| Level | Operator class          | Produces                                                                                                                       |
|-------|-------------------------|--------------------------------------------------------------------------------------------------------------------------------|
| L1    | `+`, `-` (binary)       | `NodeAdd_`, `NodeSub_`                                                                                                         |
| L2    | `*`, `/`                | `NodeMulti_`, `NodeDiv_`                                                                                                       |
| L3    | `^` (right-assoc)       | `NodePow_`                                                                                                                     |
| L4    | unary `+`, `-`          | `NodeUPlus_`, `NodeUMinus_`                                                                                                    |
| Atom  | literal, variable, func | `NodeConst_`, `NodeVar_`/`NodeConstVar_`, `NodeVectorEntry_`, `NodeVectorReduce_`, `NodeSpot_`, `NodeFix_`, and math functions |

Parenthesised sub-expressions re-enter at the top level through a shared
`ParseParentheses` helper. Conditions form a parallel cascade — `OR` (loosest)
binds over `AND`, which binds over comparison elements — producing `NodeOr_`,
`NodeAnd_`, and the comparison/equality nodes.

### Reserved Keywords and Variables

A fixed reserved-word set (`IF`, `THEN`, `ELSE`, `END`, `FOR`, `APPEND`, `SUM`,
`AVERAGE`, `PAYS`, `ON`, `AND`, `OR`, `SPOT`, `FIX`, `MAX`, `MIN`, `LOG`, `SQRT`,
`EXP`, `DCF`, `EXERCISE`) cannot be used as variable names. A plain non-reserved
alphabetic token becomes either a `NodeVar_` (looked up in the
preprocessor's constant-variable map and promoted to `NodeConstVar_` if it
resolves there), or a vector name in a vector operation. Statements include
scalar assignments (`=`, `NodeAssign_`), vector-entry assignments
(`NodeVectorAssign_`), `APPEND` (`NodeVectorAppend_`), payments (`PAYS`,
`NodePays_`, with an optional [payment date or lag](#payment-lag)),
`FOR/END` blocks (expanded into `NodeCollect_`), and
`IF/THEN/ELSE/END` blocks (`NodeIf_`, with
`firstElse_` indexing the else-branch within `arguments_`), or early-exercise
clauses (`EXERCISE <value> [IF <condition>]`, `NodeExercise_`, at most one per
event and only at the event top level). A second `EXERCISE` in one event raises
`DuplicateExercise` and one nested inside an `IF` raises
`UnsupportedExerciseNesting`; a condition that ends on a statement keyword
raises `InvalidExerciseCondition`. All three carry input row/line context.

Physical settlement uses a separate stream parser. A dated `EXERCISE INTO` row
gives the holder the option to enter the named stream on that date. On a hard
pricing path, the holder exercises on the first eligible date when the estimated
delivery value is positive and strictly exceeds the estimated continuation value.
Exercise delivers the stream's coupons on their scheduled payment dates. If the
holder passes on every date, the option pays zero on that path.
See [physical exercise into cash flows](../models/gaussian-short-rate.md#physical-exercise-into-cash-flows).

`FIX`, `EXERCISE`, `FOR`, `APPEND`, `SUM`, and `AVERAGE` are also reserved for macro and constant-variable
definitions. A conflicting definition or variable produces `ReservedIdentifier`
with source context and a request to rename it. Keyword comparisons are
case-insensitive.

### Vectors and Bounded Loops

Numeric vectors are path-local script state. `APPEND(v, expression)` adds one
value, while `v[index]` reads or assigns an entry. Indices start at zero and
must resolve to a nonnegative integer literal, a numeric constant defined in
the events table, or a `FOR` counter during parsing. Runtime expressions and
scalar variables cannot serve as indices. An indexed assignment beyond the
current size extends the vector and fills skipped entries with zero. Reading a
missing entry raises `VectorIndexOutOfRange`. `SUM(v)` returns zero for an empty
vector; `AVERAGE(v)`, `MIN(v)`, and `MAX(v)` raise `EmptyVectorReduction` when
empty. The existing multi-argument scalar `MIN` and `MAX` remain available.

An undated row can define an immutable numeric vector, for example a row named
`STRIKES` with text `[80, 100, 120]`. Its entries and reductions resolve to
numeric constants during parsing; assignment and `APPEND` to that name fail.
These fixed values do not become AAD risk parameters. The same events-table
form is accepted through C++, Python, and Excel product entry points because
the serialized product retains the original table rows.

`FOR(i, start, end) ... END` repeats its body for integer counters in the
half-open range `[start, end)`. Bounds resolve to nonnegative integer literals,
defined numeric constants, or enclosing loop counters; a decreasing range is
invalid, and equal bounds execute zero times. Nested loops work. The parser
expands the loop body into the existing statement AST, replacing counter reads
with numeric literals. A single loop may have at most 10,000 iterations.
Loop expansion permits at most 100,000 loop-body statement parses per event.
Each statement parsed directly in a `FOR` body counts on every iteration;
nested `FOR` statements and their body parses both count. An empty range still
validates its body once and consumes this budget, despite emitting no body
statements. This limit measures parsing work rather than final AST size.

The budget resets at the start of each top-level `Parser_::Parse` call,
including calls after an earlier error. In a product, different preprocessed
event dates have separate budgets; rows merged onto the same date share one
budget.

Both bounds and vector indices must be at most 1,000,000. The counter cannot
be assigned or reused as a nested counter. Vector names and loop counters start
with an ASCII letter and may contain ASCII letters, digits, underscores, and
dots. `EXERCISE` remains a top-level event statement and is rejected inside `FOR`.

```text
STRIKES  [80, 100, 120]
WEIGHTS  [0.2, 0.3, 0.5]
2022-12-25
FOR(i, 0, 3)
    pay PAYS WEIGHTS[i] * MAX(SPOT() - STRIKES[i], 0)
END
```

The first two lines represent definition rows, not dated statements. See the
runnable [C++ script example](../../dal-cpp/examples/products/script/script.cpp) for
the events-table construction and valuation. Mutable vectors retain values
across events and historical replay, reset between Monte Carlo paths, and are
preallocated from the indexed entries and number of `APPEND` statements.
The runnable [average call example](../../dal-cpp/examples/products/average_option_script/)
uses four dated events to append observed spots to `fixings`, then pays
`MAX(AVERAGE(fixings) - STRIKE, 0)` at the last observation date.
It compares compiled double and AAD Monte Carlo valuation with a
central-difference spot Delta and a reference calculation. The reference
conditions on the first three fixings, applies the Black call formula to the
fourth, then uses 48-point normal Gauss–Hermite quadrature in each of the
remaining three dimensions. The example uses an initial spot of 100, 20%
volatility, a 5% rate, a strike of 100, and four roughly quarterly observations
over one year. MC uses $2^{18}$ Sobol paths and a 0.01 spot bump for finite
differences.

| Method                 | PV       | dPV/dS0  |
|------------------------|----------|----------|
| Conditional GH + Black | 6.923579 | 0.602816 |
| MC double              | 6.922953 | —        |
| MC double + FD         | 6.922953 | 0.602524 |
| MC AAD                 | 6.922953 | 0.602533 |

The finite differences reuse the Sobol sequence. MC values are numerical
estimates; the executable also reports differences from the reference and
elapsed times.

Tree and compiled double/AAD evaluators share their reduction semantics.
Both hard and fuzzy `IF` branches may use `APPEND` and indexed assignments.
A hard `IF` selects one branch per path. Its `APPEND` statements preserve
existing entries and add values in statement order.
When a fuzzy `IF` blends both branches, each starts with the same vectors.
The result has the length of the longer vector. Missing entries on either side
count as zero, and each entry is blended by the fuzzy branch weight. Vector
reductions such as `AVERAGE`, `MIN`, and `MAX` include these padded entries.
LSMC supports vector reads and writes, retaining all script
statements for vector products rather than applying scalar-only liveness
pruning.

### Named Fixing Syntax

`FIX(index)` and `FIX(index, date)` parse to a `NodeFix_` leaf. These are
accepted expressions:

```text
FIX(EQ[AAPL])
FIX(FX[EUR/USD])
FIX(EQ[AAPL]>3M)
FIX(EQ[AAPL]@2026-12-31, 2026-09-11)
```

The first argument must be a complete unquoted index literal. The parser passes
its raw spelling to `Index::Parse` and retains the returned index handle; the
full identity includes FX direction and any EQ delivery suffix. Index grammar
and complete-input validation belong to [index parsing](index_parsing.md).
Unknown names, malformed names, and parsers returning no index fail with script
source context.

The optional second argument must be a contiguous, valid `YYYY-MM-DD` calendar
date. In the last example, `2026-12-31` belongs to the index's delivery identity,
while `2026-09-11` is the fixing date. A schedule placeholder may supply the
date only after preprocessing has expanded it to that literal. `FIX()` is
invalid, as are quoted or runtime index arguments, runtime or arithmetic dates,
timestamps, and extra arguments. `SPOT()` remains the zero-argument model-spot
expression; it does not accept named arguments.

`NodeFix_` retains the raw `IndexLiteral_`, immutable `Index_` handle, optional
`Date_`, and `SourceLocation_`. An omitted fixing date remains unset in this
node. Parsing performs no fixing lookup or model binding.

`FIX` supports parsing, AST inspection, immutable
[historical preparation](#historical-fixing-preparation),
[public C++ valuation](#public-c-settings), and core
[double/tree valuation](#core-doubletree-fixing-valuation) and
[AAD/tree valuation](#core-aadtree-fixing-valuation), both also available in
compiled mode with model-aware preparation. Raw `ScriptProduct_` objects
containing any `FIX` still raise `PreparationRequired`
from `PreProcess`, `Compile`, `PastEvaluate`, `Evaluate`, and `MCSimulation`,
including when the node is in a dead branch. Domain and compiler visitors
require a prepared observation ID and plan to process `NodeFix_`.
Prepared tree and compiled evaluation share hard historical replay, exact
double or fuzzy AAD future semantics, and dependency-aware optimization.

### SPOT() Compatibility and the FIX Boundary

`SPOT()` is the retained zero-argument compatibility form for the model spot
at the event date; `FIX(index[, date])` is the named-observation form,
expressing both historical and future fixings. `SPOT` takes no
arguments — within script text, an observation's named identity is spelled
only as the unquoted literal inside `FIX`; the product `defaultIndex_`
supplies a default-bound `SPOT()` identity outside script text — and `FIX()`
is invalid. The forms differ in where an observation takes its identity and
what each fixing-date relation requires. For `SPOT()`, the fixing date is
always the event date:

| Form                   | Identity                 | `F < D`                                    | `F = D`                                                     | `F > D`                                    |
|------------------------|--------------------------|--------------------------------------------|-------------------------------------------------------------|--------------------------------------------|
| `FIX(index[, date])`   | Unquoted literal         | Midnight history; `MissingFixing` on a gap | Model, or history under `REQUIREHISTORICAL`                 | Model-supported output bound by index name |
| Unbound `SPOT()`       | Model spot at event date | `UnboundHistoricalSpot`                    | Model, or `UnboundHistoricalSpot` under `REQUIREHISTORICAL` | Legacy model path; no binding              |
| Default-bound `SPOT()` | Product `defaultIndex_`  | History shared with matching `FIX`         | As for `FIX`, shared with matching `FIX`                    | Model; same script index as `FIX`          |

The compatibility rules are:

- New scripts name observations with `FIX`. Existing future-only `SPOT()`
  scripts need no change and keep their entry points, defaults, and
  tree/compiled and AAD paths.
- A product `defaultIndex_` only names `SPOT()`; it does not change `FIX`
  literals, bind a model, or supply market data.
- Mixing a future-only unbound `SPOT()` with `FIX` fails
  with `MissingDefaultIndex`; these checks include dead branches.
- Missing required history is always an error, never a model or placeholder
  value, whichever form the observation uses.
- An omitted `FIX` date resolves to the event date during preparation;
  `F > E` fails with `LookAheadObservation`, including in a dead branch.

The table compares how the three observation forms resolve each date
relation; the preparation-level date rules themselves, including the
exact-midnight requirement, are stated under
[Dates and Structural Validation](#dates-and-structural-validation).
Valuation-level detail lives under
[The Script Model Index and Legacy SPOT](#the-script-model-index-and-legacy-spot).

### Comparators and Smoothing Hints

`ParseCondElem` lowers every comparison to a subtraction wrapped in the
appropriate condition node (`NodeEqual_`, `NodeSup_`, `NodeSupEqual_`), with
`!=`, `<`, `<=` rewritten in terms of `=`, `>`, `>=`. An optional `;eps` or
`:eps` suffix on a comparison sets the node's `eps_` field, which the fuzzy
evaluator consumes as the smoothing width for that condition (see
[Fuzzy Evaluator](#fuzzy-evaluator)); the literal must be a finite positive
width (`InvalidSmoothing`), since a zero width divides by zero at the
transition kink. The same suffix also feeds the
`EXERCISE` decision width: a conditioned statement's decision degree uses the
**first** comparison of its condition — falling back to `simulation.smooth_`
when that comparison carries no suffix — while every comparison keeps its own
width for the condition degree itself.

### Boolean Operator Semantics

`AND` and `OR` are **eager**: both operands are always evaluated, in all
evaluators - the exact tree-walk (`Evaluator_`), the fuzzy tree-walk
(`FuzzyEvaluator_`, whose probability combinators $a \cdot b$ and
$a + b - a \cdot b$ are inherently two-sided), and the compiled stream (which
emits both operand sub-streams before the combinator opcode). Scripts must not
rely on short-circuit evaluation. Conditions in this grammar are pure (no
side effects); eager evaluation may produce IEEE NaN or infinities in a
discarded operand, but each script comparison still resolves to a boolean that
`AND`/`OR` combines normally. The eager contract exists so that all three
evaluators share one semantics.

### Day-Count Functions

`DCF(basis, start, end)` is folded to a literal at parse time: the parser
extracts the basis code and the two date strings, constructs a `DayBasis_`, and
emits a `NodeConst_` carrying the computed year fraction. This means a
`DCF(...)` call cannot contain a nested expression — its arguments must be
literal tokens.

## Events and Schedules

A script product is a sequence of dated events. Parsing `ScriptProduct_`
(`dal-cpp/dal/script/event.hpp`) retains every event in `Events()` and
`EventDates()` without reading the global evaluation date. `ParsedEventDates()`
retains the complete date list after partitioning too.

`PartitionEvents(D)` separates **past** events (dates before `D`) from
**future** events (dates on or after `D`). Both halves share the same AST
representation (`Event_ = Vector_<Statement_>`). Partitioning is a one-time
operation; appending events afterwards or partitioning again fails. For legacy
scripts, `PreProcess` captures the global date if the product has not already
been partitioned. It uses that same date for its timeline and rejects a second
preprocessing call. `PrepareScript` resolves an explicit valuation date or
captures the global date once before parsing a fresh product.

### From Events to a Timeline

For legacy scripts, `PreProcess` builds the simulation timeline from the future
event dates: each is converted to a year fraction from the evaluation date and paired
with an `AAD::SampleDef_` that requests the numeraire, a forward maturity at the
event time, and a discount factor at the event time. The model consumes this
`defLine_` to allocate the per-event scenario structure that evaluators read
when they walk the AST. Model-aware FIX preparation instead builds the
[union of event and observation dates](#retained-observations-and-payment-dates).

### Schedule Expansion

Schedule expansion itself lives in the preprocessor
([Preprocessing Pipeline](#preprocessing-pipeline)): the `ExpandSchedulePlaceholders`
virtual replaces `PeriodBegin` / `PeriodEnd` placeholders for each period of a
recurring schedule, producing one dated event description per period. The parser
and event layer see only the expanded, dated descriptions — they know nothing
about schedules.

### Payment lag

`PAYS` determines the amount on the event date. Omit `ON` to pay that day,
or specify a settlement date or a lag. Each line below is a separate example.

```text
pay PAYS amount ON 2023-08-01
pay PAYS amount ON T+2BD
pay PAYS amount ON 5D BIZRULE: ModifiedFollowing
pay PAYS amount ON PeriodEnd + 2BD CALENDAR: CN.SSE
```

`T` is the date of this event, even when valuing it later. A lag counts
from the day after its anchor. Use a nonnegative integer followed by `BD`
for business days or `D` (also `CD`) for calendar days. `T+2` and `2BD`
both mean `T+2BD`. For a Friday event with the default Monday–Friday
calendar, `T+2BD` pays on Tuesday and `T+2D` pays on Sunday.

A literal `YYYY-MM-DD` or an expanded `PeriodBegin` or `PeriodEnd` can
also anchor a lag. Include the unit after these anchors. For example, on
a `FIXING: BEGIN` schedule, `T+2BD` counts from the period start and
`PeriodEnd + 2BD` counts from the period end.

The `ON` clause accepts two optional fields in either order, once each.
Payment settings are independent of the schedule's adjustment settings.

- `CALENDAR:` selects one [holiday center](dates.md#holiday-centers-and-business-days)
  such as `CN.SSE`, `CN.IB` or `TARGET`. Its holidays and working weekends
  apply to business-day counting and rolling.
- `BIZRULE:` adjusts the result **after** adding the lag. Choices are
  `Unadjusted` (default), `Following`, `ModifiedFollowing` and `Preceding`.
  A zero lag leaves the anchor unchanged unless a roll is requested.

The parser resolves each payment date once after macro and schedule
expansion. The lag must be literal at that point. A final date before
the event fails validation. The [discounting and settlement rules](#retained-observations-and-payment-dates)
are the same as for a fixed payment date.

### Variable Indexing and the Payoff Slot

After parsing, `IndexVariables` runs a `VarIndexer_` pass to assign every named
scalar variable and mutable vector a stable integer slot. The pass also
reserves vector capacity from indexed writes and `APPEND` statements. The product
also records the slot of the variable named in its `payoff_` field
(`payoffIdx_`, defaulting to the last variable); simulation harvests that slot
as the path value. `ContractVariableCount()` counts the original scalar
slots. Weighted and Jacobian risk expose only these outputs. A prepared
product can have extra private slots for outstanding payments.

## Public C++ Settings

Include `dal-public/src/script.hpp` for product construction and description,
and `dal-public/src/value.hpp` for valuation and explanation. The public
`Dal::ScriptProductSettings_`, `Dal::ScriptValuationSettings_`, and
`Dal::MonteCarloSettings_` names expose the core types defined in
`dal-cpp/dal/script/settings.hpp` under `Dal::Script`. `TodayFixingPolicy_`
and `MarketFixingSnapshot_` belong to `Dal`.

The supported call shapes are:

| Entry                        | Arguments and defaults                                                                                |
|------------------------------|-------------------------------------------------------------------------------------------------------|
| `NewScriptProduct`           | `name, dates, events` or `name, dates, events, contract`                                              |
| Legacy `ValueByMonteCarlo`   | `product, modelData, numPath, rsg="sobol", useBb=false, enableAad=false, smooth=0.01, compiled=true`  |
| Settings `ValueByMonteCarlo` | `product, modelData, numPath, valuation, simulation=MonteCarloSettings_()`                            |
| `DescribeScriptProduct`      | `product`                                                                                             |
| `ExplainScriptValuation`     | `product, modelData, valuation=ScriptValuationSettings_()`                                            |
| `ExplainScriptSimulation`    | `product, modelData, numPath, valuation=ScriptValuationSettings_(), simulation=MonteCarloSettings_()` |

The product settings overload requires its fourth argument. Three-argument
valuation selects the legacy overload, which maps its optional arguments to
settings and forwards through the same preparation as the settings overload.
All original valid three-to-eight-argument calls retain their interpretation.
Use an explicitly typed `ScriptValuationSettings_` for the fourth argument;
`ValueByMonteCarlo(product, model, numPath, {})` is ambiguous.

### Fields and Defaults

| Settings type              | Field                        | Default                             | Contract                                                                                                                           |
|----------------------------|------------------------------|-------------------------------------|------------------------------------------------------------------------------------------------------------------------------------|
| `ScriptProductSettings_`   | `defaultIndex_`              | Empty string                        | Gives legacy `SPOT()` its index identity; a nonempty value must parse completely.                                                  |
| `ScriptProductSettings_`   | `regressionFeatures_`        | Empty vector                        | Up to three distinct model-supported EQ/FX/IR indices or scalar `VAR[name]` states for `EXERCISE`.                                 |
| `ScriptValuationSettings_` | `todayFixingPolicy_`         | `TodayFixingPolicy_::Value_::MODEL` | The other valid value is `TodayFixingPolicy_::Value_::REQUIREHISTORICAL`.                                                          |
| `ScriptValuationSettings_` | `evaluationDate_`            | `std::nullopt`                      | Capture the global date once if omitted; an explicit `Date_` must be valid.                                                        |
| `ScriptValuationSettings_` | `fixings_`                   | Null handle                         | Capture required global history for this call; a non-null snapshot is authoritative, even when empty.                              |
| `MonteCarloSettings_`      | `rsg_`                       | `"sobol"`                           | `sobol`, `mrg32`, or `irn`, using DAL's case-insensitive comparison.                                                               |
| `MonteCarloSettings_`      | `useBb_`                     | `false`                             | Enable Brownian bridge; a zero-dimensional model constructs neither RNG nor bridge.                                                |
| `MonteCarloSettings_`      | `enableAad_`                 | `false`                             | Enable parameter risks, hard historical replay, and fuzzy future evaluation.                                                       |
| `MonteCarloSettings_`      | `aadEngine_`                 | `DefaultAadEngine()`                | Capture the [current AAD engine](aad/engines.md#selecting-an-engine) when constructing the settings.                               |
| `MonteCarloSettings_`      | `adaptiveJit_`               | `false`                             | Defer compilation of small uncached forward or first-order path requests.                                                          |
| `MonteCarloSettings_`      | `jitCheckpoint_`             | `false`                             | Recompute blocks in eligible first-order loops. See [JIT path selection](aad/engines.md#script-path-selection).                    |
| `MonteCarloSettings_`      | `fullHessian_`               | `false`                             | Return cross derivatives as well as diagonal risks. Requires a nonempty `secondOrderInputs_` selection.                            |
| `MonteCarloSettings_`      | `smooth_`                    | `0.01`                              | Finite and strictly positive, including when AAD is disabled or the product is expired.                                            |
| `MonteCarloSettings_`      | `autoSmoothing_`             | `false`                             | [Classify future AAD IF conditions](#automatic-smoothing) during preparation.                                                      |
| `MonteCarloSettings_`      | `compiled_`                  | `true`                              | Unset also selects compiled execution; explicit `false` selects tree execution.                                                    |
| `MonteCarloSettings_`      | `normalPrecision_`           | `"Default"`                         | Exact `Default`, `Fast`, or `Precise`; [inverse-normal policy](monte-carlo/sampling.md#monte-carlo-normal-precision).              |
| `MonteCarloSettings_`      | `lsmcBasisDegree_`           | `3`                                 | Integer 1..8: polynomial degree of the LSMC regression basis for `EXERCISE` valuation.                                             |
| `MonteCarloSettings_`      | `lsmcTrainingPaths_`         | `std::nullopt`                      | Positive `int`: training paths for `EXERCISE`; unset uses the pricing count. Ignored for products without `EXERCISE`.              |
| `MonteCarloSettings_`      | `lsmcValidationPaths_`       | `std::nullopt`                      | Positive `int`: held-out paths for degree selection; unset retains the fixed-degree fast path.                                     |
| `MonteCarloSettings_`      | `lsmcRqmcReplicates_`        | `std::nullopt`                      | Integer at least 2: opt-in independent digitally shifted pricing replicates for one frozen LSMC policy.                            |
| `MonteCarloSettings_`      | `lsmcTrainingSeed_`          | `std::nullopt`                      | Nonnegative `int` seed; effective default 0 in RQMC mode.                                                                          |
| `MonteCarloSettings_`      | `lsmcPricingSeed_`           | `std::nullopt`                      | Nonnegative `int` seed; effective default 0 in RQMC mode.                                                                          |
| `MonteCarloSettings_`      | `lsmcPolicyRiskMode_`        | `"Frozen"`                          | `Frozen` or `RetrainedBump`; retraining mode requires AAD.                                                                         |
| `MonteCarloSettings_`      | `lsmcPolicyBumpRelative_`    | `0.001`                             | Finite relative bump in `(0, 0.1]` for retrained-policy risk.                                                                      |
| `MonteCarloSettings_`      | `lsmcCheckpointBlockEvents_` | `std::nullopt`                      | Positive event-block size for opt-in training checkpoints; requires a memory budget.                                               |
| `MonteCarloSettings_`      | `lsmcTrainingMemoryMb_`      | `std::nullopt`                      | Positive MiB budget admitted with checkpoint training; see [training checkpoints](monte-carlo/lsm.md#opt-in-training-checkpoints). |
| `MonteCarloSettings_`      | `usePassiveConstants_`       | `false`                             | Share passive constant tape leaves for prepared compiled scalar AAD with three-factor GSR.                                         |

The valuation settings initialize the policy to `MODEL`; assigning a separately
default-constructed, unset `TodayFixingPolicy_` is invalid. There is no
use-history-if-available policy. The product default supplies identity only;
it neither binds a model nor changes model spot/volatility inputs. Explicit
`FIX(index)` obtains its identity from the script and needs no product default.

For physical stream contracts, `valuation.amcExerciseHistoryThrough_` records
the election cutoff and `valuation.amcExercisedStream_` names the elected stream.
They default to an unset date and an empty name. For selected second-order risks,
`simulation.secondOrderInputs_` names the inputs and defaults to an empty vector.
The optional `lsmcSecondOrderRecordingCapacityBudgetBytes_` bounds recording
capacity per worker for frozen-policy second-order replay.

`NewScriptProduct` checks equal date/event lengths and copies the input table
and contract settings. It performs no parsing or market access. Full script
and index validation occurs in description or preparation; pricing additionally
requires dated events and a syntactic `PAYS` or `EXERCISE`. Product and model handles must
be non-null and `numPath` must be a positive `int`. Model data can be BS,
correlated BS, single- or multi-factor GSR, GSR-SLV, hybrid, or
[market-grid local volatility](../models/local-volatility.md#owning-market-model-in-core-c).
The market-grid model supports passive pricing. C++ cannot detect fractional
values already converted to `int` before entry, and these typed settings have
no string-key dictionary interface.

Errors retain a stable identifier, the offending field/value and its constraint,
with the throwing function in DAL exception context. Examples include
`InvalidPathCount` (`numPath`), `InvalidSetting` with `InvalidSmoothing`
(`simulation.smooth_`) or `InvalidLsmcBasisDegree`
(`simulation.lsmcBasisDegree_`), `InvalidTodayFixingPolicy`
(`valuation.todayFixingPolicy_`), `InvalidIndex`, and `MultipleModelIndices`.
Observation failures additionally identify original/canonical index names,
exact fixing timestamp, event, source row and expanded position, statement,
and node. `MissingFixing` reports the selected source and the exact-history
requirement. Exceptions are not converted to a successful zero price.

### Copies, Dates, and Concurrency

Valuation and simulation settings are copied at entry. An explicit
`evaluationDate_` causes zero global evaluation-date reads or writes; otherwise
the entry captures the global date once and carries it through preparation and
simulation. Neither path changes the caller's settings or global date.
`ValueByMonteCarlo` and `ExplainScriptValuation` still hold the native
valuation/mutation barrier, so these public calls serialize within a process
even with explicit dates. See [runtime ownership](../architecture.md#evaluation-date-synchronization).

Snapshot construction copies the input map; `Handle_<MarketFixingSnapshot_>`
shares const data. A null handle selects `GlobalSnapshot`. A handle to
`new MarketFixingSnapshot_()` selects an empty `ExplicitSnapshot`: required
history fails rather than falling back to the global store. No historical
requests means no global history capture. Global sequences are copied
sequentially, without an atomic cross-sequence market snapshot; callers must
exclude concurrent fixing writes during capture. Callers must also prevent
concurrent mutation of input tables, settings, handles, or model data while
an operation reads them. Entry copies do not make unsynchronized writes safe.

Each valuation creates fresh preparation. Its worker reads use only the sealed
plan and scenario. Historical AAD state can be replayed by a
[compiled path kernel](aad/engines.md#script-path-selection) or rebuilt
on each worker's tape.
The returned map contains the mean `PV` and, with AAD, first derivatives
under `d_<name>` for model parameters and script constants. A nonempty
`secondOrderInputs_` also enables AAD and adds a normalized `d2_<name>`
for each selected diagonal second derivative. Set `fullHessian_ = true`
to include [cross derivatives](aad/monte-carlo-second-order.md) between the selected inputs.

The example in [`dal-cpp/examples/products/script_settings/`](../../dal-cpp/examples/products/script_settings/)
uses an explicit date and snapshot, historical `SCALE * FIX(EQ[DAL196_TEST])`,
and compiled AAD. With history 80, SCALE 2 and zero rates, it checks `PV=160`
and `d_SCALE=80`, then prints product and prepared-valuation diagnostics. The
[signature consumer](../../dal-public/test-consumer/script.cpp) exercises old
three-to-eight-argument calls and typed settings.

## Historical Fixing Preparation

`PrepareScript(data, settings = {}, snapshot = {})` in
`dal-cpp/dal/script/preparation.hpp` accepts `ScriptProductData_`, core
`ScriptValuationSettings_`, and an optional `Handle_<MarketFixingSnapshot_>`.
All script preparation types are in `Dal::Script`; `TodayFixingPolicy_` and
the snapshot type are in `Dal`. Each call resolves `settings.evaluationDate_`
(capturing the global date once only when omitted), reparses the original
product data, collects observations before any
condition folding, and returns a `PreparedScript_`. The result exposes const
access to its product, date, settings, and `ObservationPlan_`.

The optional core snapshot tail argument and `settings.fixings_` are normalized
to one source. A non-null tail fills an omitted setting; if both are non-null
they must refer to the same object. Different handles raise `InvalidSetting`.
The optional model-aware core contract tail uses the product's stored settings
when its default is empty. Nonempty defaults on both inputs must parse to the
same canonical identity; the stored product spelling is preserved.

### Dates and Structural Validation

Let `D` be the captured evaluation date, `E` the expanded event date, and `F`
the fixing date. An omitted FIX date resolves to `E` during preparation;
the AST's optional date remains unchanged. Every fixing key uses exact midnight
`DateTime_(F, 0.0)`: a quote at another time on the same date cannot satisfy it.

- `F < D` requires history.
- `F = D` is a model request under the default `MODEL` policy. Setting
  `settings.todayFixingPolicy_` to
  `TodayFixingPolicy_::Value_::REQUIREHISTORICAL` requires history instead.
- `F > D` remains a model request, regardless of snapshot contents.
- `F > E` raises `LookAheadObservation`, including in a dead branch or a
  wholly expired product.

These are the `FIX` date rules; the per-form differences for unbound and
default-bound `SPOT()` on the same relations are tabulated under
[SPOT() Compatibility and the FIX Boundary](#spot-compatibility-and-the-fix-boundary).

A model request has no historical value slot. The overload without a model
leaves it unresolved; model-aware preparation binds it to a scenario output.
Missing required history raises an error without model fallback.
Historical requests accept the built-in `Index::Equity_`, `Index::Fx_`,
`Index::Libor_` and `Index::TermRate_` implementations. EQ delivery identities
remain distinct.
IR discount-factor and swap indices, composites, third-party indices, and
subclasses are not admitted as historical adapters.

Preparation requires at least one dated event and a syntactic `PAYS` or
`EXERCISE` statement.
Empty, definitions-only, and assignment-only products raise
`InvalidScriptStructure`.

Preparation collects observations from all branches, including constant-false
branches and the right-hand sides of past `PAYS` statements. If any event or
payment falls on or after `D`, preparation resolves all required historical
fixings before branch pruning. A [delayed payment](#retained-observations-and-payment-dates)
from a past event keeps the product live through its payment date.
When all event and payment dates precede `D`, preparation still validates
the script and its observations but skips historical I/O and leaves
`KnownValues()` empty.

### Identity, Snapshot Reads, and Virtual Fixings

`ObservationPlan_::Requests()` deduplicates FIX uses by index key and exact
timestamp, using DAL's case-insensitive name comparison. The key is
`Index_::Name()` except for historical [term rates](../yield-curves/term-projection-keys.md#run-the-same-payment-through-script-engine),
which use `TermIndex_::FixingKey()` across accrual periods. Different
dates, EQ delivery identities, and the two FX directions remain distinct
logical requests. Each request retains every source use and its
event/statement/node identifiers; `historyValueId_` identifies its resolved
entry in `KnownValues()` when history was read.

Without an explicit snapshot, `SnapshotGlobalFixings` receives only historical
requests. It copies each required global `History(name)` sequence at most once
per preparation, even when several dates or logical requests depend on that
sequence. FX dependencies include both direct and reverse sequence names. No
historical requests means no snapshot construction or history-source access.
These sequential sequence captures do not provide an atomic joint market snapshot.
Concurrent fixing writes during capture are unsupported and must be excluded
by the caller.

An explicit snapshot is authoritative, including when empty: preparation never
fills gaps from global history. `SnapshotFixingEnvironment` projects only the
required names and exact timestamps from the snapshot's raw `Values()` into
`Fixings_` records in a dedicated, non-null `FixingsAccess_` environment. Extra
records, including future timestamps, do not become observation values. The
bridge does not turn a reciprocal lookup from `snapshot.Find()` into a
synthetic direct FX quote.

Each unique historical request calls the retained index's virtual `Fixing`
exactly once against that environment. `Fx_::Fixing` keeps direct-first lookup
and reverse fallback: a reverse quote of `0.8` supplies a direct value of
`1.25`. Direct and reverse quotes must be positive and, when both are supplied
at a timestamp, their product must differ from one by at most `1e-10`.
Snapshot quotes and final values must be finite; ordinary EQ fixings may be
zero or negative. FX may perform two in-memory lookups inside its one virtual
call; this is separate from the count of global sequence reads.

Lookup errors report `MissingFixing`; invalid final values report
`InvalidFixing`, and failure while capturing a global snapshot reports
`InvalidFixingSnapshot`. Historical resolution failures include the canonical
request, fixing timestamp, and source use. Preparation publishes no partial
product or plan on failure and submits no workers.

The finished plan owns passive `double` values and retains no fixing
environment. Repeating preparation captures current global history in a new
plan without changing an earlier plan. Supplying the same explicit snapshot
can deliberately preserve the earlier market. Historical values themselves
carry no fixing risk. Model-aware preparation also replays past events into
double state; AAD simulation separately rebuilds parameter-dependent state on
each worker recording, as described under [historical AAD state](#historical-state-and-recording-lifetime).

### Preparation Without a Model

`PrepareScript(data, settings, snapshot)` only prepares history. Its nonexpired
result raises `UnsupportedExecutionMode` on simulation, even if every FIX
already has a historical value. Use model-aware preparation for valuation:
future payments still require model numeraires. A structurally valid wholly
expired result supports the [zero-value path](#expired-and-today-only-products).

## Core Double/Tree Fixing Valuation

The core overload in `dal-cpp/dal/script/simulation.hpp` is
`MCSimulation<double>(data, modelData, nPaths, settings, simulation, snapshot, contract)`.
It accepts `ScriptProductData_`, a `Handle_<ModelData_>`, and a positive path
count. The required `settings` argument is `ScriptValuationSettings_`;
the remaining simulation, snapshot, and contract arguments are optional.
`MonteCarloSettings_` defaults to Sobol, no Brownian
bridge, no AAD, smoothing width `0.01`, and `compiled_=true`.
Set `simulation.compiled_ = false` to use tree-walk exact-double execution.
`SimResults_::aggregated_` is the sum of path payoffs; divide by `nPaths` for PV.

This entry creates the model and calls
`PrepareScript(data, modelPointer, settings, simulation, snapshot, contract)`.
The model-aware preparation overload requires both settings arguments and a
non-null `AAD::Model_<double>*`. It validates all observation requests and
model capabilities, builds the sample plan, and calls model `Allocate`/`Init`
before resolving any history. History and past script state are ready before
workers start. Low-level callers must retain the returned `PreparedScript_`
while using that initialized model: the model may reference its sample
definitions. Moving the prepared object preserves that storage.

### The Script Model Index and Legacy SPOT

Black-Scholes is a single-asset model. A model-sourced `FIX`,
including today under `MODEL`, is managed purely by its index name: the
script's single model-observed ordinary EQ supplies the identity, so
`pay PAYS FIX(EQ[AAPL])` binds the model's spot output to `EQ[AAPL]` with no
settings of any kind. The named index declares which equity the caller's
model inputs describe; the library cannot verify that the caller supplied the
intended equity's market data.

Each model-sourced request retains its canonical index and a separate sample
output slot. Correlated BS and hybrid models accept several configured
future ordinary EQ indices. BS still accepts only one distinct
future EQ index (`MultipleModelIndices`). GSR and a Hybrid GSR rate component
support compatible future IR requests. An unsupported model-observed index
fails before history access or worker submission. A [Hybrid FX basket](../models/hybrid-model.md#fx-and-foreign-equities)
supports its configured future FX direction. Composite and EQ delivery
(`>` or `@`) outputs are unsupported. Historical EQ, FX, Libor and term-rate
observations need no model index. Several historical equities, delivery
identities and FX directions can coexist with one future ordinary EQ.
Historical inverse-FX lookup does not supply a reciprocal model projection.

Zero-argument `SPOT()` retains the existing future-only legacy tree, compiled,
and AAD paths and defaults. In model-aware preparation,
`ScriptProductSettings_::defaultIndex_` gives SPOT an explicit named identity
at its event date. Matching SPOT and FIX uses share one request and the same
history value or model cell. A default index names SPOT; it does not change
`FIX` literals or supply market data. Without a default, historical
SPOT raises `UnboundHistoricalSpot`; mixing future-only SPOT with FIX raises
`MissingDefaultIndex`. These checks include dead
branches. SPOT takes no arguments, and `FIX()` is invalid.
For a multi-asset model, unbound `SPOT()` always raises `MissingDefaultIndex`;
the default identifies the intended asset. Multi-asset LSM exercise selects
either this single default or an explicit `regressionFeatures_` list of up to
three supported EQ/IR model outputs and scalar `VAR[...]` script variables.
Rate-only scalar exercise requires an explicit list. Physical stream exercise
derives its features from the GSR state and the coupon schedule and requires an empty list.
See [LSM basis selection](monte-carlo/lsm.md#basis-and-regression-choice).
The selected values feed training, frozen hard pricing, and fuzzy AAD replay.

### Retained Observations and Payment Dates

Model-aware preparation sorts and deduplicates all event dates on or after
`D` together with all model-sourced fixing dates. Historical fixings add no
simulation points. Sample times remain `(date - D) / DAYS_PER_YEAR`.
`ObservationPlan_` records a `historyValueId_` or a model
`(sampleId_, outputId_)` for each request, plus a separate `EventToSample()`
mapping for payments. Sample definitions request only the needed index outputs
and event numeraires; the adapters support samples with no forward arrays.

Tree and compiled evaluators read those addresses without parsing names or
accessing an index, environment, or fixing store on a path. The entire scenario
remains available until that path finishes evaluation. A FIX observed on a day
with no event is therefore retained for every later use: if its value is 120
and payment-day spot is 999, later references still read 120. Two reads of the
same request use the same cell. Generating a full path first does not relax
`F <= E`; collection checks lookahead in all branches before valuation.

`PAYS` divides its right-hand side by the numeraire at the payment event, not
at the fixing sample. A known fixing of 80 paid at time `T` under a constant
rate `r` contributes `80 * exp(-r*T)`. Even with no future FIX, future events
retain their timeline and numeraire requests.

When a [payment date or lag](#payment-lag) delays settlement, preparation requests
the discount factor `P(t_event, t_payment)` as an extra maturity in the paying
event's `SampleDef_::discountMats_`, the model fills `Sample_::discounts_`
(BS and correlated BS from their flat rate, GSR and hybrid rate components
from their bond machinery), and every evaluator — tree, compiled, fuzzy, and
the LSMC recording rows — multiplies the payment by that slot before the
numeraire division, so `E[amount * P(t,T)/N(t)] = E[amount/N(T)]`. The value
depends only on the payment date: an amount paid on `T` is worth the same
whichever event carries it. Same-date payments and settled history read like a
plain `PAYS`; a payment date before its event fails with `InvalidPaymentDate`.

For an event before the evaluation date `D`, a payment due on or after `D`
remains live. Historical replay captures the amount in its original branch
before later assignments can change its inputs. Each such event has a
settlement row at time zero with the original event ID. The rows run in
source order before today's statements. They share a single sample and
reuse a discount slot for each distinct future maturity. Cash due today
enters at face value. A payment due before `D` contributes nothing.

For example, `pay PAYS FIX(EQ[A]) ON 2023-03-31` dated February 28 uses
the February 28 fixing when valued on March 15. The amount still has
discount risk through March 31 and no exposure to a fresh spot forecast.
Historical replay preserves derivatives with respect to script constants.
Models without discount-factor support fail
preparation with `UnsupportedDelayedPayment` (GSR-SLV rate components and
legacy unprepared products). A payment lag does not convert currencies.

Model-aware exact and fuzzy preparation retain future branches in the AST and
compiled streams, skipping domain analysis and constant-condition pruning.
Dependency-aware constant arithmetic can still be folded during compilation.
Past events replay once into the initial double variable state. Settled `PAYS`
evaluates and consumes its right-hand side without adding settled cash to
payoff; historical assignments still affect future events. Each path starts
from that initial state. Statements on the same date
keep input/expansion order, and that day's model values are available when its
events execute.

### Expired and Today-Only Products

If all events and their payment dates precede `D`, preparation still validates structure, names,
lookahead, and ordinary settings. Simulation validates path count, RNG name,
and model construction, then returns zero value and zero labelled risks. It
does no history capture, past replay, model `Allocate`/`GeneratePath`, or worker
submission, and needs no unused model-output capability. Empty tables,
definitions-only tables, and products without a syntactic `PAYS` or `EXERCISE` are errors,
not expired products. Unbound historical SPOT remains an error.

Today-only products have a valid `t=0` sample. When model dimension is zero,
`CreateRNG` validates the method name and returns without constructing an RNG
or Brownian bridge; paths use no random draws. Sobol, MRG32, and IRN names
remain valid with either bridge setting. Today's FIX still follows the chosen
`MODEL` or `REQUIREHISTORICAL` policy.

Deterministic model inputs and initialization must be finite and within the
adapter's domain before history is read. Non-finite generated spots,
observations, or payoffs and nonpositive/non-finite numeraires cause path
errors. The task group drains all accepted tasks before returning a worker
failure; preparation does not claim to predict every random numerical failure.

### Unsupported Execution and Public Surfaces

Model-aware preparation supports named double exact and AAD fuzzy valuation
in tree and compiled modes, including all-historical FIX with future payments
and default-bound SPOT. Compiled execution is the default, including when `simulation.compiled_` is unset.
Set `simulation.compiled_ = false` before preparation to select tree execution. The
simulation type, compiled selection, and AAD smoothing must match preparation.
History-only preparation remains nonexecutable for nonexpired products. Legacy
AAD through a raw `ScriptProduct_` rejects nonexpired products containing any
past events, even when they use no FIX; use the
model-aware prepared path for historical AAD replay. The expired zero-risk
return does not imply support for an otherwise rejected execution mode. Raw
unprepared FIX continues to raise `PreparationRequired`.

The [public C++ settings overload](#public-c-settings) exposes this preparation
for tree/compiled price and AAD valuation. Product archive v3 persists the
default index and selected regression features, and [Describe and Explain](#product-archive-and-diagnostics)
provide separate contract and valuation JSON.

Python exposes the same preparation through
`MonteCarlo_ValueWithSettings(product, modelData, num_path, *, valuation=None, simulation=None)`
and the three native settings types. `Product_New(events_dates, events, *, settings=None)`
accepts a product default; valuation settings supply an explicit date, today's
policy, and an immutable fixing snapshot.
Legacy product calls and three-to-eight-argument `MonteCarlo_Value` remain
available. Both Value entries validate integer paths and use fresh preparation.
The [Python settings reference](../../dal-python/README.md#script-settings-and-copies)
covers exact policy strings, property copies, conversion errors and GIL ownership.

Python `Product_Describe` and `ScriptValuation_Explain` return dictionaries;
their low-level bindings return the unchanged C++ JSON strings. Describe is
pure contract inspection; Explain always uses independent default exact/compiled
price preparation, even after compiled/AAD valuation. Neither diagnostic is a
Python product archive. `ScriptSimulation_Explain` runs the full double
valuation on exercise products (plain products skip it) and returns the
`dal.script-simulation/1` dictionary described
[below](#simulation-diagnostic-full-valuation-with-exercise-statistics). The complete
[Python FIX example](../../dal-python/examples/012.fix_settings.py) checks a
historical SCALE payment plus a retained future observation, with an explicit
date/snapshot, compiled AAD, `PV=260` and `d_SCALE=80`; the
[early-exercise example](../../dal-python/examples/013.exercise_bermudan.py)
prices the Bermudan and weekly-exercise puts.

Excel exposes the same preparation through `MONTECARLO.VALUEWITHSETTINGS`
and immutable product, valuation, and simulation settings handles. Two-column
settings ranges supply a default for legacy SPOT, an explicit date,
today policy, snapshot, and compiled/AAD options.
Omitted handles use defaults; an explicit empty snapshot never falls back to
global history. `PRODUCT.DESCRIBE` and `SCRIPTVALUATION.EXPLAIN` project the
native schemas as headerless JSON text columns, concatenated without separators.
Each Value/Explain call prepares afresh; the functions are nonvolatile, so global
state changes require explicit recalculation. `SCRIPTSIMULATION.EXPLAIN` returns
the `dal.script-simulation/1` chunks the same way. The seven-input `MONTECARLO.VALUE`
retains default valuation settings and has no compiled argument. See the
[Excel FIX guide](../excel/script-settings.md) for exact worksheet inputs,
date/time rules, and the executable workbook.

## Early-Exercise Valuation (LSMC)

`EXERCISE` products use the separate LSMC training, backward regression, and
pricing driver. See [Least-Squares Monte Carlo](monte-carlo/lsm.md) for path
partitioning, basis, regression, visitor pruning, diagnostics, and examples.

## Core AAD/Tree Fixing Valuation

`MCSimulation<AAD::Number_>(data, modelData, nPaths, settings, simulation, snapshot, contract)`
uses the same model-aware observation plan, date policies, named model outputs,
and payment numeraires as the double entry. The data overload enables AAD
automatically; `simulation.smooth_` selects the default future-condition width
and `simulation.compiled_` selects tree or compiled execution. Each call
prepares a fresh product and historical plan from the supplied inputs.
Historical fixing values remain passive, while model observations and script
constant variables participate in differentiation.

To simulate a retained `PreparedScript_`, prepare it with a double model and
`simulation.enableAad_ = true`, then call
`MCSimulation<AAD::Number_>(prepared, modelData, nPaths, rsg, useBb, compiled, maxNestedIfs, eps)`.
For a nonexpired product, the requested type and effective `compiled` flag
must match preparation, and `eps` must equal its `smooth_`; a mismatch raises
`UnsupportedExecutionMode`. In the AAD simulation driver the diagnostic is
`UnsupportedExecutionMode: AAD mode, smoothing, or compiled/tree mode differs from preparation`.
The outer prepared overload checks the scalar type first and reports
`UnsupportedExecutionMode: evaluation mode differs from preparation` for that
mismatch. An omitted or unset `compiled` argument resolves to compiled execution; it does not inherit
the prepared selection. The prepared product supplies the required IF
nesting depth. Retaining it retains its captured date, script parameters, and
sealed history; prepare again when those inputs change. Each simulation still
constructs fresh active models and historical seeds.

A fuzzy-double reference uses the low-level evaluators on a product prepared
with `enableAad_ = true`: `BuildFuzzyEvaluator<double>` plus `Evaluate`, or
`BuildEvalState<double>` plus `Compile(true).Evaluate` when compiled preparation
was selected. Use the prepared smoothing width in either case. This does not
make `MCSimulation<double>` a fuzzy pricing entry; it rejects AAD-enabled settings.

### Early-Exercise AAD

The early-exercise AAD estimator, including frozen-policy and retrained-policy
sensitivities, is documented in [LSM AAD](aad/lsmc-policy-risk.md#early-exercise-aad).

### LSMC Policy Sensitivity Validation

See [LSM validation](aad/lsmc-policy-risk.md#lsmc-policy-sensitivity-validation).

### Historical State and Recording Lifetime

Preparation resolves historical I/O before any worker starts and retains only
passive values and the historical program. Its double replay provides the
initial value state, but converting that state to active numbers would lose
the dependence of `x = SCALE * FIX(index, date)` on `SCALE`.

Each ordinary AAD worker therefore activates its tape and constructs its own
model, constant variables, evaluator, and registered zero input. After rewind,
input registration, and `NewRecording`, it initializes the model and replays
past events with `PastEvaluator_<AAD::Number_>` or the prepared hard historical
bytecode using the sealed doubles.
`SetHistoricalSeed` retains the resulting typed variable state before `Mark`.
Every path rewinds to that mark and restores the seed's live node references;
it does not restore parameter-dependent variables from `variablesInit_` doubles.
Historical replay reads no index, fixing store, or environment on the worker.
The worker retains this prefix and typed seed across its request's chunks.
Another recording rebuilds the seed; active numbers and seeds never cross
threads or recordings.

After future evaluation, `AAD::PayoffRoot` in `dal-cpp/dal/math/aad/aad.hpp`
reuses the native payoff node only when the post-mark range is nonempty and
the payoff is its current terminal node. Otherwise it records
`payoff + activeZero`, using the registered zero input to create a path-local
root. Seeding the resulting
root and propagating to the mark accumulates contributions without overwriting
a historical seed's adjoint. The fallback also handles a pre-mark payoff,
a passive constant, or an otherwise empty post-mark recording, ensuring a
valid reverse range.
After all paths in a chunk, propagation from mark to start carries the
accumulated seed risk into script and model inputs. Harvested input leaf
adjoints are then cleared before the next chunk. Each chunk's risks are
divided by the total simulation path count once; summing chunk results does
not normalize them again. `SimResults_::risks_` therefore contains mean-price
sensitivities, while `aggregated_` remains the unnormalized payoff sum.

For example, let the evaluation date be 2026-09-12, the 2026-09-11 fixing of
`EQ[DAL196_TEST]` be 80, and `SCALE` be 2. A past event
`x = SCALE * FIX(EQ[DAL196_TEST], 2026-09-11)` followed by
`pay PAYS x` on 2026-09-22 gives, for `T = 10 / DAYS_PER_YEAR`,
`PV = 160 * exp(-r*T)`, `d_SCALE = 80 * exp(-r*T)`, and
`d_rate = -T * PV`. Spot and volatility risks are zero, and no fixing risk key
is emitted. If the selected payoff slot directly retains `x` without a future
payment, its value is 160 and its SCALE sensitivity is 80, independent of path
count; no payment discount is introduced implicitly.

### Hard Historical and Fuzzy Future Conditions

Events before the evaluation date use hard comparisons in both double and AAD
replay, including at equality and when a comparison carries a smoothing hint.
The selected branch's arithmetic remains differentiable; there is no risk
through the hard branch decision itself. Past `PAYS` consumes its right-hand
side without adding settled cash. Repricing with changed script parameters
requires fresh preparation and reselects the historical branch.

Events on or after the evaluation date use exact comparisons in double mode
and, by default, the existing fuzzy kernels in AAD mode. A future condition on an already
known historical fixing can still have fractional truth and parameter risk
inside its smoothing band. Default fuzzy evaluation keeps parsed continuous
comparison kernels and their default or explicit runtime widths. Preparation
skips domain analysis and condition pruning, preserving arithmetic and
fractional branch weights across nested IFs and later events. Tree and compiled
evaluation use the same kernel. Exact-double and fuzzy-AAD PVs
can consequently differ near future discontinuities; compare the AAD primal
with `FuzzyEvaluator_<double>` using the same widths and paths. Historical
switching points do not have a smooth derivative across branches.

For a future condition `FIX(EQ[DAL196_TEST], 2026-09-11) > K:0.2`, a known
fixing of 80 and `K = 79.95` give weight 0.75. A true-branch amount
`SCALE * 80` with `SCALE = 2` and zero otherwise has value 120 before discount,
SCALE sensitivity 60, and K sensitivity -800. Folding the fixing into a passive
value must preserve this fractional weight and the live K/SCALE dependencies.
Finite differences must reprepare and use the same smoothing width and paths.

### Automatic smoothing

Set `MonteCarloSettings_::autoSmoothing_ = true` to classify future AAD
`IF` conditions once during preparation. A comparison with an explicit
`:eps` keeps its absolute width. Historical decisions, double pricing and
the exercise policy keep their usual rules.

| Example                                      | Treatment                                                                                                                                       |
|----------------------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------|
| `IF SPOT() > K THEN pay PAYS SPOT() - K END` | Both branches meet at zero. Use the same `MAX` as a vanilla call, including its tie rule and separate second-order treatment.                   |
| `IF SPOT() > K THEN pay PAYS 1 END`          | The payoff jumps. With `K = 100` and `smooth_ = 0.01`, the transition runs from 99.5 to 100.5.                                                  |
| `IF knock_out = 1 THEN ... END`              | A flag assigned only zero or one can already carry a fractional branch weight. Reuse that weight directly. A test for zero uses its complement. |
| `IF count >= 2 THEN ... END`                 | Compare integer state exactly, preserving the distinction between `>` and `>=`.                                                                 |

The classifier follows scalar assignments through nested branches and
across dates. It recognizes matching single payments or assignments and
common expressions that vanish at the comparison boundary. An omitted
payment contributes zero. An omitted assignment retains its previous value.
The classifier does not infer the type of a live variable from its current
numeric value. A multivalued counter retains one scalar value. Comparisons
use that value directly without reconstructing a probability distribution.
Equality tests outside the binary case use exact equality unless they have
an explicit width.

For an ordered comparison with a potential jump, the width is
`smooth_ * abs(threshold)` when a nonzero literal or named script parameter
appears directly as the threshold. Other expressions use `smooth_` in gap
units. The width is frozen for differentiation. Use an explicit absolute
width when bumping the threshold to check the derivative with the same band.
The structural checks are conservative. More complex branches can retain a
transition even when their final cash flows meet. No pilot paths are drawn.

## Preprocessing Pipeline

The `Preprocessor_` class in `dal-cpp/dal/script/preprocessor.hpp` resolves a raw
`(Cell_, String_)` events table into `PreprocessedEvents_`: maps of constant
variables (`String_ -> double`) and immutable numeric vectors
(`String_ -> Vector_<double>`), plus dated event descriptions (`Date_ -> String_`).
It also records source origins for each event description. Statements sharing
an event date are concatenated in input/expansion order while retaining their
individual table rows for parser diagnostics.

The class is built for extension: `Process` orchestrates a fixed pipeline while
every meaningful decision delegates to a protected virtual method, so a derived
preprocessor can recognise new directive kinds or new placeholders without
re-implementing the orchestration.

| Virtual method                    | Role                                                             |
|-----------------------------------|------------------------------------------------------------------|
| `IsSchedule(desc)`                | True when a non-date directive description denotes a schedule    |
| `IsConstVariable(value)`          | True when a non-date directive value defines a constant variable |
| `ExpandMacros(stmt, macros)`      | Replace macro names outside complete index literals              |
| `ExpandSchedulePlaceholders(...)` | Replace period placeholders outside complete index literals      |

The default implementation recognises simple textual macros and period-based
schedule expansion; a derived preprocessor can override any of these to support
domain-specific directive syntax without touching the orchestration logic.

Each schedule directive needs one `START`, `END` and `FREQ`. Optional fields
are `CALENDAR`, `BIZRULE` (default `Unadjusted`) and `FIXING` (`BEGIN` or
`END`, default `END`). Use `field: value` in any order, once per field.
For example, `START: 2025-01-30 END: 2025-04-30 FIXING: BEGIN FREQ: 1M`
emits events on January 30, February 28 and March 30. The
[schedule rules](dates.md#schedules-and-day-counts) govern the roll day.
Missing values, duplicate fields and frequencies that fail to advance raise
a script error with the input row.

Macro and schedule-placeholder substitutions protect complete index literals,
including delivery suffixes. For `FIX(EQ[PeriodBegin], PeriodBegin)`, only the
second argument expands to a date. A macro may expand into a complete index
literal; each subsequent substitution rescans the result so the new literal is
protected too. Outside these regions, macros retain their case-insensitive
regular-expression replacement in map order. Schedules then expand both
`PeriodBegin` and `PeriodEnd` the same way. When a macro name or placeholder is
an identifier and its replacement contains no `$` format escape, that
replacement is literal, so the default implementation searches with the
case-insensitive `String_` comparison instead of compiling a regular expression.
Other names and replacements keep the regular expression.

## Domain Processor

Neither exact nor fuzzy model-aware preparation runs `DomainProcessor_` or
`ConstCondProcessor_`. The tolerance-based `Domain_` operations cannot prove
exact floating-point branch decisions: adjacent values may compare equal in
the domain model, and a small nonzero factor may collapse a parameter's range
to zero. Domain interval inversion can also treat a finite signed tiny
nonzero divisor as zero and reject valid fuzzy arithmetic. Model-aware
preparation therefore retains parsed future arithmetic and branches by default, including
those depending only on known fixings, and preserves continuous fuzzy kernels
with default or explicit epsilon. This policy also applies to model-aware
preparation of default-bound SPOT. The execution cost of retained branches is
unmeasured.

The domain passes below apply to legacy `ScriptProduct_::PreProcess` when
domain processing is enabled. Model-aware preparation does not invoke them.

`DomainProcessor_` in `dal-cpp/dal/script/visitor/domainproc.hpp` determines the
domains (value ranges) of all script variables and expressions. Its purposes are:

1. Set the `alwaysTrue_` / `alwaysFalse_` flags on condition nodes (`NodeEqual_`,
   `NodeSup_`, `NodeSupEqual_`, `NodeNot_`, `NodeAnd_`, `NodeOr_`) and `NodeIf_`
   by evaluating the condition's domain.
2. When fuzzy processing is enabled, additionally set the `isDiscrete_` flag and
   left/right interpolation bounds on equality and comparison nodes for the fuzzy
   evaluator.

**Domain stack.** The processor maintains a stack of `Domain_` objects that
represent the runtime value range of each sub-expression. The legacy constructor
starts variable domains at the singleton $\{0\}$; script constant variables
and unbound model SPOT expressions have unrestricted real domains.
A parameter's current numeric value is not its domain. Model-aware historical
dependencies instead feed constant metadata without constructing domains.
As the walker descends through arithmetic operations, domains are combined
(pushed/popped) on the stack. A boolean condition stack (`DomainCondProp_`
values: `AlwaysTrue`, `AlwaysFalse`, `TrueOrFalse`)
tracks the outcome of evaluated conditions.

**Legacy domain condition flags.** For `NodeEqual_` (expr $= 0$), if the domain of the
sub-expression `expr` cannot be zero, the condition is `AlwaysFalse`; if its
only possible value is $0$, it is `AlwaysTrue`. For `NodeSup_` (expr $> 0$),
the same reasoning applies with the sign of the domain.

**If-node analysis.** `NodeIf_` evaluation is the most important pass. The
processor evaluates the condition, then:

- **Always true:** sets `alwaysTrue_ = true` and visits only the if-true statements.
- **Always false:** sets `alwaysFalse_ = true` and visits only the else statements.
- **Otherwise (domain cannot decide):** records variable domains before and after
  both the if-true and else branches, then merges them via `Domain_::AddDomain`.
  This merged domain is the post-if variable range and feeds downstream analysis.

Where domain-derived condition flags are used, this analysis makes the
constant-condition processor's job possible: once
`alwaysTrue_`/`alwaysFalse_` flags are set, the next pass can collapse dead
branches.

**Fuzzy interpolation bounds.** Legacy singleton domains retain the runtime
kernel with the node's `eps_` or the evaluator default. For other legacy fuzzy
expressions, domain analysis may set `isDiscrete_` and the `lb_`/`rb_` endpoints around zero;
continuous conditions use the runtime smoothing width.

## Constant Condition Processor

`ConstCondProcessor_` in `dal-cpp/dal/script/visitor/constcondprocessor.hpp`
mutates the AST by collapsing always-true and always-false condition and if
nodes into their concrete outcomes. Both exact and fuzzy model-aware
preparation skip this visitor; legacy preprocessing invokes it after enabled
domain processing:

- An `alwaysTrue_` boolean condition node is replaced by a `NodeTrue_` leaf.
- An `alwaysFalse_` boolean condition node is replaced by a `NodeFalse_` leaf.
- An `alwaysTrue_` if-node is replaced by a `NodeCollect_` containing only its
  if-true statements.
- An `alwaysFalse_` if-node is replaced by a `NodeCollect_` containing only its
  else statements.

`DomainProcessor_` must run first so the `alwaysTrue_`/`alwaysFalse_` flags are
properly set. Because this visitor *mutates* the tree structure (replacing nodes
in place), it must be invoked from the root via `ProcessFromTop(std::unique_ptr<Node_>& top)`,
which passes a reference to the owning `unique_ptr` so the replacement is safe.
Conditions containing eager `AND` or `OR`, and their enclosing IF nodes, are
retained so folding cannot remove the required operand evaluation. Model-aware
preparation collects and resolves history across all syntax branches before
constant metadata or compilation; every required fixing in a nonexpired
product must be supplied even if its branch will not execute.

Constant arithmetic metadata belongs to the separate `ConstProcessor_` pass,
which runs in both exact and
fuzzy model-aware preparation. It marks literal/history-only expressions using
ordinary double operations, keeps script parameters live, and treats variables
assigned inside an IF as nonconstant. The exact compiler may emit a constant
boolean for a constant expression using `== 0`, `> 0`, or `>= 0`; it still
emits the IF and both supplied branches. This does not use tolerance-domain
truth flags or remove branches from the prepared AST.

## Fuzzy Evaluator

`FuzzyEvaluator_<T>` in `dal-cpp/dal/script/visitor/fuzzy.hpp` is a templated
AST evaluator that smooths discontinuous payoff functions for pathwise AAD (see
[Automatic Adjoint Differentiation](aad/README.md)). Indicator functions
$\mathbb{1}_{S>K}$ are replaced by smooth approximations over a small spread,
trading a small controlled bias for a finite, low-variance derivative.

### Smoothing Functions

Two primitive smooth transitions are used; both kernels live in
`dal-cpp/dal/script/visitor/smoothing.hpp`, shared by the fuzzy tree-walk and
the compiled fuzzy opcodes. For a comparison `expr > 0` (or `>=`),
the **continuous spread** function transitions from $0$ to $1$ across a band of
width $\varepsilon$:

$$
\mathrm{CSpr}(x;\; \varepsilon) =
\begin{cases}
0       & x < -\varepsilon/2,\\
1       & x > +\varepsilon/2,\\
(x + \varepsilon/2)/\varepsilon & \text{otherwise}.
\end{cases}
$$

For an equality `expr = 0`, the **butterfly** function is a triangular pulse
centred at $0$:

$$
\mathrm{BFly}(x;\; \varepsilon) =
\begin{cases}
0 & |x| > \varepsilon/2,\\
(\varepsilon/2 - |x|)/(\varepsilon/2) & \text{otherwise}.
\end{cases}
$$

When the condition node carries explicit domain-derived left and right bounds
(`lb_`, `rb_`) — set by legacy `DomainProcessor_` for discrete sub-expressions — the
two-argument overloads use the subdomain endpoints instead of a symmetric
$\pm\varepsilon/2$ band:

$$
\mathrm{CSpr}(x;\; lb, rb) =
\begin{cases}
0          & x < lb,\\
1          & x > rb,\\
(x - lb)/(rb - lb) & \text{otherwise},
\end{cases}
\qquad
\mathrm{BFly}(x;\; lb, rb) =
\begin{cases}
0            & x < lb \text{ or } x > rb,\\
1 - x/lb & lb \le x < 0,\\
1 - x/rb & 0 \le x \le rb.
\end{cases}
$$

Band endpoints use the ramp expression and retain its derivative. In ordinary
AAD and LSMC replay, each recording owner prepares shared zero/one leaves before
the path checkpoint. Tree and compiled fuzzy kernels reuse these leaves for
plateaus and boolean literals. The owner refreshes them for each recording;
copies fall back to uncached constants until initialized by their own recording.
Direct kernel calls keep their existing constant construction behavior. This
storage choice adds no model or script risk parameter.

For parsed comparisons, tree and compiled evaluation inspect the passive values
of both operands before recording their outer difference. Strictly outside the
smoothing band they reuse the plateau constant; inside the band, including its
endpoints, they record the original difference and kernel arithmetic. Active
operands still evaluate in order, so their arithmetic and read errors remain
observable. Compiled passive operands can use constant-folding metadata; tree
evaluation specializes literal operands. Named script parameters and ordinary
tree variables remain active.

### Nested If Evaluation

The fuzzy evaluator handles conditionally-assigned variables via a **split
evaluation** with probability-style fuzzy logic. When an if-condition has a
fractional degree of truth $\delta$ (neither absolutely true nor absolutely
false), the evaluator:

1. Records the current values of all affected variables (`varStore0_`).
2. Evaluates the if-true branch with the current variable state and records the
   post-true values (`varStore1_`).
3. Resets the variables to their pre-if state.
4. Evaluates the else branch (if present).
5. Blends the two outcomes: `variables_[idx] = δ * varStore1_[idx] + (1 - δ) * variables_[idx]`.

The nested-if level counter (`nestedIfLvl_`) tracks nesting depth, and variables
are stored in two-level arrays preallocated for performance (`varStore0_[level][var]`,
`varStore1_[level][var]`).

### Combinators

Boolean combinators use a probability-style fuzzy logic:

- **And:** `dt(lhs) * dt(rhs)` — the joint truth is the product of the component truths.
- **Or:** `dt(lhs) + dt(rhs) - dt(lhs) * dt(rhs)` — probability of the union.
- **Not:** `1 - dt(condition)` — the complementary truth.

### Default Smoothing Factor

Each fuzzy evaluator carries a `defEps_` default smoothing factor. Individual
condition nodes can override it via their `eps_` field; a negative `eps_` on
the node means "use the evaluator's default". This lets the caller set a global
smoothing width while allowing exceptional conditions (e.g., a known
discontinuous barrier) to carry a tighter or looser spread.

## Pipeline Ordering

Model-aware preparation fixes exact/fuzzy mode, default epsilon, and compiled
selection before optimization. Its order is:

1. Parse and collect every syntactic observation, partition events, index
   variables, and validate settings.
2. Validate model capabilities, build the observation/payment sample plan, and
   allocate and initialize the model. Resolve and seal required history before
   any branch pruning. Wholly expired products take the separate zero path.
3. Replay hard history once into double initial state. `ConstProcessor_`
   separately tracks historical constants and parameter dependencies, ignoring
   settled `PAYS` accumulation, to seed future constant metadata.
4. Compute IF nesting and affected-variable metadata. Both modes skip
   `DomainProcessor_` and `ConstCondProcessor_`. When requested, apply
   [automatic smoothing](#automatic-smoothing) to future AAD branches.
5. Finalize future constant metadata from the historical dependency state.
   Literal/history-only arithmetic may fold; `SCALE * H` remains active when
   SCALE is a script parameter, even though both current values are known.
6. If compiled execution was requested, build hard historical and exact/fuzzy
   future streams. Compilation errors occur before worker submission.

For legacy scripts without named observations, after indexing and past replay,
the enabled domain passes run in this order:

1. **`DomainProcessor_`** — computes variable/expression domains and sets
   `alwaysTrue_`/`alwaysFalse_` flags (and `isDiscrete_` bounds if fuzzy).
2. **`ConstCondProcessor_`** — collapses always-true/false nodes into concrete
   forms, pruning dead branches.
3. **Final metadata** — rebuild IF metadata after folding and finalize constants.
4. **Evaluation** — `Evaluator_<T>` (exact) or `FuzzyEvaluator_<T>` (smoothed)
   walks the simplified tree to produce numeric results.

The shared AST nodes and visitor base classes live in
`dal-cpp/dal/script/visitor/`; the preprocessor lives in `dal-cpp/dal/script/`
and is deliberately separate.

## Simulation and Evaluation

`MCSimulation<T_>` (`dal-cpp/dal/script/simulation.hpp`) drives Monte Carlo
valuation of a `ScriptProduct_`. It has two instantiations: `T_ = double`
(value-only) and `T_ = AAD::Number_` (pathwise-adjoint, see
[Automatic Adjoint Differentiation](aad/README.md)). Named observations use the
[core double/tree entry](#core-doubletree-fixing-valuation) or the
[core AAD/tree entry](#core-aadtree-fixing-valuation), with compiled execution
available for both. Nonexpired AAD through a raw `ScriptProduct_` requires no
past events; model-aware preparation supplies historical replay in both modes.

### RNG and Brownian Bridge

`CreateRNG` selects the underlying generator from a method string — `sobol`
(Sobol low-discrepancy), `mrg32` (MRG32k32a pseudo-random), or `irn` (industrial
pseudo-random) — sized to the model's simulation dimension. When the Brownian
bridge flag is set, the generator is wrapped in a `BrownianBridge_` so the draw
order reconstructs the path from coarse to fine maturities rather than in
chronological order; this often reduces variance for path-dependent payoffs.
For a zero-dimensional model, the name is still validated but neither an RNG
nor a bridge is constructed.

### Batching and Thread Pool

Ordinary scalar and weighted paths round `ceil(nPaths / 256)` up to a power of
two, clamped to 64..2048, as their chunk size. Boundaries depend
on the path count independently of the worker count. At most
`min(nThreads, nChunks)` tasks are submitted to `ThreadPool_::GetInstance()`;
each persistently claims chunks from a shared counter. Sizes, offsets and counts
use `size_t`, including tails and zero-path requests. LSMC retains its separate
`BatchPlan_` policy. Each thread owns its RNG, Gaussian vector, scenario
(`Scenario_<T_>`), and evaluator state, so the per-path work is lock-free. For
value-only simulation, each worker constructs its buffers on first use and
reuses them for subsequent batches in the same request. The caller's state is
prepared before task submission, preserving input validation even for an empty
native simulation. All states are destroyed after the request's tasks drain;
they are never reused across valuation requests. An
AAD task activates its thread-local tape and constructs its active model on that
same thread; active numbers are never copied from the coordinator's tape into a
worker tape. Compiled operand stacks are members of the task-owned `EvalState_`,
and recursive compiled evaluation reuses those stacks without leaving active
numbers registered beyond the state lifetime. A task group owns each future as
soon as submission succeeds and drains all accepted tasks during normal or
exceptional unwinding, including when a later submission is rejected. It first
waits until every accepted future is ready and then consumes every future, so a
task failure is rethrown to the valuation caller only after no task can still
reference local simulation state. Chunk results occupy at most 256 reusable
numeric slots with a 16 MiB payload target (at least one slot for an oversized
partial). If all chunks fit, workers write exclusive slots and the caller
reduces them after draining all tasks. Otherwise, a completing worker reduces
every ready consecutive chunk under one lock, releasing slots for reuse.
Capacity waits release that lock and cancellation wakes all waiters.
Reduction follows absolute chunk order, so ordinary prices, all Greeks and
weighted components repeat exactly across worker counts and task assignment
for the same build, floating-point environment and simulation inputs.
This is the parallel structure described in
[Pathwise Adjoints in Monte Carlo](aad/monte-carlo.md#pathwise-adjoints-in-monte-carlo).

### Value-Only vs AAD Evaluation

The `double` instantiation accumulates the payoff slot across paths in both
tree-walk and compiled modes. When using the general tape evaluator, the
`AAD::Number_` instantiation additionally:

1. Activates the worker's tape and registers model parameters, constant
   variables, and a zero input (`InitModel4ParallelAAD`). It starts a recording,
   initializes the model, records the raw initial state or replays prepared
   historical state, then marks. Scalar and vector seed handles belong to this
   recording and are refreshed before its path checkpoint.
2. Per path: rewinds to the mark, generates the path, restores initial state
   by copying the typed scalar/vector seed, and evaluates the AST with a
   `FuzzyEvaluator_<AAD::Number_>` (or compiled `EvalState_<AAD::Number_>`).
   It creates or reuses a path-local payoff root via `AAD::PayoffRoot`, as
   described under [recording lifetime](#historical-state-and-recording-lifetime),
   seeds its adjoint to $1$, and propagates back to the mark.
3. After each chunk: propagates from mark to start, harvests per-parameter
   adjoints, divides by total `nPaths` once, and clears input leaf adjoints.
   Ordered chunk reduction sums the normalized contributions without a second
   division. The model, evaluator and prefix recording remain owned by that
   worker until all its chunks finish.

The result is a `SimResults_` carrying the aggregated payoff and a risk vector
labelled by model parameter and constant variable.

### Tree-Walk and Compiled Evaluation

Legacy and model-aware prepared scripts have two execution modes. The tree-walk
mode evaluates the preprocessed AST directly with `Evaluator_<double>` for value-only paths and
`FuzzyEvaluator_<AAD::Number_>` for AAD paths. Compiled mode lowers the same
AST into flat per-event streams. DAL can interpret these streams with
`EvalState_<T>` or compile eligible requests to native code.

`compiled` selects the evaluator implementation. It does not change prefetch,
model capabilities, today policy, error semantics, or cashflow rules. The default is
`compiled = true` for both `MCSimulation<double>` and
`MCSimulation<AAD::Number_>`. An unset flag also selects compiled execution.
Callers can pass `compiled = false` to select tree-walk evaluation. Both modes
are required to produce the same payoff and risk numbers, aside from normal
floating-point association noise.

For scalar `double` pricing, the [forward-only JIT](aad/engines.md#execution-and-limits)
can compile both branches of a hard `IF` and select each appended value per
path. This requires both branches to append the same number of entries to
each vector. If any vector's counts differ or the graph exceeds its slot
limit, DAL evaluates the entire request with `EvalState_<double>`.

The forward-only JIT can compare the model's log spot directly when a hard
condition reduces to `SPOT() > K` or `SPOT() >= K`. The left operand must be
the first asset's current spot, computed by exponentiating its log spot.
`K` must be a fixed literal or a script constant variable whose value is
a positive normal `double`. The JIT checks where the rounded spot price
crosses `K`. If it cannot verify that boundary, or if a loop reads `K` from
per-step data, the JIT keeps the original comparison and evaluates the spot
exponential per lane. Tests such as `SPOT() = K` and `EXP(x ^ p) < K` also
retain scalar rounding within the JIT.

Choose the evaluator using complete requests representative of the product,
path count, model, and double/AAD mode. Include preparation when measuring cold
requests: lowering to streams adds setup work, while repeated evaluation can
benefit from reduced dispatch overhead. A gain on a large schedule-heavy
product does not establish a gain for a small cold request. Set
`simulation.compiled_` before model-aware preparation and use the same selection
for execution. Evaluator selection does not change the LSMC training budget.

Scalar `MAX(a, b)` and `MIN(a, b)` choose `b` only when it is strictly greater
or strictly less than `a`, respectively. Ties, including opposite signed zeros,
and unordered comparisons retain `a`. AAD follows the selected operand's risk:
at `SPOT() = 10`, `MAX(10, SPOT())` has zero spot derivative, while
`MAX(SPOT(), 10)` has spot derivative one. This selection rule is shared by
tree and compiled evaluation; scalar extrema are not smoothed by fuzzy `IF`.
Calls with more than two operands, e.g. `MAX(a, b, c)`, fold left into nested
binary extrema, so the same source-left rule applies at every level.

For the raw legacy path, `ScriptProduct_::Compile(fuzzy)` is `const`, but it
requires that `PreProcess(...)` has already run. Preprocessing indexes variables, seeds past
event values, folds domain-provable constant conditions, and finalizes constant
metadata. `Compile` returns a separate `ScriptCompiled_` artifact instead of
storing streams on the product, so the AST remains reusable by tree-walk
evaluation after compilation. `MCSimulation` compiles once per valuation on the
main thread before dispatching path batches; a missing `PreProcess` is therefore
reported as a normal exception rather than being hidden inside worker tasks.

Artifacts built by the compiler without an observation plan or historical
mode use the legacy instruction dispatcher and address scenario samples by
event index. Prepared artifacts use the dispatcher that supports
`LoadObservation` and `Discard`. Directly constructed opcode streams also use
that dispatcher: constructing a stream does not certify it as legacy, and an
observation load without a plan still raises `PreparationRequired`.

For named observations, use `PreparedScript_::Compile(fuzzy)` after requesting
compiled model-aware preparation. It returns the already built future artifact
and rejects a different fuzzy mode. The prepared object also retains a hard
historical artifact for typed AAD replay. Both streams share const ownership of
the same sealed `ObservationPlan_`; a copied compiled artifact retains that
plan even after the prepared object is destroyed.

`LoadObservation` carries an observation ID and calls `ObservationPlan_::Read`
to select a known value or a retained scenario output. Future event numeraires
use `EventToSample()` rather than assuming event `i` means scenario `i`.
Historical bytecode always uses hard comparisons and emits `Discard` for
`PAYS`, consuming the expression without accumulating settled cash. The
historical stream needs no model sample. Constant arithmetic may be inlined,
but live parameter inputs and their historical-state dependencies are retained.

Products with `EXERCISE` compile into a recording variant of the prepared
stream: `PAYS` lowers to `LsmcPays`/`LsmcPaysConst` and `EXERCISE` to
`LsmcExercise`, appended opcodes that live in the prepared dispatch tail. The
LSMC driver installs worker-local `LsmcSinks_` into `EvalState_`
before evaluation. Training opcodes append the raw payment per `PAYS`
event and the per-exercise-date regressor, exercise value, and condition
indicator to the driver's storage rows. Hard pricing writes the current
exercise triple into scalar sinks without payment rows. Script-state arithmetic
mirrors the plain pay opcodes statement for statement. Fuzzy (AAD) preparation
lowers the same statements to `LsmcFuzzyPays`/`LsmcFuzzyPaysConst`/
`LsmcFuzzyExercise`, which record into the driver's typed `LsmcFuzzySinks_`
rows instead — conditions are degrees on the double stack there, so
`LsmcFuzzyExercise` pops its condition from the double stack while the hard
opcode reads the boolean stack. Recording opcodes are dispatched only by the
driver's evaluation chain — including the branches of `If`/`IfElse`/`FuzzyIf`
statements — and the plain compiled dispatcher rejects them as unknown
opcodes.

The compiled artifact stores one integer opcode stream and one constant stream
per future event. The integer stream contains opcodes plus operands such as
variable indexes, const-stream indexes, and branch jump positions. This removes
per-node virtual dispatch in the inner path loop and replaces it with a tight
switch over the opcode stream. `NodeType_` is intentionally hand-written:
opcodes are both non-type template parameters in the compiler visitor and
serialized integers in the node stream, which a generated Machinist wrapper enum
does not provide.

In value mode (`fuzzy = false`), compiled evaluation mirrors
`Evaluator_<T>`:

- arithmetic and payoff opcodes use the same formulas as tree-walk nodes;
- comparisons push hard boolean values;
- `If` and `IfElse` take only the active branch;
- `AND` and `OR` remain eager, matching the documented boolean semantics;
- `SupEqual` uses the same `x >= 0` comparison for constant folding and runtime
  evaluation.

In AAD mode (`fuzzy = true`), compiled evaluation mirrors
`FuzzyEvaluator_<T>`:

- comparisons emit `FuzzyEqual`, `FuzzyComp`, or their discrete-bound variants;
  model-aware preparation uses the continuous forms, while legacy domain
  preprocessing can select discrete bounds;
- the smoothing kernels are shared with tree-walk (`BFly` for equality,
  `CSpr` for inequalities);
- a negative per-node `eps_` falls back to the evaluator default `defEps_`;
- `AND`, `OR`, and `NOT` use the same probability-style fuzzy combinators;
- `If` emits `FuzzyIf`, which stores the affected variable list, evaluates the
  hard branch when the degree of truth is within `EPSILON` of 0 or 1, and
  otherwise evaluates both branches and blends the affected variables by the
  fuzzy degree of truth.

Constant variables stay live in both modes. They are represented by the
`ConstVar` opcode and read from evaluator state, rather than being baked into
the const stream. This keeps `EvalState_::ConstVarVals()` mutable in the same
way as tree-walk evaluators and allows AAD const-variable risks to be recorded
on the tape.

Regression coverage lives in `dal-cpp/tests/script/test_compile_parity.cpp`.
It checks per-path double parity, Monte Carlo aggregate parity, AAD PV/risk
parity, const-variable mutation, preprocessing guards, fuzzy condition
behavior, opcode reachability, and early-exercise LSMC parity between the
tree-walk and compiled recording engines (named cases plus the randomized
generator in `dal-cpp/tests/script/test_compile_parity_fuzz.cpp`). The benchmark target
`dal-cpp/benchmarks/script_mc_perf` compares default evaluator selection, explicit `compiled=false`, and
`compiled=true` runs across simple and schedule-heavy products for both
`double` and `AAD::Number_`. Its optional `--lsmc-replay TRAINING PRICING
1W|1CD hard|aad bs|local_vol tree|compiled [deadfix] [retrained]` mode runs one valuation
per process, printing elapsed time, PV, and AAD risks so paired runs can
compare equal budgets and peak process memory. The `deadfix` workload puts
dead future FIX requests on each exercise row to measure observation pruning.

`dal-cpp/tests/script/test_compiled_request_parity.cpp` checks complete requests
with historical vector state, live constants, named/default observations and
delayed payment against independent BS price and all-risk oracles. It also
checks fuzzy vector branches at exact smoothing endpoints and in the transition
region, plus historical/vector LSMC policy diagnostics, effective default
training counts, and Frozen/RetrainedBump risks with validation and RQMC.

Named coverage in `dal-cpp/tests/script/test_exact_folding.cpp`,
`dal-cpp/tests/script/test_fuzzy_arithmetic.cpp`,
`dal-cpp/tests/script/test_compiled_observations.cpp`,
`dal-cpp/tests/script/test_past_replay.cpp`, and
`dal-cpp/tests/script/test_observation_simulation.cpp` also checks independent
analytic path values and risks, retained fixing samples, typed batch lifetimes,
smooth-point finite differences, strict prefetch, and preparation failures.
Exact regressions cover adjacent floating-point comparisons, signed small
factors, and nested future state across events with independent price/risk
oracles. Fuzzy arithmetic regressions cover finite signed tiny literal, known
and computed divisors, live parameter denominators, and nested fractional
state across events with default and explicit smoothing widths. Analytic
values and risks and unoptimized fuzzy-double central differences provide
references independent of shared preparation optimizations.
The isolated `dal-cpp/test-support/test_script_observation_allocations.cpp`
fixture measures C++ allocation requests during repeated native-double exact
and fuzzy tree/compiled evaluation after state/scenario construction. It does
so over 8193 evaluations, including the first, with ordinary and aligned
allocation positive controls. Both fixture cases are registered with CTest.
Double evaluator state restores its existing passive initial-value vector;
active evaluator state retains a separate typed historical seed. The probe
does not measure AAD tape allocations or arbitrary `malloc` calls.
`ObservationPlan_::Read` uses fixed indexed
access; this complexity property is established by source inspection rather
than a dynamic count of every load. These checks are not runtime benchmarks.

## Visitor Machinery

Every AST pass — indexing, IF-flattening, domain analysis, constant-condition
folding, evaluation, fuzzy evaluation, compilation, debugging — is a visitor.
The machinery in `dal-cpp/dal/script/visitor.hpp` and
`dal-cpp/dal/script/visitorlist.hpp` makes adding a new pass or a new node type
cheap.

### Visitor Base

`Visitor_<V_>` and `ConstVisitor_<V_>` provide two helpers each: `VisitNode`
dispatches a node to the concrete visitor `V_` via `node.Accept(...)`, and
`VisitArguments` walks the node's `arguments_` children. They also provide a
default `Visit(Node_&)`/`Visit(const N_&)` that simply visits the children — so
a concrete visitor only declares `Visit(...)` overloads for the node types it
actually cares about, and the rest fall through to traversal.

### The Visitable Sugar

`VisitableBase_<V1, V2, ...>` declares, for the abstract `Node_`, one pure
virtual `Accept(Vi&)` per visitor on the list. `Visitable_<Node_, NodeTag, V1, V2, ...>`
generates, for a concrete node, the matching overrides that each call
`v.Visit(*this)`. The generated code is exactly what one would write by hand
(`virtual void Accept(Vi& v) override { v.Visit(*this); }` for each visitor),
so the meta-programming is purely sugar — the run-time behaviour is a plain
double-dispatch table. Adding a node type means inheriting `Visitable_<...>`
with the full visitor list; adding a visitor means adding it to the list once.

### Visit-Trait Dispatch

The dispatch layer in `dal-cpp/dal/script/visitorlist.hpp` resolves, entirely at
compile time, three questions that the visitor framework needs answered without
run-time cost:

- `IsVisitorConst<V_>()` — whether `V_` is a read-only (`ConstVisitor_`-derived)
  pass or a mutating (`Visitor_`-derived) pass. It is a `Pack_<...>::Includes`
  check against the const-visitor list, so the answer is a `constexpr bool`.
- `HasConstVisit_<V_>::ForNodeType<N_>()` — whether `V_` declares
  `void Visit(const N_&)`. Uses SFINAE on the member-function pointer type.
- `HasNonConstVisit_<V_>::ForNodeType<N_>()` — the mutating dual of the above,
  probing for `void Visit(N_&)`.

Because all three are constant expressions, the dispatch in `visitor.hpp` can
select the correct `Accept` / `Visit` path with no virtual overhead beyond the
double-dispatch table itself, and const-correctness (next subsection) is decided
during template instantiation rather than at run time.

### Const-Correctness

`ConstVisitor_<V_>` is used by passes that only read the tree (evaluation,
debugging); `Visitor_<V_>` is used by passes that mutate it
(`ConstCondProcessor_`, `DomainProcessor_`). The const visitor enforces its
contract at compile time via `HasConstVisit_` / `HasNonConstVisit_`: a non-const
`Visit` overload on a const visitor does not satisfy the const base signature, so
attempts to mutate through a const visitor fail to build rather than corrupt the
tree.

## Examples

The script program feeds an events table to `ScriptProduct_`, which runs the
parser and AST construction in its constructor, and then prints the debug walk
of the processed tree. See [`dal-cpp/examples/products/script/`](../../dal-cpp/examples/products/script)
for a runnable version; its events table and product construction are:

```cpp
// from dal-cpp/examples/products/script/script.cpp
#include <dal/platform/platform.hpp>
#include <dal/script/event.hpp>
#include <dal/storage/globals.hpp>

using namespace Dal;
using namespace Dal::Script;

Dal::RegisterAll_::Init();
Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

Vector_<Cell_> eventDates;
Vector_<String_> events;

// Constant variables resolve in the preprocessor and become NodeConstVar_ leaves
eventDates.emplace_back("BARRIER");
events.emplace_back("150.00");
eventDates.emplace_back("STRIKE");
events.emplace_back("120.00");

// Initialization event: variables default to zero, so the knock-out flag
// must be set alive before the monitor periods run
eventDates.emplace_back(Date_(2022, 9, 25));
events.emplace_back("alive = 1");

// Schedule directive: the preprocessor expands PeriodBegin/PeriodEnd per period
eventDates.emplace_back(
    "START: 2022-09-25\n"
    "END: 2025-09-25\n"
    "FREQ: 1W");
events.emplace_back("IF spot() > BARRIER:0.1 THEN alive = 0 END");

// Final payoff: an IF/END block followed by a PAYS clause on the same date
eventDates.emplace_back(Date_(2025, 9, 25));
events.emplace_back(
    "IF spot() > BARRIER:0.1 THEN alive = 0 END "
    "uoc pays alive * MAX(spot() - STRIKE, 0.0)");

// The constructor runs the preprocessor and parser; the returned product holds
// the dated AST that DomainProcessor_, ConstCondProcessor_, and the evaluator
// then walk
ScriptProduct_ product(eventDates, events);
```

This product observes the model spot through the legacy zero-argument
`SPOT()` form, which remains compatible unchanged for future-only observations
like this one; the [named form](#spot-compatibility-and-the-fix-boundary) is
`FIX(index)`. The `BARRIER:0.1` suffix on each comparison sets the node's
`eps_` field, which the fuzzy evaluator consumes as the smoothing width for
that condition. Running
`product.Debug(out)` after the constructor walks the AST and writes the dated,
parsed event listing; this example leaves variable indices unresolved.
Downstream valuation calls `PreProcess`, which partitions and indexes the
product, before evaluation or `Compile`. The Monte Carlo driver is the free
function `MCSimulation<T_>` in
`dal-cpp/dal/script/simulation.hpp`, templated on `double` for value-only runs
and on `AAD::Number_` for pathwise-adjoint runs.

## Product Archive and Diagnostics

Product archives, contract descriptions, and valuation explanations are
independently versioned formats:

| Format                   | Entry or archive type                                   | Meaning                                                                 |
|--------------------------|---------------------------------------------------------|-------------------------------------------------------------------------|
| Archive v1 reader        | `ScriptProductData_v1`                                  | Read name/dates/events with an empty default index.                     |
| Archive v2 reader        | `ScriptProductData_v2`                                  | Read the contract with optional `default_index`.                        |
| Archive v3 reader/writer | `ScriptProductData_v3`                                  | Persist `default_index` and selected `regression_features`.             |
| Contract JSON /2         | `DescribeScriptProduct(product)`                        | Describe ordinary event scripts, including their AST.                   |
| AMC contract JSON /1     | `DescribeScriptProduct(product)`                        | Describe physical streams, coupons, exercise dates and PV queries.      |
| Valuation JSON /1        | `ExplainScriptValuation(product, modelData, valuation)` | Prepare once with default price settings and report the resulting plan. |
| Legacy debug JSON /1     | `DebugScriptProductJson(product)`                       | Date-partitioned AST excluding FIX, EXERCISE and default indices.       |

### Contract Archive

The default writer emits `ScriptProductData_v3`. Its fields are `name`,
`dates`, `events`, optional `default_index`, and `regression_features`, alongside
the archive type tag. Omitted or empty `default_index` means an unbound product.
The v1 and v2 readers remain available; reading either and writing again
produces v3. No public v1 export is provided.

Archive roundtrips preserve the original product name, event cells, unexpanded
script text, default-index spelling, and unquoted FIX literals, including FX
direction and EQ delivery identity. They do not rewrite script text to
canonical names. The archive contains no valuation date, fixing values or
sources, model index, slots, sample/observation plan, prepared AST, bytecode,
or AAD seed. Explaining or repricing a product does not change its archive.

The v1 reader does not imply that an old binary can read newer archives or execute FIX
text. Source-call compatibility also provides no ABI guarantee: rebuild
consumers and bindings against matching core/public headers and libraries.

### Describe: Pure Contract Syntax

For a physical `STREAM` product, `DescribeScriptProduct` emits
`dal.script-amc-product/1`, listing candidate streams, coupons, exercise dates
and conditional PV queries. For an ordinary event script it emits
`dal.script-product/2`. It parses a fresh copy
of the original table, indexes variables, and validates index identities and
the date constraint `F <= E`. It reads no historical data or global evaluation
date, constructs no model, and submits no workers. It retains all dated events
and syntax branches without a `phase` or `evaluation_date` field. A successful
description does not establish historical availability, model support, or
pricing validity: empty and definitions-only products can be described, but
cannot be valued or explained. An `EXERCISE`-only product is priceable even
without a `PAYS` receiver.

The JSON includes:

- `name`, `default_index` with `original` and `canonical`, `regression_features`, and `input_rows`
  containing the original `row`, `date_or_definition`, and `text`.
- `variables`, `constants`, and `payoff_index` (null when no payoff variable
  exists: EXERCISE-only products pass the payoff gate — `EXERCISE` is a payoff —
  but have no `PAYS` receiver, so the sentinel path keeps the null key).
- `events` with `event_id`, `date`, preprocessing `origins`, and AST
  `statements`; node IDs `n0`, `n1`, … follow preorder over all events.
- Observation leaves with `kind:"fix"` / `type:"Fix"` or
  `kind:"spot"` / `type:"Spot"`, `index_original`, `index_canonical`,
  `fixing_date_mode` (`Explicit` or `EventDate`), `fixing_date_literal`,
  resolved `fixing_date`, exact-midnight `fixing_time`, and `source`.

An omitted FIX date has a null `fixing_date_literal` and resolves to the event
date for display; the AST retains the omission. Bound SPOT uses the product
default identity; unbound SPOT has null index fields. An empty product default
has `original:""` and `canonical:null`. JSON strings use standard quotes and
escaping even though index literals inside the script have no quotes.

`source` carries `row`, `offset`, `line`, `column`, and `event_date`. Rows refer
to the original input table; offsets and line/column positions refer to the
expanded event text. Rows, lines, and columns are one-based; offsets and
event/statement IDs are zero-based. FIX positions identify the index literal;
SPOT positions identify the function token. Event `origins` connect expanded
statements to their input rows and offsets. Identity and source fields come
from parser/preprocessor metadata, including macro and schedule expansion.

### Explain: One Valuation Preparation

`ExplainScriptValuation` emits `dal.script-valuation/1` using the same input,
date, model, and historical preparation as pricing. Its optional valuation
settings default exactly as in [public C++ settings](#fields-and-defaults).
Simulation settings are fixed to default price semantics: Sobol, no bridge,
no AAD, smoothing `0.01`, and compiled execution. There is no path-count or
simulation-settings argument. Explain can construct, allocate, and initialize
a model, resolve history, and replay hard past state; it generates no paths,
starts no workers, and creates no active AAD recording.

The JSON reports `evaluation_date`, `today_fixing` (`Model` or
`RequireHistorical`), `source_kind` (`GlobalSnapshot` or `ExplicitSnapshot`),
effective `simulation`, `all_expired`, `observation_mode`, and the named model
outputs in `model_bindings`. A single binding retains `asset: "spot"` for
compatibility; multiple bindings use each canonical index as `asset`. The source
kind describes the selected historical input,
even if no history is needed; each request separately has source `Historical`
or `Model`.

`requests` retain plan order and zero-based `request_id`. Every request has its
canonical identity, exact timestamp, resolution, and all `uses`, including
original index spelling, fixing-date mode/literal, observation type, source,
event/statement IDs, and the matching Describe node ID. A historical request's
`history_value_id` selects its final virtual-index fixing value; it need not
equal the request ID. Its `model_slot` is null. A model request has
`model_slot:{sample_id,output_id}`, with null history ID and value; Explain
does not invent a simulated fixing.

`sample_dates`, `timeline`, `sample_definitions`, `event_to_sample`,
`live_events`, and `numeraire_requests` come from the actual prepared plan.
`live_events` maps all-event IDs to future-event indices before indexing
`event_to_sample`. Payment numeraires use payment-event samples, independently
of observation samples. These are requests, not generated numeraire values.
Legacy unbound SPOT can have no named requests and uses `observation_mode:Legacy`.
Wholly expired requests have `resolution:SkippedExpired` and null values/slots.
They perform no historical I/O; sample and numeraire arrays are empty. Missing live history
throws a preparation error rather than producing a successful null value.

Every Explain and Value call prepares independently; Explain supplies no
implicit cache or reusable public prepared handle. To compare the same market,
pass the same explicit date and snapshot and preserve product/model inputs.
With global history, an update between calls can change Value after Explain.
Explain describes default price preparation, not AAD branch behavior or a
caller-selected compiled plan. It neither returns a price nor adds diagnostic
keys to Value's numeric map.

### Simulation Diagnostic: Full Valuation with Exercise Statistics

`ExplainScriptSimulation(product, modelData, numPath, valuation, simulation)`
emits `dal.script-simulation/1`. For scalar `EXERCISE`, the LSMC driver
collects statistics during double valuation. For physical `EXERCISE INTO`,
`MCCashflowSimulation` supplies the exercise statistics and any dated
`PV(stream)` diagnostics. Plain products skip the simulation.
The optional valuation and
simulation settings default exactly as in
[public C++ settings](#fields-and-defaults); `simulation.compiled_` selects the
tree-walk or compiled engine for the run, while `simulation.enableAad_ = true` is
rejected with `UnsupportedExecutionMode` (the diagnostic runs the double
valuation path only).

The JSON reports `evaluation_date`, the effective `simulation` echo
(`rsg`, `normal_precision`, `use_bb`, `enable_aad`, `smooth`, `compiled`, `lsmc_basis_degree`,
`lsmc_training_paths`, `lsmc_validation_paths`, `lsmc_rqmc_replicates`,
`lsmc_training_seed`, `lsmc_pricing_seed`), the explicit per-replicate
`n_paths`, `uncertainty`, and `exercise_events`. Products without `EXERCISE`
return an empty `exercise_events` array, never an omitted key.
`lsmc_training_paths` is null when unset, meaning the same count as `n_paths`;
`lsmc_validation_paths` is null when the fixed-degree fast path is used.
`uncertainty` reports the mode, scramble identity, effective seeds, training
and validation budgets, per-replicate and total pricing budgets, ordered
replicate means, and `replicate_mean_se` (null in deterministic mode).
`payoff_dispersion_se` remains separate and descriptive. For products without
`EXERCISE`, the uncertainty mode is `not_applicable` and no simulation runs.
Each exercise
event carries `event_id`, `date`, the effective `basis_degree`
(`0` marks the degenerate constant basis), `regressor_index` (the canonical
index name of the model-sourced regressor — the same join space as Explain's
`requests[].index_canonical`; null for a multivariate selection or a scalar
script-state/unbound `SPOT()` regressor), `num_cond_true_paths` (training paths
included in the fit), `num_coefficients`
with the frozen `coefficients` on the z-normalized monomial basis, the
`basis` family (`NormalizedMonomial` or `Constant`), selected
`regression_features`, `normalization_means`, `normalization_sigmas`, and
`basis_powers` (one exponent tuple per coefficient for multivariate fits),
`effective_rank`, `solver`
(`MomentsCholesky`, `PivotedQR`, or `Constant`), `fallback_reason`, and
`validation_mse` (null without held-out selection), the
`degenerate` flag with its PascalCase `degenerate_reason`
(`ConditionPathsBelowMin`, `SigmaFloor`, or `IllConditioned`), and the
path-set `exercise_rate`. A degenerate day reports the constant fit, so its
coefficients remain meaningful; a truly low exercise rate is distinguishable
from a degenerate regression by the flag.

For scalar exercise, `num_cond_true_paths` counts training paths with a positive
exercise value that satisfy the exercise condition, if supplied. For physical
exercise, the delivery-value fit uses every training path. Its count can therefore
equal the full training count even when `exercise_rate`, the fraction of pricing
paths exercising on that date, is zero.

Python exposes the same diagnostic as
`ScriptSimulation_Explain(product, modelData, num_path, *, valuation=None, simulation=None)`
and Excel as `SCRIPTSIMULATION.EXPLAIN(product, modelData, n_paths, [valuation],
[simulation])`, both returning the identical JSON contract (as a dictionary and
as concatenated text chunks respectively). The runnable
[`dal-cpp/examples/methods/american_put_mc/`](../../dal-cpp/examples/methods/american_put_mc)
prices the European-limit, two-date Bermudan, and weekly-exercise puts off the
same engine and prints the diagnostic.

## Core Calibration Contracts

The [core calibration contract guide](script_calibration_contract.md) describes
immutable script definitions, typed parameter bindings, distinct quote and
observation axes, identities and portable contract persistence. These data APIs
are separate from the existing raw Product archive and valuation entry points.

## Product Debug Outputs

For supported inputs, the legacy text, JSON /1, and tree wrappers capture the
global evaluation date `D` once before
parsing a fresh private product copy, then explicitly partitions it. Events
before `D` are past; events on or after `D` are future. Repeating a dump after
changing the evaluation date uses a new copy and the new date. Dumping does
not call `PreProcess`, fold branches, read fixings, set up a model, or submit
workers.

`ScriptProduct_::Debug` writes the legacy dump: any indexed variable table followed by
each future event's statements as indented s-expressions with labels like
`MAX(`, `VAR[x,-1,0.000000]`, `IF[FIRSTELSE=-1]`.

Two further dumps render the same AST for other consumers. All three are
produced from the debug IR that `Debugger_` builds. JSON and tree dumps include
both event containers, tagged with their phase. The lower-level core dump
methods render the product's existing containers; direct core callers use
`PartitionEvents(D)` when they need date-based phases. Public wrappers perform
that partitioning automatically on their private copies.

- **JSON** — `ScriptProduct_::DebugJson` writes a compact, deterministic
  document with schema `dal.script-product/1`, meant for machine consumption
  (the `Product_DebugJson` binding, and web front ends). The document carries
  the variable and constant tables plus the payoff slot whenever the product
  has been through `IndexVariables`; every AST node becomes an object with a
  unique pre-order `id` and a stable snake_case `kind` (`add`, `sub`, `mul`,
  `div`, `pow`, `log`, `exp`, `sqrt`, `max`, `min`, `neg`, `uplus`, `eq0`,
  `gt0`, `ge0`, `and`, `or`, `not`, `assign`, `pays`, `if`, `spot`, `const`,
  `var`, `const_var`, `true`, `false`, `collect`). Structured kinds get
  structured fields — `condition`/`then`/`else` for `if`, `target`/`value`
  for `assign` and `pays`, `mode`/`eps` (continuous) or `mode`/`lb`/`rb`
  (discrete) for comparisons — and everything else uses `children`. Numbers
  use the shortest decimal form that round-trips; a continuous comparison
  reports the smoothing width in `eps`, where `-1` means the script did not
  set one (the default smoothing factor applies). Products containing any
  `FIX` raise `DebugSchemaUnsupported` before writing any JSON, including FIX
  in past events or dead branches, because schema `/1` cannot represent the
  complete named observation. The error directs callers to
  `DescribeScriptProduct` and `dal.script-product/2`.
- **Tree** — `ScriptProduct_::DebugTree(ost, ascii, width)` writes a
  human-friendly rendering: statements collapse to inline math while they fit
  the width budget (`width` caps the line width, default 125), for example
  `call ⇐ max(spot() − STRIKE, 0)`, with comparisons folded back from
  `GTZERO(SUB(a, b))` to `a > b` and smoothing shown as `⟨ε=0.1⟩` or
  `⟨[lb, rb]⟩`. Anything wider expands into box-drawing branches; `if`
  branches are marked `▶` (then) and `▷` (else). `ascii = true` switches
  every symbol to a pure-ASCII set for constrained consoles — Unicode output
  needs a UTF-8 terminal (on Windows, Windows Terminal or `chcp 65001`).

For `NodeFix_`, the legacy text and ASCII/Unicode tree dumps preserve the raw
index and optional fixing date as `FIX(index)` or `FIX(index, date)`, including
inside nested expressions. The tree keeps the complete leaf even when it
exceeds the requested width. These human-readable dumps inspect the contract;
they do not establish that the product can be valued.

`DebugScriptProduct` renders only the private copy's live events and skips
variable indexing, preserving unresolved variable indices and omitting the
variable-table header. It raises `empty script product description` when no
live event remains. `DebugScriptProductJson` and `DebugScriptProductTree` run
`IndexVariables` on their partitioned copies, so indices, variable/constant
tables, and the payoff slot are resolved while both phases and raw branches
remain inspectable. Public JSON keeps schema `/1` and rejects FIX, scalar EXERCISE or a
nonempty product default index, even an unused default on an empty product,
with `DebugSchemaUnsupported` and a Describe /2 migration hint. Archive v1
and debug /1 are independent versions. The Python
surface is `Product_Debug(product)`, `Product_DebugJson(product)`, and
`Product_DebugTree(product, ascii=False, width=125)`; Excel's `PRODUCT.DEBUG`
uses the legacy text wrapper.

## See Also

- [Automatic Adjoint Differentiation](aad/README.md) — the reverse-mode machinery that
  fuzzy evaluation feeds, enabling pathwise Greeks through discontinuous payoffs.
- [`dal-cpp/examples/products/script_settings/`](../../dal-cpp/examples/products/script_settings/)
  — historical fixing, explicit date/snapshot, compiled AAD, and product/valuation diagnostics.
- [Python FIX settings](../../dal-python/README.md#historical-and-future-fix)
  — keyword-only settings, midnight snapshots, copies, diagnostics, and a complete example.
- [Excel FIX settings](../excel/script-settings.md)
  — immutable handles, two-column ranges, JSON chunks, and the runnable workbook.
- [`dal-cpp/examples/products/script/`](../../dal-cpp/examples/products/script) — runnable example
  of the full pipeline: events table parsing, preprocessing, domain analysis,
  condition folding, and evaluation.
- [`dal-cpp/examples/products/average_option_script/`](../../dal-cpp/examples/products/average_option_script/)
  — four-observation arithmetic-average call with a path-local vector.
- [`dal-cpp/examples/products/script_tree/`](../../dal-cpp/examples/products/script_tree) and
  [`dal-python/examples/008.script_tree.py`](../../dal-python/examples/008.script_tree.py)
  — runnable demos of the Unicode/ASCII tree dump at several width budgets.
