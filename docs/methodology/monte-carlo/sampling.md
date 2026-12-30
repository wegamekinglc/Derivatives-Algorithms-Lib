# Random Number Generation and Path Construction

This note describes the random-number generators and the Brownian-bridge path
constructor in `dal-cpp/dal/math/random/`. The focus is the mathematical
definition of each generator, why the Brownian bridge reorders a Sobol or
pseudo-random draw sequence before it reaches a Monte Carlo simulator, and how
the Sobol generator advances to an arbitrary point in its sequence. All
generators implement the `Random_` interface
(`dal-cpp/dal/math/random/base.hpp`); the Brownian bridge is a `Random_`
decorator that wraps another `Random_` and rewrites its output.

## Common Interface

Every generator exposes, through `Random_`,

$$
\texttt{void FillUniform(Vector\_<>* x)}, \qquad \texttt{void FillNormal(Vector\_<>* x)},
$$

$$
\texttt{void SkipTo(size\_t n)}, \qquad \texttt{void SkipNormalTo(size\_t n)},
$$

$$
\texttt{std::unique\_ptr<Random\_> Clone() const}, \qquad \texttt{size\_t NDim() const}.
$$

`NDim()` is the number of variates produced per call (one draw of a
multi-dimensional point). `SkipTo(n)` positions the uniform stream at absolute
path offset `n`; `SkipNormalTo(n)` positions the normal stream. For pseudo-random
engines, each operation reproduces `n` paths generated from the seed in its
selected mode. Sobol uses its absolute Sobol index, independent of the factory's
starting index, and applies the same state reconstruction for both modes.
Pseudo-random generators account
for the antithetic uniform cache separately from fresh normal draws. Seeking
is absolute and works on fresh or reused generators. Switching seek modes
starts from the selected stream's initial state, rather than continuing a
mixed uniform/normal history. `Clone()` preserves the current engine state,
antithetic cache, and precision settings.
`Random_::SkipNormalTo` defaults to `SkipTo` for generators whose uniform and
normal paths consume identical engine draws. Custom pseudo-random engines
implement `SkipUniformDraws` to participate in the shared seek logic; its
default throws if seeking is unsupported.

### RNG input domains and exhaustion

Pseudo-random seeds accept the complete signed `int` range, including zero,
negative values and both endpoints. `IRN`/`ShuffledIRN` and
`MRG32`/`MRG32k32a` remain aliases. The public C++, Python and Excel constructors
accept dimensions in `[0,INT_MAX]`; Python selects MRG32. Direct `PseudoRSG_`
and its v1 archive accept exact integer double dimensions in `[0,2^size_t_bits)`.
The native `New(RNGType_,int,size_t)` keeps its size_t dimension domain and
existing capacity limits. Representable dimensions do not guarantee memory
availability.

Sobol dimensions lie in `[0,21200]`. Public constructor path positions lie in
`[0,INT_MAX]`; direct `SobolRSG_`, v1 archives, `NewSobol` and
`NewDigitallyShiftedSobol` accept `[0,UINT32_MAX]`. Digital-shift keys keep the
entire uint64 domain. A position identifies the current point: the next draw
produces point `position+1`. `UINT32_MAX` is a valid exhausted position for
construction, seeking and cloning. Drawing from `UINT32_MAX-1` produces the
last point; another draw raises `RandomSequenceExhausted` before changing the
position or output. Invalid seeks also preserve state, and a later legal seek
can resume sampling. These rules include standalone zero-dimensional Sobol.

Double inputs are checked for finiteness, exact integrality and range before
conversion or allocation. Constructor/address errors use `InvalidRandomInput`
with `/seed`, `/n_dim` or `/i_path`. Legal integer v1 archives reconstruct the
same initial stream, including legacy boolean flags written as 0/1. Illegal
archives that depended on truncation or wraparound are rejected. Python keeps
its integer binding contract: unbindable arguments raise TypeError and native
validation raises RuntimeError. Excel publishes a new handle only after a
successful construction, preserving the old output on failure.

Matrix getters keep counts in `[0,INT_MAX]` and reject dimensions that cannot
fit the matrix's `int` size before narrowing. The shared native getters check
the generator handle, output pointer, nonnegative count, and matrix dimension
in that order. These validation errors raise `Dal::Exception_` in C++ and
surface as `RuntimeError` in Python. Python first binds the count as an `int`.
Excel validates that the worksheet count is finite, exactly integral, and
within `[0, INT_MAX]` before converting it to a native integer.
A successful matrix getter produces one row per requested path, including
zero rows for a zero count, and one column per generator dimension.

After input validation, the public Sobol uniform and normal matrix getters in
C++, Python, and Excel check the requested path count against the remaining
capacity, `UINT32_MAX - current position`. Both getters share the same sequence
position. An oversized request fails with `RandomSequenceExhausted` before
resizing the output matrix or drawing any points. The diagnostic reports the
current position and the maximum of `4294967295`. The handle retains its
position and sampling state, so the caller can retry on the same handle with a
count that fits. On this rejection, the C++ and native Excel getters also
preserve the supplied matrix's shape and contents. Python raises `RuntimeError`
without returning a matrix. Failures after sampling begins may leave the
generator or output partially updated.

For Sobol, a valid zero count produces a $0 \times D$ matrix, including at
exhaustion, without consuming points or allocating a sampling buffer. A
positive count $n$ within the remaining capacity produces an $n \times D$
matrix and advances the position by $n$, even when the dimension $D$ is zero.
Drawing exactly the remaining points exhausts the sequence.

Simulation's `CreateRNG` checks Sobol dimensions before conversion. In zero
dimensions it returns no RNG and consumes no draws. Bridge restrictions still
apply.

To get the Sobol batch preflight in C++, recompile callers of the inline
getters with the updated facade and core headers and link against the matching
DAL core library. `DAL::public` links `DAL::cpp` transitively.

`FillUniform` writes variates in $(0,1)$; `FillNormal` writes standard normal
variates, obtained either by inverse-CDF inversion of the uniform variates or
by a direct transformation, depending on the generator.

The library distinguishes two families:

| Family        | Base class      | Source                                     | Use                                                          |
|---------------|-----------------|--------------------------------------------|--------------------------------------------------------------|
| Pseudo-random | `PseudoRandom_` | `dal-cpp/dal/math/random/pseudorandom.cpp` | Statistical convergence at $1/\sqrt{N}$ rate                 |
| Quasi-random  | `SequenceSet_`  | `dal-cpp/dal/math/random/sobol.cpp`        | Deterministic low-discrepancy sequences, $O((\log N)^d / N)$ |

The Brownian bridge (`BrownianBridge_` in
`dal-cpp/dal/math/random/brownianbridge.cpp`) is generator-agnostic: it wraps
any `Random_` and reorders its variates into the path increments a simulator
consumes. It is most effective when the wrapped generator is quasi-random,
because the reorder aligns the lowest-discrepancy leading dimensions with the
largest-variance path modes.
Both bridge wrappers construct uniform output from their normal increments,
so their `SkipTo` and `SkipNormalTo` both position the wrapped normal stream.

## Brownian Bridge

### Why a Bridge

A Monte Carlo simulator for a path-dependent payoff needs the Brownian
increments $\Delta W_1, \ldots, \Delta W_N$ at fixed times $t_1 < \cdots < t_N$.
Drawing them directly and cumulatively summing assigns the *first* uniform
variate to the *first* time-step. The leading dimensions of a low-discrepancy
sequence are the most uniformly distributed, so they are best spent on the
modes that carry the most variance. For a Brownian path the dominant mode is
the terminal value $W(t_N)$, followed by the midpoint of the remaining
interval, and so on recursively. The Brownian bridge draws the path in exactly
that order: terminal value first, then recursive midpoints, each conditioned
on the values already drawn. Coupling the most uniform variates to the largest
variance modes accelerates convergence of the simulator's price estimate.

### Construction

Given $N$ equally spaced unit-step times $t_i = i + 1$ (the transform in
`dal-cpp/dal/math/random/brownianbridge.cpp` sets `t_[i] = i + 1`), the
constructor pre-computes, for each draw position $i = 0, \ldots, N-1$:

- `bridgeIndex_[i]` — the time index $l$ being filled at step $i$,
- `leftIndex_[i]` and `rightIndex_[i]` — the bracketing already-filled times
  $j-1$ and $k$ that condition the new point,
- `leftWeight_[i]`, `rightWeight_[i]` — the affine weights on the brackets,
- `stdDev_[i]` — the conditional standard deviation of the new point.

The order is generated by the standard recursive bisection: step $0$ fills the
terminal point $l = N-1$; each subsequent step finds the leftmost un-filled
index $j$, the next filled index $k$ to its right, and targets the midpoint
$l = j + \lfloor (k-1-j)/2 \rfloor$. The index `map` marks which times have
been filled and wraps around, so the bisect continues until every time is
targeted exactly once.

### Conditional Mean and Variance

For a Brownian motion with independent increments, the value at the target time
$t_l$, conditioned on the bracketing values $W_{j-1}$ and $W_k$, is Gaussian
with

$$
\mu = \frac{t_k - t_l}{t_k - t_{j-1}}\,W_{j-1} + \frac{t_l - t_{j-1}}{t_k - t_{j-1}}\,W_k,
\qquad
\sigma^2 = \frac{(t_l - t_{j-1})(t_k - t_l)}{t_k - t_{j-1}}.
$$

When $j = 0$ (no left bracket — the path origin at $W_0 = 0$), this collapses
to conditioning on $W_k$ alone:

$$
\mu = \frac{t_l}{t_k}\,W_k, \qquad \sigma^2 = \frac{t_l (t_k - t_l)}{t_k}.
$$

The first step (terminal point) has no conditioning at all and variance
$\sigma^2 = t_{N-1}$. `FillNormal` evaluates the recurrence

$$
W_l = \text{leftWeight}_i \cdot W_{j-1} + \text{rightWeight}_i \cdot W_k + \text{stdDev}_i \cdot z_i,
$$

where $z_i$ is the $i$-th draw from the wrapped generator, taking the
$j = 0$ branch when the left bracket is the origin.

### Variation Normalization

The recurrence produces the cumulative Brownian values $W_0, \ldots, W_{N-1}$.
`FillNormal` returns unit-variance increments defined by

$$
\Delta W_i = \frac{W_i - W_{i-1}}{\sqrt{t_i - t_{i-1}}}, \quad i = 1, \ldots, N-1,
\qquad \Delta W_0 = \frac{W_0}{\sqrt{t_0}}.
$$

The transform takes consecutive differences in reverse order. On the unit
grid, every scale in `sqrtdt_` equals one, so scalar and packed paths skip
division and leave the first value unchanged. On a non-unit grid, both
paths divide every increment by its own scale, including the first.
After this transform, the output of `FillNormal` is statistically identical to
a vector of $N$ independent standard normals, but its components have been
assembled so that the *order* in which the underlying generator's variates
were consumed corresponds to decreasing path-mode variance — which is the
property that makes the bridge reduce variance when paired with a
low-discrepancy sequence.

`FillUniform` is `FillNormal` followed by `NCDF` applied element-wise, mapping
the normalized increments back to $(0,1)$ marginals.

### Multiple Factors

`FactorBrownianBridge_` applies the same precomputed time transform to each
independent factor separately. For $F$ factors and $N$ time steps, input
Sobol coordinate `factor * N + bridgeCoordinate` drives that factor's bridge;
the output increment is placed at `step * F + factor`. The model then applies
the correlation Cholesky factor at each step. A one-factor model retains the
original `BrownianBridge_` ordering and output. See the
[hybrid model](../../models/hybrid-model.md#brownian-bridge-and-risks) for the composition
contract.

## Sobol Sequence

The Sobol generator (`SobolSet_`, constructed through `NewSobol` in
`dal-cpp/dal/math/random/sobol.cpp`; the storable wrapper is `SobolRSG_` in
`dal-cpp/dal/math/random/sobol.hpp`) is a digital net in base 2. It produces a
deterministic low-discrepancy sequence in `NDim()` dimensions.

### Direction Numbers

For each tabulated dimension $d = 1, \ldots, 21201$, there are 32 *direction
numbers* $v_{d,1}, \ldots, v_{d,32}$, each a 32-bit integer. Direction number
$v_{d,k}$ contributes to coordinate $d$ when bit $k-1$ of the point index's
Gray code is set. The table has 21,201 entries, but the constructor accepts
at most 21,200 dimensions. `Directions(size)` transposes the selected entries
into a $32 \times \text{size}$ matrix. Zero-based row $k$ holds $v_{d,k+1}$
across the selected dimensions.

### Gray-Code Recurrence

The defining property of a Sobol point is

$$
x_n = \bigoplus_{b :\, \text{bit } b \text{ of } g(n) \text{ is set}} v_{\text{dim},\,b+1},
$$

where $\oplus$ is bitwise XOR. Computing this sum from scratch for each $n$
costs $O(32)$ per dimension. The Gray code $g(n) = n \oplus (n \gg 1)$
differs from $g(n-1)$ in exactly one bit position — the position of the
lowest set bit of $n$. Therefore the running XOR state can be updated in
$O(1)$ per step by XOR-ing it with the single direction row indexed by that
bit.

`FillUniform` implements exactly this: it increments `iPath_`, locates the
lowest set bit $k$ of the new index,

$$
k = \text{number of trailing zeros of } \texttt{iPath\_},
$$

and updates the state vector with

$$
\text{state} \;\leftarrow\; \text{state} \oplus \text{directions}\_.\text{Row}(k),
$$

where the trailing-zero count is obtained by shifting until the lowest bit
is set. `NewSobol` scales each state word $x_n$ by $2^{-32}$.
`NewDigitallyShiftedSobol` uses SplitMix64 to derive a fixed 32-bit mask $s$
per coordinate from the key. It returns $((x_n \oplus s)+0.5)\,2^{-32}$,
the midpoint of the shifted bin. The shift leaves the recurrence unchanged.

### Normal-Draw Inverse-CDF Modes

`FillNormal` uses [`InverseNCDFBlock`](#monte-carlo-normal-precision) for
unpolished draws of at least 32 coordinates and scalar `InverseNCDF` otherwise.
Both receive the caller's `precise` and `polish` flags unchanged. `polish`
enables a Newton correction and `precise` selects the CDF for that correction.
The fast CDF uses the spline in its central range and the complementary error
function in the tails, so polished fast draws retain tail accuracy.

| `precise` | `polish` | Effective call                 | Policy                                          |
|-----------|----------|--------------------------------|-------------------------------------------------|
| `false`   | `false`  | `InverseNCDF(u, false, false)` | Acklam rational approximation only              |
| `false`   | `true`   | `InverseNCDF(u, false, true)`  | Acklam plus a Newton step using the fast CDF    |
| `true`    | `false`  | `InverseNCDF(u, true, false)`  | Acklam rational approximation only              |
| `true`    | `true`   | `InverseNCDF(u, true, true)`   | Acklam plus a Newton step using the precise CDF |

The constructor stores both flags unchanged. In particular, `precise = true`
does not imply `polish = true`; when polishing is disabled, `InverseNCDF`
returns the Acklam result without evaluating either CDF.

The constructor surface is `NewSobol(size, iPath, precise = false,
polish = false)` and the storable wrapper is
`SobolRSG_(name, iPath, nDim = 1, precise = false, polish = false)`. The default
therefore uses the Acklam-only fast path. Set both `precise = true` and
`polish = true` when the precise-CDF correction is required; `polish = true`
with `precise = false` selects the cheaper fast-CDF correction. Both flags are
persisted by the storable markup. On the underlying sequence, `Clone()`
copies the current path index, direction matrix, XOR state, any shift masks
and both flags. The original and clone produce identical subsequent draws
until either is advanced independently.

### Path Seeking

`SkipTo(n)` must move the generator to the $n$-th point without replaying the
intermediate Gray-code steps. The `Seek` helper reconstructs the state
directly from the *definition* of the $n$-th Sobol point: for each bit $jj$
of $n$, it XORs the state with the direction row $jj$ whenever the Gray-code
bit $g(n)_{jj} = (n \oplus (n \gg 1))_{jj}$ is set. After `Seek`, the state
holds $x_n$ and `iPath_` is $n$, so the next `FillUniform` call maps
$x_{n+1}$ to uniforms using the generator's output rule.

This is what makes the Sobol generator usable in parallel and resumable
Monte Carlo: each worker calls `SkipTo` to land on its assigned substream
without touching the skipped points. To resume an unsplit uniform stream,
retain the dimension, current path index and, for shifted Sobol, the original key.
To reproduce normal draws, also keep the precision and polish flags.

`TakeAway(k)` returns the last `k` coordinates with their original direction
numbers and any shift masks. To resume that stream, also record its coordinate
range in the original sequence. Rebuild the full sequence at the saved index
and repeat the split. For example, the next uniform from
`NewSobol(2, 1)->TakeAway(1)` is 0.25 (second coordinate). The next uniform
from `NewSobol(1, 1)` is 0.75 (first coordinate).

## Pseudo-Random Generators

The pseudo-random family (`PseudoRandom_` in
`dal-cpp/dal/math/random/pseudorandom.hpp`, implementations in
`dal-cpp/dal/math/random/pseudorandom.cpp`) is selected through the `RNGType_`
enum, whose alternatives are `IRN` and `MRG32`.

- **`IRN`:** implemented by `ShuffledIRN_<55,31,128>`, a Knuth-style lagged
  additive IRN55 generator with shuffling and modulus $2^{30}$. Seeking replays
  engine draws, resetting to the seed when moving backwards; `Branch` creates
  another seeded generator.
- **`MRG32`:** implemented by `MRG32k32a_`, L'Ecuyer's combined multiple
  recursive MRG32k32a generator with period approximately $2^{191}$. `SkipTo`
  uses a matrix jump for both uniform and normal offsets.

`PseudoRandom_` adds antithetic variates on top of the underlying engine:
`FillUniform` alternates between drawing $u_i$ and emitting the antithetic
$1 - u_i$ from its cache, halving the number of engine calls when antithetic
sampling is in use. `FillNormal`, however, consumes a fresh engine draw per
component and bypasses that cache. The `precise_` flag selects a higher-accuracy
inverse-normal-CDF inside `FillNormal`.

### `IRN` — Shuffled Lagged Additive

`ShuffledIRN_<55,31,128>` is a lagged additive generator in the style of
Knuth's IRN55: a length-55 ring of integers updated by
$\text{irn}_i \leftarrow (\text{irn}_i + \text{irn}_{i+31}) \bmod 2^{30}$, with
a length-128 shuffle table that returns the entry indexed by the new state,
replacing it with the state before output. Shuffling breaks the short-range
correlations that plain lagged generators exhibit. The output is the shuffled
value mapped to $(0,1)$ as `(2 * ret_val + 1) / 2^31`, which keeps both
endpoints excluded. Seeking advances from the current engine position when
possible and replays from the seed for backwards seeks. Its cost is linear in
the number of engine draws replayed. Ordinary multi-threaded double Monte Carlo
and ordinary AAD Monte Carlo use one sequential positioner that clones the
engine at each batch start while workers consume earlier batches. Positioning
replays the stream once, without inverse-normal conversion, and preserves each
path's sequential normal draws, precision and Brownian bridge. Single-threaded
double simulation reuses its contiguous engine directly.

Ordinary simulation submits at most `min(nThreads, nChunks)` persistent workers.
The positioner claims chunks in path order and clones only after a numeric slot
is available; each worker owns its clone exclusively. Clone storage is bounded
independently of the total chunk count. Cancellation wakes capacity waiters and
drains accepted tasks before returning an error. Numeric reduction follows
chunk order, so ordinary prices and AAD Greeks repeat exactly across worker
counts for the same inputs, build and floating-point environment. See
[simulation batching](simulation.md#batches-compiled-scripts-and-aad). Separate drivers,
including segmented Monte Carlo, retain their own positioning schedules.
MRG32 and Sobol support efficient independent seeking when that is required.

### `MRG32` — Combined Multiple Recursive

`MRG32k32a_` is L'Ecuyer's MRG32k32a combined multiple-recursive generator:
two order-3 recurrences with moduli $m_1 = 4294967087$ and $m_2 = 4294944443$
are combined by the implementation's piecewise expression

$$
u =
\begin{cases}
\dfrac{x-y}{m_1+1}, & x>y, \\
\dfrac{x-y+m_1}{m_1+1}, & x\le y.
\end{cases}
$$

The equality case therefore returns $m_1/(m_1+1)$ rather than zero. `SkipTo`
uses binary exponentiation of the $3 \times 3$ companion matrices to jump from
the initial recurrence state. `SkipTo(n)` jumps over
$\lfloor n/2 \rfloor\,\text{NDim}$ engine draws and resets the antithetic state.
For an odd offset it generates the preceding uniform vector into the cache,
so the next uniform path emits its antithetic partner. `SkipNormalTo(n)` jumps
over $n\,\text{NDim}$ draws and clears the antithetic toggle. Both operations
reproduce their respective sequential streams, including when seeking backwards.
The matrix jump takes logarithmic time in the number of skipped draws.

MRG32 uses exact signed 64-bit recurrence arithmetic and direct batch fill
loops. Jump products use unsigned 64-bit arithmetic. Both filling and seeking
preserve the uniform stream, including the equality case above.

## Monte Carlo Normal Precision

`Math::InverseNCDFBlock(values, n, precise = false, polish = false)` converts a
contiguous array in place. On x86-64, unpolished requests of at least 32
coordinates use the AVX2 central-region kernel
when the CPU and OS support it, with SSE2 and scalar fallbacks. Tail values and
polished modes use `InverseNCDF`; other architectures use the scalar implementation. Empty ranges
accept a null pointer, unaligned storage and non-block lengths are supported,
and invalid inputs throw as in the scalar API. The existing scalar endpoint
behavior at zero and one is retained.

Scalar and vector central-region polynomials share the scalar build's rounding
policy: FMA-enabled builds fuse each Horner stage, while portable x86 builds use
separate multiplication and addition. Runtime AVX2 selection requires FMA support
when the scalar build uses it; portable builds retain the non-FMA AVX2 kernel.
Tail values and polished modes use the same scalar routine. Scalar and vector
results agree bitwise within the same build, including branch boundaries; this
does not specify an accuracy bound against the exact normal quantile or require
identical rounding across different CPU/compiler configurations.

Sobol and the pseudo-random engines use this conversion without changing uniform
draws, precision flags, antithetic caches, bridge ordering, cloning or seeking.
Pseudo-random normal draws continue to consume fresh engine draws independently
of the uniform antithetic cache. Smaller requests retain scalar conversion.

`MonteCarloSettings_::normalPrecision_` selects the inverse-normal conversion.
Python and Excel expose the same setting as `normal_precision`:

- `Default` uses fast normal conversion for Sobol, MRG32 and IRN.
- `Fast` uses `InverseNCDF(u, false, false)`, the Acklam approximation.
- `Precise` uses `InverseNCDF(u, true, true)`, including the CDF correction.

These values are case-sensitive. The policy applies before the Brownian bridge,
including factor-aware bridges, and is retained throughout ordinary simulation,
portfolio valuation, risk replay and LSMC training/pricing/replay. Changing it
preserves the underlying uniform sequence but changes normal draws, prices and
Greeks. Small draw errors can be amplified near smoothing boundaries; compare
all relevant risks when choosing a policy for a product. Select `Precise` when
the CDF correction is required. Simulation diagnostics include
`normal_precision`.

```cpp
Dal::Script::MonteCarloSettings_ simulation;
simulation.rsg_ = "mrg32";
simulation.normalPrecision_ = "Precise";
```

## Selection Guidance

- **Quasi-random + Brownian bridge** can improve path-dependent Monte Carlo
  convergence on smooth payoffs: the bridge assigns the leading Sobol dimensions
  to large-scale Brownian variation. The benefit depends on the payoff and time
  grid. Script valuation defaults to Sobol with Brownian bridge disabled
  (`use_bb=false`); enable it explicitly when comparing path constructions.
- **Pseudo-random** is appropriate for discontinuous payoffs, for variance
  reduction techniques that rely on statistical independence (antithetic,
  control variates with estimated coefficients), and for regression-based
  estimators where low-discrepancy bias is undesirable. Between the two
  engines, `MRG32` has the stronger theoretical recurrence and efficient
  matrix-based seeking; `IRN` is a Knuth-style alternative with linear replay.
  Ordinary Monte Carlo gives each batch its sequential normal stream, using
  `SkipNormalTo` directly for MRG32 and bounded sequential positioning for IRN.
- **Script `EXERCISE` products** accept only `sobol` (`UnsupportedRsgForExercise`
  otherwise): their LSMC driver seeks each batch's first path with `SkipTo` —
  in the recording pass and, for AAD risks, in the on-tape replay of the
  frozen policy — consuming normal-path substreams. This driver retains its
  Sobol-only input contract. See
  [the LSMC driver](lsm.md).

## Benchmark Coverage

The `rng_perf` benchmark (`dal-cpp/benchmarks/rng_perf/rng_perf.cpp`) isolates
the per-deviate inverse-CDF cost and the generator-specific overhead. The
baseline throughput cases build the generator at dimension 10 and draw
100K paths with `FillNormal` or `FillUniform`.
Separate MRG32 and IRN seek cases position a fresh generator at normal path
100K in 10 dimensions and draw the next path. These expose logarithmic jumps
and linear replay costs, but do not measure whole multi-batch valuations.

- **Sobol fast** (`precise=false`, `polish=false`, Acklam-only) and **Sobol
  precise opt-in** (`precise=true`, `polish=true`, Acklam plus the Newton step)
  split the inverse-CDF cost difference, since Sobol forwards both flags to
  `InverseNCDF` unchanged.
- **BrownianBridge** (the variance-reduction wrapper) and the `PseudoRandom_`
  alternatives `MRG32` and `IRN` are pinned to `precise=false`,
  isolating their generator-specific overhead against the Sobol fast baseline
  rather than re-measuring the common inverse-CDF cost already covered by the
  Sobol fast/precise pair.

Additional `CreateRNG` cases use the production factory with `Default` and
`Precise` policies for MRG32/IRN, at 100K paths × 10 dimensions and 8192 paths ×
52 dimensions. An MRG32 uniform case isolates engine throughput.

`script_mc_perf --rng-policy double mrg32 Fast 1048576` measures the
single-thread BS weekly-barrier valuation. Replace `double` with `aad` to
report the price and every named risk. Optional arguments select the global
smoothing width, `tree|compiled` evaluator, barrier smoothing width (default
`0.1`), and thread count (default `1`). For example,
`--rng-policy aad irn Fast 1048576 0.01 tree 0.1 32` measures a 32-thread
valuation; the output reports the actual pool size. The command
`--rng-policy aad mrg32 Precise 131072 0.000001 compiled 0.000001`
narrows both payoff and barrier smoothing.

## Examples

The [Sobol timing example](../../../dal-cpp/examples/methods/sobol) compares
five-dimensional uniform draws with three normal modes. The `(precise, polish)`
pairs are `(false, false)`, `(true, false)` and `(true, true)`. The following
excerpt illustrates uniform and precise-polished draws from the same offset.

```cpp
// Adapted from dal-cpp/examples/methods/sobol/sobol.cpp
#include <dal/math/random/sobol.hpp>
#include <dal/math/random/quasirandom.hpp>
#include <dal/math/vectors.hpp>

using namespace Dal;

const int numDims = 5;
Vector_<> dst;

// Acklam-only fast path (precise=false, polish=false)
std::unique_ptr<SequenceSet_> rsg(NewSobol(numDims, 1000));
rsg->FillUniform(&dst);

// Acklam plus a Newton step using the precise CDF (precise=true, polish=true)
rsg = NewSobol(numDims, 1000, true, true);
rsg->FillNormal(&dst);
```

The storable wrapper `SobolRSG_` (`dal-cpp/dal/math/random/sobol.hpp`) exposes the
same `FillUniform` / `FillNormal` / `NDim` surface. Its archive stores both flags,
the dimension and the constructor's starting index. Reloading restarts the
stream at that index even if the original generator has advanced.

## See Also

- [Script engine](../script_engine.md) — the Monte Carlo driver that consumes these
  generators; the Brownian bridge is most effective when wrapped around a Sobol
  sequence for path-dependent payoffs.
- [AAD methodology](../aad/README.md) — Sobol's direct `SkipTo` and the per-thread tape make
  pathwise-adjoint Monte Carlo parallelisable without synchronisation during the
  forward or reverse passes.
