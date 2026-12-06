# API Guide

## Main types

All public declarations are in the `insaneluau` namespace.

### `Decompiler`

`insaneluau::Decompiler` owns an `Options` value and exposes two entry points:

```cpp
Result decompileBytes(std::string_view bytes);
Result decompileFile(const std::string& path);
```

Set options before calling either method:

```cpp
insaneluau::Decompiler decompiler;
insaneluau::Options options;
options.semanticNaming = true;
decompiler.setOptions(options);
```

`Decompiler` is movable and non-copyable. Do not call `setOptions` concurrently
with a decompilation on the same instance. Separate instances have independent
state.

### `Options`

| Option | Default | Description |
|---|---:|---|
| `semanticNaming` | `true` | Use names inferred from globals/imports, constant property keys, string-key register accesses, method usage, and conservative register-copy propagation. |
| `reconstructControlFlow` | `true` | Attempt to structure basic blocks into `if`, `while`, `repeat`, and `for` statements. |
| `preserveDebugNames` | `true` | Prefer local and upvalue names stored in the bytecode debug section. |
| `validateOutputWithParser` | `false` | Parse the emitted source using Luau's parser. Requires a validation-enabled build. |
| `maxInputBytes` | 256 MiB | Maximum accepted input file or buffer size. |
| `maxStringBytes` | 64 MiB | Maximum individual serialized string length. |
| `maxStringCount` | 2,000,000 | Maximum number of entries in the string table. |
| `maxPrototypes` | 100,000 | Maximum number of prototypes in a chunk. |
| `maxInstructionsPerProto` | 10,000,000 | Maximum code words in one prototype. |
| `maxConstantsPerProto` | 1,000,000 | Maximum constants in one prototype. |
| `maxTotalConstants` | 2,000,000 | Maximum constants across all prototypes. |
| `maxTotalDebugLocals` | 2,000,000 | Maximum debug-local records across all prototypes. |
| `maxTotalChildIndices` | 2,000,000 | Maximum child-prototype references across the chunk. |
| `maxTotalInstructions` | 50,000,000 | Maximum total instruction count across the chunk. |
| `maxEmittedSourceBytes` | 128 MiB | Maximum emitted source size. The emitter stops once the cap is reached, avoiding an oversized intermediate source string. |
| `maxWallClockMs` | 30,000 | Soft time budget checked between major phases. Zero disables this check. |

A value of zero for a size/count limit is not a request for unlimited capacity;
it means that no non-empty content of that category is accepted.

### `Result`

A decompilation returns `insaneluau::Result`:

| Field | Description |
|---|---|
| `success` | `true` only when parsing, decoding, analysis, reconstruction, and requested validation finish without errors. |
| `source` | Reconstructed Luau source. It may be empty on failure. |
| `diagnostics` | Ordered warnings, errors, and fatal diagnostics. |
| `stats` | 64-bit instruction, block, loop, and constant counts, plus the prototype count. `instructionCount` counts serialized code words (including auxiliary words); `decodedInstructionCount` counts decoded instruction headers. |
| `bytecodeVersion` | Serialized bytecode/type version and main-prototype debug metadata flags. |
| `irModule` | Shared pointer to the decoded IR module when that phase completed. |
| `analysis` | Shared pointer to CFG/dominator/loop analysis when that phase completed. |

Warnings do not by themselves make `success` false. Error and fatal diagnostics
do. A structural/lexical AST validation pass is always run before emission. It
checks AST shape, identifiers, assignable targets, nested function scopes,
loop-control placement, and variadic usage. This pass is not a Luau type checker
and does not prove runtime equivalence. Optional parser validation is an
additional syntax check, not a semantic-equivalence proof.

### Diagnostics

Each `Diagnostic` contains a severity, stable code, message, optional source span,
and optional context. Iterate with:

```cpp
for (const auto& diagnostic : result.diagnostics.items()) {
    std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
}
```

Diagnostic codes are grouped by pipeline stage. Examples include `IL1001`
(empty input), `IL2004` (unsupported bytecode version), `IL3001` (unknown
opcode), `IL4006` (irreducible control flow warning), and `IL6000` (parser
validation unavailable in this build).

## CMake integration

After installing InsaneLuau:

```cmake
find_package(InsaneLuau CONFIG REQUIRED)

add_executable(my_tool main.cpp)
target_link_libraries(my_tool PRIVATE InsaneLuau::InsaneLuau)
```

If the install prefix is not in the system's normal package search paths, pass
it through `CMAKE_PREFIX_PATH` when configuring your application:

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/your/install/prefix
```

## In-memory input

`decompileBytes` accepts a `std::string_view`. The view only needs to remain
valid for the duration of the call; the parser copies data it needs into its
own chunk representation.

```cpp
const std::string bytes = loadFileIntoMemory();
const auto result = decompiler.decompileBytes(bytes);
```

## Parser validation

The library can optionally link the Luau parser at build time. Configure with
`INSANELUAU_WITH_LUAU_VALIDATION=ON`, then enable
`Options::validateOutputWithParser`. If the library was built without the parser,
validation fails with `IL6000`; it does not silently report success.
