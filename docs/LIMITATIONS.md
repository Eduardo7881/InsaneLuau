# Known Limitations

InsaneLuau reconstructs source from compiled instructions. The compiler may
remove local names, fold expressions, specialize operations, reorder code, or
combine statements. As a result, the original source is not always recoverable.
The following limitations are known and should be considered before relying on
the output.

## Bytecode formats and opcodes

- The reader accepts serialized bytecode versions **3 through 9** and type
  versions **1 through 3** where applicable. This does not imply support for
  newer formats or unimplemented instruction semantics.
- The raw opcode table is pinned to **Luau 0.636**. A later compiler may add or
  change opcodes; unknown raw opcodes fail with `IL3001` instead of being
  guessed.
- Type-info sections are bounds-checked and skipped. Type annotations are not
  reconstructed.
- The `Vector` constant tag is parsed, but a complete source-level vector
  expression reconstruction is not implemented.
- Some opcode families are decoded for analysis but are not fully emitted as
  high-level source, including native-call instructions and experimental or
  newer class-related instructions. `DUPCLOSURE` is resolved through its
  closure constant when that metadata is available.

## Reconstruction

- Control-flow structuring is best-effort. Nested branches and common loop
  forms are supported, but unusual CFG shapes may produce verbose, incomplete,
  or incorrect source.
- Irreducible CFGs produce an `IL4006` warning. The structurer now attempts a
  guarded block-dispatcher (`while` + block-state branches) only when SSA proves
  that there are no path-dependent phi values and the function avoids deferred
  calls, table/metamethod operations, closures, and VM loop opcodes. That narrow
  subset is covered by a synthetic CFG test. If any safety condition fails, the
  decompiler retains the conservative linear fallback; those cases are not
  guaranteed to preserve the original program's behavior.
- Numeric and generic `for` reconstruction assumes the standard register
  layouts emitted by Luau. Hand-authored or unfamiliar layouts may need manual
  correction. Initial, limit, step, and iterator expressions can be represented
  by register-derived names rather than the most natural source expression.
- `DUPTABLE` reconstructs supported nil, boolean, number, integer, and string
  fields from constant templates. Unsupported constant kinds are omitted with
  a diagnostic, and unusual table mutation patterns still require review.
- `SETLIST` with a known fixed count is reconstructed. The open-ended form
  (`C == 0`) can be folded when the table remains a literal and the immediately
  preceding open-result producer is a call, method call, or vararg expression;
  other open forms remain explicit/unfolded with a diagnostic.
- Fixed-result `CALL` and `GETVARARGS` register windows are represented in SSA,
  and the source builder emits the final multret expression in assignment,
  argument, return, and supported table-tail positions. Open result counts are
  inherently dynamic; SSA tracks the known base register rather than inventing
  a fixed result range. Complex control-flow joins around open results still
  require compiler-generated coverage and manual review.
- Constant folding is limited to operations whose result can be represented
  safely by the current AST literal types. Exact 64-bit `IntegerExpr` arithmetic
  is deliberately left unfolded rather than coerced to `double` and rounded.
- `NEWCLOSURE` child prototypes are represented. Analysis records each
  `CAPTURE` mode (`VAL`, `REF`, `UPVAL`), source register/upvalue, and reaching
  SSA value, and warns about incomplete or invalid capture sequences. Upvalue
  names can be inferred through SSA phi nodes and nested closures when all
  incoming paths agree. This metadata and naming analysis do not yet synthesize
  a complete lexical alias/lifetime model for every captured mutable register;
  closure-heavy output should be checked with the optional runtime-equivalence
  suite. Optimized closure variants still need compiler-generated coverage.
- `GETVARARGS` is represented as a vararg expression; exact register-count
  semantics are not fully modeled.
- Not every register write becomes a named local declaration. The builder often
  substitutes expressions directly, which can produce compact source but may
  also duplicate or inline expressions.

## Names

- Debug local and upvalue names are preferred when present and enabled.
- Semantic naming uses observable information such as global/import names,
  constant property keys, string keys held in registers, method names, and
  conservative move propagation. Conflicting hints from register reuse are
  discarded. It cannot reliably infer runtime types or the intent of an
  arbitrary value.
- Closure upvalue hints use SSA reaching definitions and phi consensus; a name
  is accepted only when incoming paths agree. Register reuse and ambiguous
  capture lifetimes can still prevent confident recovery.
- When no evidence exists, the library uses neutral readable names such as
  `value`, `result`, `object`, or `argument`. These names are placeholders, not
  recovered identifiers.
- Register lifetimes and reuse are approximated. In functions with heavy
  register reuse, one readable name may not correspond to one original local.

## Output validation and formatting

- Structural AST validation runs before every emission. It checks identifier
  validity, required AST children, assignable targets, duplicate declarations/
  parameters, `break`/`continue` scope, variadic scope, and legal placement of
  multiple-return expressions (only the final expression of an expanding list
  may be multret). A separate lexical audit warns about unresolved local names.
  Neither check proves runtime equivalence or performs full type checking.
- Parser validation is optional and requires a build configured with
  `INSANELUAU_WITH_LUAU_VALIDATION=ON`.
- The emitter handles byte-safe string escaping, Luau reserved property names,
  operator associativity, and unary/exponent precedence. Expressions and table
  constructors with several fields are emitted across multiple lines, but
  very long calls and expressions may still be hard to read.
- A successful decompilation means the input passed the implemented pipeline;
  it does not prove that the emitted source is semantically equivalent to the
  original program.

## Performance

- `maxWallClockMs` is checked between major pipeline stages, not inside every
  individual loop. It is a soft time budget, not a hard deadline.
- Collection limits are checked while parsing to bound aggregate allocations;
  the input-size limit is still the outer bound on serialized data. The emitted
  source limit is enforced during writing, not only after generation.
- Input and collection sizes are capped through `Options`, but a valid input
  near those caps can still consume significant CPU time and memory.

## Tests

- Offline tests use hand-crafted bytecode to cover the reader, opcode mapping,
  CFG analysis, reconstruction, emitter, naming, malformed-input handling,
  closure capture-name propagation, nested loops, loop-header side effects,
  irreducible dispatcher guards, SSA phi/live-in edges, multiple returns,
  integer-precision safety, boolean short-circuit preservation, and AST
  validation. The AddressSanitizer/UBSan suite is also run in CI/development
  builds to catch memory-safety defects in analysis passes.
- Compiler-generated fixture tests require
  `INSANELUAU_WITH_LUAU_FIXTURES=ON` and network access to fetch Luau 0.636.
  Runtime equivalence cases are available when
  `INSANELUAU_BUILD_ROUNDTRIP_TEST=ON` and both Luau VM/compiler targets build;
  they have not been executed in offline environments where the pinned source
  cannot be fetched. The corpus compares primitive return values and includes
  side-effect-order and loop-control cases, but it does not compare arbitrary
  heap graphs, metatable state, coroutine schedules, or external I/O traces.
- Golden tests compare only when a matching file exists in
  `tests/fixtures/golden/`. This repository currently ships without generated
  compiler-output baselines; set `INSANELUAU_UPDATE_GOLDEN=1` while running the
  regression test to create them intentionally. Golden matches still do not
  establish semantic equivalence for every Luau program.
