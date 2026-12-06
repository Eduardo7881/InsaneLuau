# Control-Flow Analysis

## Pipeline

For each function, InsaneLuau:

1. Decodes instructions and records their word offsets and sizes.
2. Splits the instruction stream into basic blocks at branch targets and
   fall-through boundaries.
3. Builds predecessor and successor edges.
4. Computes reachability, dominators, and post-dominators.
5. Detects natural loops and checks whether the graph is reducible.
6. Uses the resulting regions to attempt structured Luau reconstruction.

The analysis data is returned in `Result::analysis` when the corresponding
pipeline stage succeeds.

## Jump and successor rules

Offsets are word offsets relative to the instruction header. The decoder
tracks AUX as part of the instruction size, so fall-through begins at
`pc + size`.

| Opcode family | Edge behavior | Target calculation |
|---|---|---|
| `JUMP`, `JUMPBACK` | Unconditional | `pc + D + 1` |
| `JUMPX` | Unconditional | `pc + E + 1` |
| `JUMPIF`, `JUMPIFNOT`, register comparisons, `JUMPXEQK*` | Conditional | `pc + D + 1`, plus `pc + size` |
| `FORNPREP`, `FORGPREP*` | Unconditional | `pc + D + 1` |
| `FORNLOOP`, `FORGLOOP` | Conditional | `pc + D + 1`, plus `pc + size` |
| `FASTCALL` family | Fast path and fallback path | `pc + C + 2`, plus `pc + size` |
| `LOADB` with `C != 0` | Unconditional skip | `pc + C + 1` |
| `RETURN` | No successor | None |
| Other instructions | Fall through | `pc + size` |

For branches that carry AUX, the target calculation still uses the decoded D
operand. AUX is decoded separately for the comparison register or constant.

## Special cases

### `LOADB` skip

`LOADB` writes a boolean to A. When C is nonzero, execution advances over the
next C words. There is no alternate branch edge, so the skipped instructions
are treated as unreachable unless another edge reaches them.

### Numeric and generic loops

`FORNPREP` and `FORGPREP*` jump forward to the loop tail. `FORNLOOP` and
`FORGLOOP` perform the iteration test and jump back to the body when another
iteration is required. The common register layouts are:

- Numeric loop: `[limit, step, index, variable]`.
- Generic loop: `[generator, state, index, variables...]`.

The structurer uses these layouts to generate a best-effort `for` header.
Natural loops are recursively inserted into their parent loop bodies, so nested
loops can remain nested instead of being flattened into a list of blocks. For
while-style loops, instructions in the condition/header block are emitted in
bytecode order inside `while true`, followed by an exit guard. This preserves
header-side effects that must run on every iteration. Latch instructions are
also retained for `repeat` and loop bodies. Unusual CFG shapes and loop layouts
still require manual review; see [Known limitations](LIMITATIONS.md).

### `FASTCALL`

FASTCALL opcodes describe an optimized call path and a normal fallback path.
The CFG records the fast edge at `pc + C + 2` and the fallback edge at
`pc + size`. Using the decoded instruction size is important for FASTCALL2,
FASTCALL2K, and FASTCALL3, which each carry an AUX word. The current source
reconstruction does not yet fully collapse every FASTCALL shape into one
canonical call expression.
Generated output for scripts that rely heavily on builtin fastcall sequences
should be reviewed.

## Reducibility

Natural loops are identified from back edges whose headers dominate their
latches. The analysis reports irreducible functions with warning `IL4006`.
For a restricted safe subset, the structurer emits a block-state dispatcher.
It requires SSA to show no path-dependent phi uses and excludes bytecode whose
expression representation could defer calls, metamethod operations, closures,
or VM for-loop state. When these checks fail, reconstruction remains linear;
that fallback is not guaranteed to preserve behavior.

## Diagnostics

| Code | Meaning |
|---|---|
| `IL4002` | Jump target is outside the function's code range. |
| `IL4003` | Jump target is not an instruction boundary. |
| `IL4004` | An instruction is not covered by a basic block. |
| `IL4005` | One or more basic blocks are unreachable (warning). |
| `IL4006` | The function has irreducible control flow (warning). |
