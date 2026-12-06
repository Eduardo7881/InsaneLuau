# InsaneLuau

**InsaneLuau** is a C++17 library and command-line example for turning serialized
Luau bytecode (`.luac`) into readable Luau source code. It focuses on recovering
useful expressions, control-flow constructs, and meaningful identifiers rather
than printing a stream of anonymous registers such as `v0`, `v1`, and `v100`.

The output is a reconstruction, not a recovery of the original source file.
Compiler optimizations remove information, and some bytecode instructions do
not contain enough information to recreate the exact source-level construct.

## Features

- Reads serialized Luau bytecode versions **3 through 9** and type-info versions
  **1 through 3** (where a type-version byte is present).
- Decodes the opcode set mapped from the Luau **0.636** bytecode definition, including the v9 userdata-field instruction family.
- Builds an intermediate representation, control-flow graph, dominator tree,
  natural-loop analysis, and register SSA with dominance-frontier phi nodes.
- Uses SSA reaching definitions to resolve contextual names across branch joins
  and infer closure upvalue names only when all incoming paths agree.
- Records closure capture modes (`VAL`, `REF`, `UPVAL`) and `FASTCALL` fallback
  sequences for diagnostics and reconstruction.
- Reconstructs common expressions, global/property access, calls, fixed and
  multiple returns, table literals (including constant-backed tables),
  conditionals, and common loop forms on a best-effort basis.
- Attempts a guarded block dispatcher for a narrow safe subset of irreducible
  control flow; unsupported cases retain a conservative fallback.
- Uses debug local/upvalue names when available, plus semantic hints from globals,
  imports, constant property keys, string-key register accesses, method calls, and
  conservative MOVE propagation when debug information is missing.
- Infers closure upvalue names from `CAPTURE` metadata and propagates those hints
  through nested closure chains; ambiguous or branch-dependent hints are omitted.
- Reconstructs nested natural loops and preserves work performed in loop headers
  and latches, including calls that must execute on every iteration.
- Simplifies constant numeric, boolean, string, and comparison expressions while
  preserving short-circuit behavior and avoiding lossy folding of 64-bit integers.
- Runs structural/lexical AST validation before emission, checking identifier
  validity, assignable targets, loop-control scope, variadic scope, and nested
  function bodies. This does not prove runtime equivalence.
- Emits escaped, consistently indented Luau source while preserving operator
  associativity and unary/exponent precedence.
- Enforces the generated-source size cap while emitting, rather than after an
  unbounded temporary string has already been allocated.
- Offers configurable input, instruction, string, output, and phase-boundary
  time limits; reports prototype, instruction, CFG, loop, and constant stats.
- Has no runtime dependency on Luau and does not execute the input bytecode.

## Requirements

- CMake 3.20 or newer
- A C++17 compiler (GCC, Clang, or MSVC)

The core library has no third-party runtime dependency.

## Build

```sh
cmake -S . -B build \
  -DINSANELUAU_BUILD_TESTS=ON \
  -DINSANELUAU_BUILD_EXAMPLES=ON
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

The default configuration is offline-friendly. It builds the unit tests that
use hand-crafted bytecode and does not download Luau. Fixture-based tests that
need compiled `.luac` inputs are intentionally disabled unless requested.

### Tests using real compiler output

Set `INSANELUAU_WITH_LUAU_FIXTURES=ON` to fetch the pinned Luau 0.636 source,
build the fixture generator, and run fixture-based bytecode, integration, and
golden-output tests:

```sh
cmake -S . -B build-fixtures \
  -DINSANELUAU_WITH_LUAU_FIXTURES=ON \
  -DINSANELUAU_BUILD_TESTS=ON
cmake --build build-fixtures --config Release
ctest --test-dir build-fixtures --output-on-failure
```

This option requires network access on the first configure. The version pin is
kept in `tests/cmake/PinnedLuau.cmake`.

### Runtime equivalence tests

Set `INSANELUAU_BUILD_ROUNDTRIP_TEST=ON` to build an optional test harness when
Luau VM and compiler targets are available. It compiles sample Luau programs,
decompiles and recompiles the output, then compares primitive return values and
selected side-effect/loop cases in isolated VM states. The harness is not part
of the offline default and does not prove equivalence for arbitrary programs.

### Optional parser validation

To validate emitted source with the official Luau parser, configure the library
with:

```sh
cmake -S . -B build-validated \
  -DINSANELUAU_WITH_LUAU_VALIDATION=ON
cmake --build build-validated --config Release
```

This also fetches the pinned Luau source. Enabling
`Options::validateOutputWithParser` in a build without parser support returns
`IL6000` instead of silently claiming validation succeeded.

## Command-line example

The `insaneluau_file_decompiler` example reads a bytecode file and writes the
reconstructed source to standard output:

```sh
./build/examples/insaneluau_file_decompiler script.luac
```

Write the result to a file:

```sh
./build/examples/insaneluau_file_decompiler script.luac -o script.luau
```

Read from standard input, inspect detailed statistics, or set resource limits:

```sh
cat script.luac | ./build/examples/insaneluau_file_decompiler - --stats
./build/examples/insaneluau_file_decompiler script.luac \
  --max-input-bytes 67108864 --max-output-bytes 33554432 --max-time-ms 10000
```

Use `--help` to see all available flags. The `--validate` flag only works
when the library was built with `INSANELUAU_WITH_LUAU_VALIDATION=ON`.

## Library usage

```cpp
#include <InsaneLuau/Decompiler.hpp>

#include <iostream>

int main() {
    insaneluau::Decompiler decompiler;

    insaneluau::Options options;
    options.semanticNaming = true;
    options.reconstructControlFlow = true;
    options.preserveDebugNames = true;
    decompiler.setOptions(options);

    const insaneluau::Result result = decompiler.decompileFile("script.luac");
    if (!result.success) {
        for (const auto& diagnostic : result.diagnostics.items()) {
            std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        }
        return 1;
    }

    std::cout << result.source;
    return 0;
}
```

See [the API guide](docs/API.md) for options, diagnostics, installation, and a
CMake consumer example.

## Install

```sh
cmake --install build --prefix /your/install/prefix
```

A CMake consumer can then use `find_package(InsaneLuau CONFIG REQUIRED)` and link
against `InsaneLuau::InsaneLuau`.

## Documentation

- [API guide](docs/API.md)
- [IR and bytecode decoding](docs/IR.md)
- [Control-flow analysis](docs/ANALYSIS.md)
- [Known limitations](docs/LIMITATIONS.md)
- [Security notes](docs/SECURITY.md)
- [Contributing](CONTRIBUTING.md)
- [Third-party notices](THIRD_PARTY_NOTICES.md)

## Project layout

```text
include/InsaneLuau/   Public C++ headers
src/                  Parser, IR, analysis, reconstruction, emitter
examples/             Small API and command-line examples
tests/                Offline tests and optional compiler-generated fixtures
docs/                 Technical documentation
cmake/                CMake package configuration template
```

## Scope and safety

InsaneLuau is a bytecode inspection and source reconstruction library. It does
not execute bytecode, attach to a process, inject code, or communicate with
Roblox services. The emitted source should be reviewed before being used in
another tool or environment.

## License

MIT. See [LICENSE](LICENSE).
