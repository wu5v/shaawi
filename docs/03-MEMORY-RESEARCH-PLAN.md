# SHAWI Memory Model Research Plan

Status: Research plan; no memory model selected yet.

## Candidate models

- Ownership and borrowing with deterministic destruction.
- Tracing garbage collection.
- Automatic reference counting (ARC) with cycle handling strategy.
- A constrained hybrid model, only if the complexity can be bounded and explained.

## Evaluation workloads

Every candidate must run the same benchmark and correctness suite:

1. allocate and release many short-lived objects;
2. retain long-lived object graphs;
3. nested lists/maps and strings;
4. cyclic object graphs;
5. closures and captured values;
6. recursive calls;
7. concurrent access and message passing;
8. FFI boundary crossing;
9. deterministic resource cleanup (files, sockets, locks);
10. low-memory and allocation-failure behavior.

## Measurements

- throughput and wall-clock time;
- peak and retained heap size;
- allocation count and average allocation cost;
- pause-time distribution for tracing collectors;
- reference-count traffic and cycle-collector cost for ARC;
- compile-time and diagnostic complexity for ownership checking;
- binary size and runtime footprint;
- portability across desktop and mobile targets.

## Safety test suite

The selected model must have explicit tests for use-after-free, double free, dangling references, invalid aliasing, data races, leaks, cycles, destructor ordering, and exception/panic unwinding. Where the implementation uses unsafe/FFI escape hatches, those boundaries must be explicit and auditable.

## Decision rule

No model is selected by preference alone. Publish benchmark source, compiler flags, runtime versions, platform details, raw results, and interpretation. Choose the simplest model that meets safety, usability, performance, and portability requirements. A hybrid design is rejected unless it provides measurable benefit that outweighs implementation and teaching complexity.
