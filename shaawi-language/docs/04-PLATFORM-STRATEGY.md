# SHAWI Platform Strategy

Targets selected by project direction: Windows, Linux, macOS, Android, and iOS.

## Platform support is layered

- Language compatibility: source and type semantics are platform-independent.
- VM availability: portable bytecode runtime built per target architecture.
- Native compilation: target-specific backend and linker integration.
- Standard library: capability-based platform services.
- Packaging: OS-specific signing, sandboxing, app-store, and distribution requirements.

## Initial architecture requirements

- Use an explicit target triple (architecture, operating system, ABI/environment).
- Keep host platform separate from compilation target.
- Define a platform abstraction for files, clocks, threads, sockets, and process operations.
- Avoid assuming a desktop filesystem or unrestricted process creation on mobile.
- Make cross-compilation reproducible and testable in CI.

## Target rollout (proposed)

1. Linux x86_64 as the first reproducible development host and CI baseline.
2. Windows x86_64 and macOS arm64/x86_64 desktop builds.
3. Android arm64 VM/runtime and native integration.
4. iOS arm64 VM/runtime and native integration, respecting signing, sandbox, JIT, and distribution constraints.
5. Expand architecture coverage only with automated build/test evidence.

The product requirement remains all five operating-system families. The rollout order is an engineering sequencing decision, not a reduction of the target vision.
