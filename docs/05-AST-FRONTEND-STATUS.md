# Stage 1 — AST / IR / SWBC Backend Status

Status: **Implemented and set as the default compiler in `./shaawi build`.**

## What is implemented

- `keywords.h`: canonical Arabic/English keyword table; hamza normalization (`أ/إ/آ -> ا`) applies to reserved words only (D-009).
- `ast_frontend.c/.h`: lexer, UTF-8 handling, Arabic-Indic digit normalization (rejecting Persian digits), paren-free/brace-free parser, full AST, and static scope/type checker.
- `ir.c/.h`: `SwIrModule` stack-oriented IR with lowering from AST, verifier (`sw_ir_verify`), and text dump (`sw_ir_dump`).
- `ir_backend.c/.h`: emits valid `SWBC 1.1` bytecode directly from verified IR for the existing `vm.c`.
- `shaawi.c`: routes `build` and `compile ... -o *.swb` through AST/IR by default; `--legacy` selects Stage 0.
- Verification: `scripts/diff-test.sh` (`tests/diff/`), `ast_frontend_test`, `ir_test`, `ir_e2e_test`, `vm_test` (54 cases), and `tests/editor-conformance.js` (35/35 parity checks).

## Remaining gaps

- `compile ... -o *.c` and `compile ... -o <binary>` now use the IR → C11 backend (`src/ir_c_backend.c`) with `runtime/sw_rt.h` embedded at build time; `--legacy` selects Stage 0.
- Debug line tables in SWBC and interactive stdin in the C VM are deferred.
- Browser editor still runs its own JS interpreter (checked via `tests/editor-conformance.js`), not a shared WASM build of the C compiler.
