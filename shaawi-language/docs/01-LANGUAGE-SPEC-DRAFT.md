# SHAWI Language Specification 1.0 — Engineering Draft

Status: Draft for implementation review  
Baseline: Stage 0 / SWBC 1.1  
Date: 2026-12-28

This document defines the proposed direction for the next SHAWI compiler generation. It does **not** claim that every feature below is implemented in Stage 0. Existing Stage 0 behavior remains the compatibility baseline until a versioned change is approved.

## 1. Language goals

SHAWI is a general-purpose, statically typed programming language with Arabic and English source forms. Both forms must lower to the same canonical syntax tree, semantic representation, and executable behavior.

Primary goals:

- predictable static type checking;
- safe-by-default memory and resource handling;
- portable VM execution and native compilation from one semantic pipeline;
- first-class tooling, diagnostics, package management, and standard library;
- explicit platform abstraction for desktop, mobile, and web targets.

Non-goals for the first foundation milestone:

- claiming performance parity with established compilers before benchmarks exist;
- exposing unrestricted raw memory by default;
- maintaining separate Arabic and English compiler implementations;
- silently changing SWBC compatibility.

## 2. Source encoding and identifiers

- Source files are UTF-8.
- Arabic and English identifiers are permitted, subject to Unicode validity and normalization policy to be finalized before implementation.
- Arabic and English keyword aliases map to one canonical token kind.
- The lexer must preserve source byte offsets and user-facing line/column positions.
- Identifier equality and Unicode normalization must be explicitly specified; the compiler must not apply locale-dependent case conversion.

### Numeric digit policy

Only these digit sets are accepted in numeric literals:

- ASCII digits U+0030..U+0039: `0123456789`
- Arabic-Indic digits U+0660..U+0669: `٠١٢٣٤٥٦٧٨٩`

Persian digits U+06F0..U+06F9 (`۰۱۲۳۴۵۶۷۸۹`) are rejected in numeric tokens and identifier positions. Mixed ASCII and Arabic-Indic digits inside one numeric literal are accepted and normalized to the same numeric value. String and comment contents are not rewritten by this policy.

## 3. Canonical type model (proposed)

The language is statically typed. The initial type universe is:

- `Int`: signed fixed-width integer; exact width and overflow semantics must be finalized against VM and native ABI.
- `Float`: IEEE-754 binary floating-point; precision must be specified.
- `Bool`
- `String`
- `Unit`: absence of a meaningful return value.
- `List<T>`: homogeneous sequence.
- `Map<K, V>`: homogeneous key/value mapping with a constrained key trait.
- `Option<T>`: explicit optional value; no implicit nullable references.
- user-defined records/enums and generic types in later milestones.

The existing Stage 0 `V_NUMBER`, `V_LIST`, `V_DICT`, and `V_ANY` are runtime implementation categories, not the final source-level type system. In particular, `V_ANY` must not become an escape hatch in safe statically typed code.

## 4. Type inference and annotations

The proposed policy is:

- Local variables may use explicit annotations or local initializer-based inference.
- Public function parameters and return types require explicit annotations in the initial typed-language release.
- A variable without an initializer requires an explicit type and a definite-assignment proof before use.
- `let`/`دع` declares an immutable binding; `var`/`متغير` declares a mutable binding.
- Reassignment must preserve the declared type.
- No implicit narrowing conversions are allowed.
- Any permitted widening conversion must be documented, deterministic, and represented explicitly in typed IR.
- `Option<T>` must be handled through explicit pattern/unwrap operations; null must not silently inhabit every type.

Illustrative syntax only (not accepted by Stage 0 unless implemented separately):

```text
دع العمر: Int = 25
متغير الاسم: String = "شاوي"

let age: Int = 25
var name: String = "SHAWI"
```

## 5. Function contracts

The target function declaration form includes typed parameters and an explicit return type:

```text
دالة اجمع(أ: Int, ب: Int) -> Int {
    ارجع أ + ب
}

func add(a: Int, b: Int) -> Int {
    return a + b
}
```

Rules to implement:

- every parameter has a declared type;
- return expressions are checked against the declared return type;
- all control-flow paths in non-`Unit` functions must return a value;
- argument count and argument types are checked before bytecode generation;
- recursive and forward calls use a declaration/signature collection pass before body checking;
- overload resolution, if ever added, must be deterministic and specified independently.

## 6. Expression typing (initial rules)

- arithmetic operators accept numeric operands only;
- `%` initially accepts integer operands only;
- logical operators accept `Bool` only;
- conditions in `if` and `while` accept `Bool` only;
- ordering comparisons accept compatible numeric pairs or compatible strings only if string ordering is specified;
- equality is defined only for types with an equality operation;
- list literals must infer one common element type or require an annotation;
- map literals must infer one key type and one value type;
- indexing is checked statically where collection types are known;
- built-ins such as `len`, `push`, and `pop` receive typed signatures rather than special untyped behavior scattered through parsing.

## 7. Error model

Diagnostics must include:

- stable diagnostic code;
- severity;
- source file, line, and column;
- primary span and optional secondary spans;
- concise message in the selected language;
- optional remediation hint.

The parser and type checker must not emit bytecode after a fatal syntax or type error. Diagnostic wording may be localized; diagnostic codes remain stable across Arabic and English output.

## 8. Compatibility policy

- Stage 0 remains frozen as the compatibility baseline during the foundation redesign.
- New SWBC metadata or instructions require a version bump and a compatibility note.
- Old valid programs must either continue to run or fail with a documented migration diagnostic; silent semantic changes are prohibited.
- Source language version selection will be explicit before a breaking language release.

## 9. Acceptance criteria for the first typed compiler milestone

1. The compiler has a declaration/signature pass and a typed semantic pass.
2. Function parameter and return types are checked before code generation.
3. Variable declarations support explicit types and deterministic inference.
4. Reassignment rejects incompatible values.
5. Boolean conditions reject numeric and string values.
6. Collections reject heterogeneous values unless represented by an explicitly designed sum/union type.
7. Arabic and English aliases produce equivalent typed IR.
8. Every diagnostic has a stable code and source span.
9. Stage 0 regression tests continue to pass unchanged.
10. Tests prove rejection behavior, not only successful compilation.
