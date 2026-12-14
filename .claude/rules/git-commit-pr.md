# Git Commit and PR Guide

<!-- This file is mirrored between `.claude/rules/git-commit-pr.md` and
     `.codex/references/git-commit-pr.md`. Keep the two copies byte-identical. -->

## Branch Naming

- Feature branches: `feature/<short-description>` (e.g., `feature/log-linear-interp-and-refactor`)
- Bug fix branches: `fix/<short-description>`
- Base branch: `master`

## Commit Messages

- First line: imperative summary under 72 characters (e.g., "Add log-linear interpolation", "Fix include paths")
- Blank line, then body explaining **why** the change was made, not just what changed
- One logical change per commit -- don't mix unrelated fixes

**Good examples:**
```
Add log-linear interpolation and extract linear interp into separate files

- Add new LogLinear1_ interpolator that interpolates linearly on log(f)
- Extract Interp1Linear_ from interp.hpp into dedicated interplinear.hpp/cpp
- Update all dependent files to include interplinear.hpp directly
```

```
Fix include paths and ordering in interp module

Correct interploglinear.hpp include to use interp.hpp instead of interplinear.hpp,
and reorder includes in test files to follow project convention (gtest first).
```

**Bad examples:**
- `update` (too vague)
- `some code modification` (says nothing)
- `Fix bug and add feature and refactor` (too many things at once)

## Pull Requests

- Branch from `master`, PR back to `master`
- Title: mandatory category prefix (`feat:`, `fix:`, `docs:`, `chore:`, `refactor:`, `test:`, `style:`, `perf:`, or `ci:`) followed by an imperative summary under 70 characters
- Body format:

```markdown
## Summary
- Bullet points describing the key changes

## Test plan
- [x] Run specific test filters to verify new/changed functionality
- [x] Full `./build/Release-linux/dal-cpp/dal_cpp_tests` (and other CTest targets) to confirm no regressions
```

- All tests must pass before merging
- Keep PRs focused -- one feature or fix per PR when possible
