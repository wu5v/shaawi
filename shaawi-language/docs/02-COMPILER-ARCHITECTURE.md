# SHAWI Compiler Architecture — Proposed Target

Status: Architecture proposal; not yet implemented as a complete pipeline.

## Pipeline

```text
UTF-8 Source
  -> Source Manager
  -> Lexer (canonical token kinds + source spans)
  -> Parser
  -> AST
  -> Name / Declaration Resolution
  -> Type Checker
  -> Typed AST
  -> Lowering to Typed IR
  -> IR Verification
  -> Optimization Passes
  -> Backend Interface
       |-> SWBC / VM backend
       |-> Native backend
       |-> WebAssembly backend (future)
```

## Architectural invariants

1. Arabic and English are lexer/parser surface forms, not separate languages internally.
2. Semantic analysis runs once and produces one typed representation.
3. All executable backends consume verified IR; no backend re-parses source.
4. Backend-specific lowering may differ, but observable language semantics must not.
5. IR values and operations carry enough type information for validation and optimization.
6. Source spans survive every transformation needed for diagnostics and debugging.
7. The VM remains the portable reference backend while native code generation matures.

## Suggested module boundaries

- `source/`: source buffers, UTF-8 validation, spans, line maps.
- `lexer/`: tokenization and keyword alias table.
- `parser/`: grammar and AST construction only; no bytecode emission.
- `ast/`: canonical syntax tree definitions.
- `sema/`: scopes, declarations, type checking, control-flow checks.
- `types/`: type interning, substitution, unification/inference utilities.
- `ir/`: typed IR definitions, builder, verifier, serialization policy.
- `passes/`: optimization passes with before/after verification.
- `backends/vm/`: SWBC generation.
- `backends/native/`: native lowering behind a stable interface.
- `runtime/`: VM, allocator interfaces, platform services.
- `driver/`: CLI orchestration and diagnostics.

## Why the current compiler needs separation

The Stage 0 compiler parses expressions while emitting VM bytecode directly. This makes a complete semantic pass, robust function signatures, source mapping, and multiple backends difficult to add safely. The next implementation should first separate parsing from code generation. Existing SWBC generation can temporarily remain behind an adapter while the AST and typed IR are introduced.

## IR design constraints

The first IR should be intentionally small:

- typed constants;
- local/SSA values (choose one representation and document it);
- arithmetic and comparisons;
- explicit conversions;
- control-flow blocks and terminators;
- function calls and returns;
- list/map operations with static type descriptors;
- source locations.

An IR verifier must reject malformed control flow, invalid operand types, undefined values, invalid return types, and invalid call signatures before any backend sees the module.
