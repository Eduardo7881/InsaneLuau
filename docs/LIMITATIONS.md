# Known Limitations

InsaneLuau reconstructs source from compiled instructions. The compiler may
remove local names, fold expressions, specialize operations, reorder code, or
combine statements. As a result, the original source is not always recoverable.
The following limitations are known and should be considered before relying on
the output.

## Bytecode formats and opcodes

- The reader accepts serialized bytecode versions **3 through 6** and type
  versions **1 through 3** where applicable.
- The raw opcode table is pinned to **Luau 0.636**. A later compiler may add or
  change opcodes; unknown raw opcodes fail with `IL3001` instead of being
  guessed.
- Type-info sections are bounds-checked and skipped. Type annotations are not
  reconstructed.
- The `Vector` constant tag is parsed, but a complete source-level vector
  expression reconstruction is not implemented.
- Some opcode families are decoded for analysis but are not fully emitted as
  high-level source, including `DUPCLOSURE`, native-call instructions, and
  several fastcall details.

## Reconstruction

- Control-flow structuring is best-effort. Nested branches and common loop
  forms are supported, but unusual CFG shapes may produce verbose, incomplete,
  or incorrect source.
- Irreducible CFGs produce an `IL4006` warning. The fallback is linear and is
  not guaranteed to preserve the original program's behavior.
- Numeric and generic `for` reconstruction assumes the standard register
  layouts emitted by Luau. Hand-authored or unfamiliar layouts may need manual
  correction. Initial, limit, step, and iterator expressions can be represented
  by register-derived names rather than the most natural source expression.
- `DUPTABLE` templates are represented as an empty table. Later stores may
  repopulate fields, but constant template details are not fully recreated.
- `SETLIST` with a known fixed count is reconstructed. The open-ended/multiple-
  return form (`C == 0`) is not expanded because its runtime result count is
  unknown from that instruction alone.
- Multiple-return call behavior is only partially modeled. Complex assignments
  involving several return values may not match the original exactly.
- Closure creation is represented when child prototypes are available, but
  capture behavior and all closure optimization variants are not fully
  reconstructed.
- `GETVARARGS` is represented as a vararg expression; exact register-count
  semantics are not fully modeled.
- Not every register write becomes a named local declaration. The builder often
  substitutes expressions directly, which can produce compact source but may
  also duplicate or inline expressions.

## Names

- Debug local and upvalue names are preferred when present and enabled.
- Semantic naming uses observable information such as global names, property
  keys, and method names. It cannot reliably infer runtime types or the intent
  of an arbitrary value.
- When no evidence exists, the library uses neutral readable names such as
  `value`, `result`, `object`, or `argument`. These names are placeholders, not
  recovered identifiers.
- Register lifetimes and reuse are approximated. In functions with heavy
  register reuse, one readable name may not correspond to one original local.

## Output validation and formatting

- Parser validation is optional and requires a build configured with
  `INSANELUAU_WITH_LUAU_VALIDATION=ON`.
- The emitter handles common string escapes and keeps expressions on one line.
  Very long expressions may be difficult to read.
- A successful decompilation means the input passed the implemented pipeline;
  it does not prove that the emitted source is semantically equivalent to the
  original program.

## Performance

- `maxWallClockMs` is checked between major pipeline stages, not inside every
  individual loop. It is a soft time budget, not a hard deadline.
- Collection limits are checked while parsing to bound aggregate allocations;
  the input-size limit is still the outer bound on serialized data.
- Input and collection sizes are capped through `Options`, but a valid input
  near those caps can still consume significant CPU time and memory.

## Tests

- Offline tests use hand-crafted bytecode to cover the reader, opcode mapping,
  CFG analysis, reconstruction, emitter, naming, and malformed-input handling.
- Compiler-generated fixture tests require
  `INSANELUAU_WITH_LUAU_FIXTURES=ON` and network access to fetch Luau 0.636.
- Golden tests compare only when a matching file exists in
  `tests/fixtures/golden/`. This repository currently ships without generated
  compiler-output baselines; set `INSANELUAU_UPDATE_GOLDEN=1` while running the
  regression test to create them intentionally. Golden matches still do not
  establish semantic equivalence for every Luau program.
