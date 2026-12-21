# Copilot Instructions for DAL (Derivatives Algorithms Library)

C++17 quantitative finance library with built-in Automatic Adjoint Differentiation (AAD),
organized as a multi-project CMake workspace.

[CLAUDE.md](../CLAUDE.md) is the agent-facing source of truth for build/test commands,
workspace CMake options, and the architecture map; [docs/installation.md](../docs/installation.md)
is the published setup guide. The essentials:

## Build, Test, Lint

```bash
# Default Linux workflow (configures core + public C++ + examples and portable
# Excel tests when GTest is available via the Release-linux preset, installs
# into build/stage/Release-linux, runs CTest excluding benchmarks and examples)
bash ./build_linux.sh

# Manual preset flow (Release-linux/Debug-linux declare no binaryDir, so pass -S/-B)
cmake --preset=Release-linux -S . -B build/Release-linux
cmake --build build/Release-linux --parallel
cmake --install build/Release-linux
```

CMake installs per preset into `build/stage/<preset>/`: binaries in `bin/`, libs in `lib/`,
headers in `include/`.

Tests run through CTest or directly from the build tree:

```bash
ctest --test-dir build/Release-linux --output-on-failure
./build/Release-linux/dal-cpp/dal_cpp_tests
./build/Release-linux/dal-cpp/dal_cpp_tests --gtest_filter=<SuiteName>.*
```

Formatting follows `.clang-format` (LLVM base, 4-space indent, 150 column limit,
`T*` not `T *`, attach braces); there is no CI format gate.

CMake cache variables (native AAD diagnostics, sub-project/test/example/benchmark toggles, sanitizers)
are listed in [CLAUDE.md](../CLAUDE.md#build-commands) and the
[installation guide options table](../docs/installation.md#common-cmake-options). Pull requests
with source, configuration, or build changes run native AAD on gcc-13, gcc-14,
gcc-15, clang-18, clang-19, clang-20, plus MSVC. Documentation-only pull requests run documentation integrity and
stable Linux/Windows gates; pushes to `master` run a lean gcc-14/clang-20 compiler
subset while the extended, warning-clean, core-only-example, and sanitizer jobs
still run for non-documentation changes.

## Architecture

Dependency graph: `dal-cpp ← dal-public ← {dal-python, dal-excel}`. The published map is [docs/architecture.md](../docs/architecture.md).

| Sub-project   | Target / purpose                                                                  |
|---------------|-----------------------------------------------------------------------------------|
| `dal-cpp/`    | `DAL::cpp` — core: math, curves, models, scripting, AAD                           |
| `dal-public/` | `DAL::public` — convenience facade over `DAL::cpp`; not a stable API/ABI boundary |
| `dal-python/` | pybind11 Python bindings (`dal` package)                                          |
| `dal-excel/`  | `.xll` add-in, Windows-only                                                       |

Core modules: `math/` (interp, opt, PDE, RNG, matrix, `aad/`), `script/` (lexer → parser →
AST → simulation), `model/`, `curve/`, `calibration/`, `time/`, `protocol/`, `currency/`, `indice/`, `risk/`,
`concurrency/`, `storage/`, `platform/`, `io/`, `string/`, `utilities/`, `auto/`
(Machinist-generated).

## Codegen (Machinist)

Enums are declared in Machinist markup `/*IF---- ... -IF----*/` blocks before `namespace Dal {`.
Machinist generates `dal-cpp/dal/auto/MG_*_enum.{hpp,inc}`; the markup format and regeneration
contract live in [.claude/rules/code-style.md](../.claude/rules/code-style.md).

**Regenerate only when markup changes.** The `Machinist` binary is a git-ignored build
artifact, not checked in, so use the CMake target, which builds Machinist first and runs
it with the right inputs:

```bash
cmake --preset=Release-linux -S . -B build/Release-linux
cmake --build build/Release-linux --target dal_generate
```

## Conventions

Naming, type idioms, error handling, and enum markup follow
[.claude/rules/code-style.md](../.claude/rules/code-style.md); tests follow
[.claude/rules/unit-test-style.md](../.claude/rules/unit-test-style.md). Highlights:

- Classes: PascalCase + trailing `_` (`Date_`); members `camelCase_`; methods PascalCase.
- `Handle_<T_>` wraps `shared_ptr<const T_>`; `Vector_<E_>` privately inherits `std::vector`.
- Errors: `REQUIRE(cond, msg)` (release), `THROW(msg)`, `NOTICE` for context.
- Tests: `TEST(Suite, Name)` — never `TEST_F`. Prefer `ASSERT_*`; AAD tests use `Clear(*Tape())`.

## Tooling

- Python: **uv** is recommended for `dal-python/`; standalone `dal-python` package
  builds also support pip.
- The [shared guidance](../.codex/skills/dal-agent-team/references/shared-rules.md)
  points to the ten DAL role contracts. Codex registers the
  [Git/PR skill](../.codex/skills/dal-git-pr/SKILL.md). Claude registers four
  [skills](../.claude/skills/) that refer to the shared workflows.
