# Intermediate Representation

## Purpose

The IR separates serialized Luau bytecode from analysis and reconstruction.
`src/Bytecode/` reads the file format. `src/IR/` converts raw words into
semantic opcodes. Analysis and reconstruction operate on the IR rather than
re-decoding raw instruction words.

## Main types

### `ir::Opcode`

`ir::Opcode` is a version-independent semantic enum for the opcode mapping
currently pinned to Luau 0.636. Raw numeric opcode values are mapped in
`src/IR/InstructionDecoder.cpp`.

### `ir::Instruction`

| Field | Meaning |
|---|---|
| `opcode` | Semantic opcode. |
| `encoding` | `ABC`, `AD`, or `E` operand encoding. |
| `hasAux` | Whether the instruction consumes a following AUX word. |
| `a`, `b`, `c` | 8-bit operands from the instruction header. |
| `d` | Sign-extended 16-bit `AD` operand. |
| `e` | Sign-extended 24-bit `E` operand. |
| `aux` | Following 32-bit AUX word, or zero when absent. |
| `pc` | Word index of the instruction header in the original code stream. |
| `size` | Number of words consumed by the instruction, currently one or two. |

### `ir::Function` and `ir::Module`

Each serialized prototype becomes an `ir::Function`. The module contains the
functions and the index of the main function. Each function retains prototype
metadata, decoded instructions, and child-function indices.

## Bytecode format support

The reader accepts serialized bytecode versions 3 through 9. Versions 4
through 9 also carry a type-version byte; supported type versions are 1 through
3. Version 7 adds userdata remapping metadata and version 8 changes the table
constant encoding; version 9 introduces additional userdata-field opcodes.
The parser reads and safely skips type-info payloads but does not interpret them
or emit type annotations. Raw opcode values are mapped against the Luau 0.636
bytecode definition pinned in `tests/cmake/PinnedLuau.cmake`.

## AUX words

AUX is a second 32-bit word consumed by selected instructions. In the pinned
opcode table, these include:

`GETGLOBAL`, `SETGLOBAL`, `GETIMPORT`, `GETTABLEKS`, `SETTABLEKS`, `NAMECALL`,
`JUMPIFEQ`, `JUMPIFLE`, `JUMPIFLT`, `JUMPIFNOTEQ`, `JUMPIFNOTLE`,
`JUMPIFNOTLT`, `NEWTABLE`, `SETLIST`, `FORGLOOP`, `LOADKX`, `FASTCALL2`,
`FASTCALL2K`, `FASTCALL3`, and `JUMPXEQK*`.

`NEWCLOSURE` is followed by one `CAPTURE` instruction per captured upvalue;
those capture instructions are decoded as ordinary instructions. During
analysis, each `NEWCLOSURE` receives a closure-site record containing the target
child prototype, expected capture count, capture modes, source indices, and the
reaching SSA value for local captures. Reconstruction uses SSA phi consensus to
infer conservative upvalue names, including multi-level names propagated
through nested closures. Capture metadata is not yet a full model of mutable
lexical aliasing and lifetime.

If an AUX word is required but missing, decoding stops with `IL3002`.
Unknown raw opcode values stop decoding with `IL3001`.

## Selected operand conventions

The expression builder follows the opcode operand roles in the Luau bytecode
format, including the non-obvious store direction:

- `GETTABLE A B C`: `R[A] = R[B][R[C]]`.
- `SETTABLE A B C`: `R[B][R[C]] = R[A]`.
- `GETTABLEKS A B AUX`: `R[A] = R[B][constantString]`.
- `SETTABLEKS A B AUX`: `R[B][constantString] = R[A]`.
- `GETTABLEN A B C`: reads `R[B][C + 1]`.
- `SETTABLEN A B C`: writes `R[B][C + 1] = R[A]`.
- `NAMECALL` prepares the receiver in the call frame; the following `CALL`
  includes that implicit receiver in its argument count.
- `JUMPIFEQ` and related register comparisons take their second source register
  from the low byte of AUX.
- `JUMPXEQK*` stores a negation flag in AUX's high bit. Numeric and string forms
  store a constant index in AUX's low 24 bits.
- `SETLIST` uses A for the table, B for the first source register, C for the
  fixed value count plus one (or zero for an open-ended range), and AUX for the
  zero-based starting array offset.

## Control-flow graph

The CFG is built from instruction boundaries, not from raw word offsets alone.
Jump targets are validated against the decoded instruction map. A branch edge
is added for the target and another for the fall-through when the opcode is
conditional. `LOADB` with a nonzero skip count has one successor because its
runtime behavior skips over the intervening words unconditionally.

See [Control-flow analysis](ANALYSIS.md) for edge rules and reconstruction
behavior.
