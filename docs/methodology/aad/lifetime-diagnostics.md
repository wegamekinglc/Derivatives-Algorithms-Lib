# Active-Number Lifetime Diagnostics

## Native Active-Number Lifetime Diagnostics

Configure with `DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS=ON` to check native
`Number_` operands and adjoint access. The default is `OFF`; default builds
retain the number/node layouts and omit these per-number checks and counters.
Scoped ownership, state and checkpoint checks remain enabled independently.
DAL's only AAD implementation is native; the diagnostic setting changes its ABI.

Each binding captures a tape-lifetime identity, recording epoch, slot generation
and scalar/vector layout. Full clear or rewind invalidates the old recording;
suffix restoration invalidates discarded suffixes while preserving the prefix
and its accumulated adjoints. Reusing an address does not validate an old
binding. Checks precede old node access and expression-result allocation;
assignment precondition failures preserve the destination and valid graph.
Mode mismatches and exhausted counters are reported before incompatible access
or destructive reset. Rejected independent registration/rebinding preserves the
old cached primal and binding. Partial allocation failures require a successful reset.

`Value` only reads the cached primal. Explicit double assignment,
`RegisterIndependent` or `PutOnTape` can bind that value as a new independent;
copying alone preserves the old binding. The checks reject numbers from a
foreign or exited thread without reading its expired tape. They do not protect
arbitrary dangling C++ references or direct mutation of internal block lists.
Use the tape recording/reset APIs and applicable sanitizers.

The option changes diagnostic layouts. Its definition propagates through
`DAL::cpp`, `DAL::public`, bindings and installed exports; consumers must use
the exported targets and matching headers/libraries. The installed package
reports the setting as `DAL_CPP_AAD_LIFETIME_DIAGNOSTICS`.

See [the installation settings](../../installation.md#native-aad-configuration)
and [recording lifetimes](recording.md#adjoint-mode-and-lifetimes).
