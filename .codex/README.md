# Codex Guidance

This directory is the repository-owned home for Codex specialists, reusable conventions,
non-agent workflows, and active work records.

## Surfaces

- `.codex/agents/` registers ten named DAL specialists and contains their complete role contracts.
- The matching Claude agent bodies mirror those contracts when synchronization is
  authorized. External registrations such as Multica are not versioned in this
  repository; synchronize them separately when authorized. Platform registration
  metadata remains separate; see [.claude/agents/README.md](../.claude/agents/README.md).
- `.codex/references/` contains shared C++, test, review, performance, and Git conventions.
- `.codex/skills/` contains reusable workflows without dedicated agents (`dal-git-pr`), plus the
  compatibility-only `dal-agent-team/` shim described under References below.
- `.codex/artifacts/` contains only work products that still control active work.

`CLAUDE.md` remains canonical only for shared build/test commands and architecture.

## DAL Agent Team

Use `dal-orchestrator` for end-to-end routing. Use the matching named agent for focused
specification, API, critique, implementation, testing, review, performance, simplification,
or documentation work. For documentation-only maintenance, route the source
reconciliation to `dal-doc-writer` and independent verification to `dal-reviewer`.

Delegate only when the user explicitly authorizes delegation, team execution, parallel work, or subagents.
Without that authority, read the relevant `.codex/agents/{role}.toml` and follow its contract
in the current session.

## References

Agent contracts link only the references needed for their role. Git/PR references that
belong to one surviving workflow remain inside that skill; cross-role conventions live directly
under `.codex/references/`.

The compatibility-only `dal-agent-team/references/shared-rules.md` path is not a skill; it keeps
protected Claude and Copilot links valid while routing readers to the current surfaces.

## Active Artifacts

Create durable artifacts only when they control active work. Remove completed artifacts after
their current-state outcome is documented and Git history preserves implementation and review
history.

## Preserved Claude Sources

Tracked `.claude/**` and `CLAUDE.md` are preserved unless explicitly requested. Do not migrate
`.claude/settings.local.json` or `.claude/worktrees/`.

## Validation

Run `python3 .github/scripts/check_docs.py` to check local Markdown links, role
membership, names, descriptions, mirrored instructions and referenced paths.
Validate the skill and its YAML metadata, exact reference and artifact sets,
protected Claude paths and `git diff --check`. Report drift without editing
Claude or external registrations unless the user explicitly authorizes synchronization.
