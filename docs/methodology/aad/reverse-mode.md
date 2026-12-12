# Reverse-Mode Differentiation

Reverse mode computes the derivatives of a scalar result with respect to all
its recorded inputs. The worked examples here use prices and market data, but
the same chain rule applies to calibration residuals and numerical operators.
See [the native C++ recording workflow](recording.md#independent-recording-ownership).

## The Problem

A pricing routine evaluates a scalar function

$$
y = f(x_1, x_2, \dots, x_n)
$$

where the inputs $x_i$ are market data and model parameters (rates, vols, spots)
and $y$ is a price or risk number. We want the full gradient

$$
\nabla f = \left( \frac{\partial y}{\partial x_1}, \dots, \frac{\partial y}{\partial x_n} \right),
$$

i.e. all first-order sensitivities of the output to every input.

| Method             | Work for the full gradient                    | Numerical errors              |
|--------------------|-----------------------------------------------|-------------------------------|
| Forward difference | $n+1$ function evaluations                    | Truncation and floating point |
| Forward-mode AD    | One tangent per input through the graph       | Floating point                |
| Reverse-mode AD    | One reverse sweep and $n$ input adjoint reads | Floating point                |

For a scalar output built from fixed-arity elementary operations, the sweep's
arithmetic is proportional to the work of the recorded primal graph. Actual
cost also includes recording, tape storage and reading the input adjoints.

## The Computational Graph

Any closed-form evaluation of $f$ decomposes into a sequence of elementary
operations (a *Wengert list*). Each intermediate result $v_k$ is produced by an
elementary operation $\varphi_k$ acting on earlier values:

$$
v_k = \varphi_k\!\left(v_{i} : i \prec k\right),
$$

where $i \prec k$ denotes "$v_i$ feeds $v_k$". The inputs $x_1,\dots,x_n$ are the
leaves and the output $y = v_N$ is the root. This induces a directed acyclic
graph (DAG): edges carry the **local partial derivatives** $\partial v_k /
\partial v_i$.

## The Chain Rule, Run Backwards

Define the **adjoint** of each node as the sensitivity of the final output to
that node:

$$
\bar{v}_k \equiv \frac{\partial y}{\partial v_k}.
$$

The root seeds the recursion with $\bar{y} = \partial y/\partial y = 1$. The
multivariate chain rule says the adjoint of a node is the sum, over all its
direct consumers, of the consumer's adjoint times the local derivative along the
connecting edge:

$$
\bar{v}_i = \sum_{k : i \prec k} \bar{v}_k \, \frac{\partial v_k}{\partial v_i}.
$$

Evaluating this relation in **reverse topological order** (from the root back to
the leaves) computes every adjoint in a single sweep. When the sweep reaches the
leaves, $\bar{x}_i = \partial y/\partial x_i$ — the gradient we wanted.

The asymmetry between forward and reverse mode is exactly this: forward mode
propagates one input's perturbation through the whole graph (so $n$ inputs need
$n$ sweeps), whereas reverse mode propagates one output's sensitivity back to all
inputs (so one output needs one sweep).

## The Two-Pass Algorithm

1. **Forward pass.** Evaluate the function normally. As each elementary
   operation executes, record onto a *tape* (a linear log of the graph): the
   operation's local partial derivatives with respect to its arguments, and a
   reference to where each argument's adjoint is accumulated.

2. **Reverse pass.** Initialise all adjoints to zero except the output
   ($\bar{y} = 1$). Walk the tape from the last operation to the first. At each
   node, push its accumulated adjoint into its arguments using the recorded local
   derivatives:

   $$
   \bar{v}_i \mathrel{{+}{=}} \bar{v}_k \, \frac{\partial v_k}{\partial v_i}.
   $$

   Because the tape is traversed in reverse and adjoints accumulate additively,
   each edge of the DAG contributes exactly once and the chain-rule sum above is
   formed correctly.

## Local Derivatives of Elementary Operations

The reverse pass needs only the local partial derivative of each elementary
operation. These are fixed analytic facts. For binary operations with result
$v$:

| Operation   | $\partial v/\partial l$ | $\partial v/\partial r$ |
|-------------|-------------------------|-------------------------|
| $l + r$     | $1$                     | $1$                     |
| $l - r$     | $1$                     | $-1$                    |
| $l \cdot r$ | $r$                     | $l$                     |
| $l / r$     | $1/r$                   | $-l/r^2$                |
| $l^{\,r}$   | $r\,v/l$                | $v\,\ln l$              |
| $\max(l,r)$ | $\mathbb{1}_{l>r}$      | $\mathbb{1}_{r>l}$      |
| $\min(l,r)$ | $\mathbb{1}_{l<r}$      | $\mathbb{1}_{r<l}$      |

The power row applies to positive bases. With a fixed integer exponent the
base derivative also applies at negative nonzero bases. At a zero base,
native first-order `pow` records a base partial of one for exponent one
and zero for exponent zero or any integer greater than one. The exponent
partial at a fixed zero base is zero for finite positive exponents. These
are separate coordinate derivatives. For example, a fractional exponent
at zero has no two-sided real base derivative, and zero raised to an active
zero exponent has no exponent derivative. Such partials are non-finite.
[Forward over reverse](forward-over-reverse.md) requires a smooth domain
for higher derivatives.

For unary functions with result $v = g(r)$:

| Function               | $g'(r)$                           |
|------------------------|-----------------------------------|
| $\exp r$               | $v$                               |
| $\ln r$                | $1/r$                             |
| $\sqrt{r}$             | $1/(2v)$                          |
| $\lvert r\rvert$       | $\mathrm{sgn} r$                  |
| $\phi(r)$ (normal pdf) | $-r\,\phi(r) = -r\,v$             |
| $\Phi(r)$ (normal cdf) | $\phi(r)$                         |
| $\mathrm{erfc} r$      | $-\tfrac{2}{\sqrt{\pi}} e^{-r^2}$ |

The formulas assume differentiable inputs and a valid function domain. At
equal operands the ordinary native `min` and `max` operators assign both
local partials zero. The tape records the resulting local derivatives during
forward evaluation. See [the native expression operators](../../../dal-cpp/dal/math/aad/expr.hpp).
