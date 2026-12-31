# SHAWI Architecture Decision Register

## Accepted project decisions

| ID | Decision | Status |
|---|---|---|
| D-001 | Arabic and English source forms map to one canonical language representation | Accepted |
| D-002 | Static typing is the language direction | Accepted |
| D-003 | Memory model remains open pending comparative research | Accepted |
| D-004 | VM and Native are both required execution paths | Accepted |
| D-005 | Target operating systems: Windows, Linux, macOS, Android, iOS | Accepted |
| D-006 | Only ASCII and Arabic-Indic digits are accepted in numeric source tokens; Persian digits are rejected | Accepted |
| D-007 | UTF-8 source encoding | Accepted |
| D-008 | Preserve Stage 0 as a regression baseline; do not rewrite without evidence | Accepted |
| D-009 | أ إ آ equal ا in reserved words only; identifiers and strings are kept as written | Accepted |
| D-010 | A bare dictionary key is an expression (reads the variable), as in Stage 0 | Accepted |
| D-011 | The AST/IR compiler is the default; --legacy selects Stage 0. The editor follows the same core rules (tests/editor-conformance.js) | Accepted |

## Deferred decisions

- Exact integer widths and overflow behavior.
- Float precision and NaN policy.
- Unicode normalization and identifier equivalence.
- Function type syntax finalization.
- Generic constraints and trait/interface model.
- Native backend implementation technology.
- Final memory model.
- SWBC metadata/debug information versioning.

A deferred decision must not be silently treated as accepted. Each decision requires rationale, alternatives, compatibility impact, and tests.
