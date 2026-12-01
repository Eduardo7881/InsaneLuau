# Security Notes

## Intended use

InsaneLuau parses serialized Luau bytecode and emits source text. It does not
execute the input, start a Luau VM, spawn a compiler process, attach to another
process, or perform network requests at runtime.

Treat bytecode files as untrusted input. The parser performs bounds checks and
applies configurable size/count limits, but this project has not been through
a formal security audit.

## Input controls

The `Options` structure provides limits for:

- Total input bytes
- Individual serialized string length and string-table entry count
- Prototype count
- Total constants, debug-local records, and child-prototype references
- Instructions per prototype and total instructions
- Constants per prototype
- Emitted source bytes
- A soft wall-clock budget checked between pipeline stages

A configured limit is not a substitute for operating-system resource limits.
The wall-clock option is not checked inside every parser, analysis, or
reconstruction loop.

## Failure behavior

Malformed lengths and truncated data produce diagnostics and abort the affected
pipeline stage. Unknown opcodes and missing AUX words are rejected. Jump
references are validated against instruction boundaries before CFG edges are
created. The library does not intentionally continue by inventing missing
instruction words or constants.

## Safe integration

- Keep size limits appropriate for the application's workload.
- For services that process files from untrusted users, consider running the
  decompiler in a separate process with memory and CPU limits enforced by the
  operating system.
- Do not automatically execute reconstructed source. Decompilation does not
  make the resulting Luau code safe.
- Do not mutate a `Decompiler` instance's options concurrently with a
  decompilation call on that same instance.

## Reporting

Report suspected vulnerabilities privately to the project maintainer before
publishing details that could put users at risk.
