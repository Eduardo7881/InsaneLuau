# Contributing

Thanks for helping improve InsaneLuau. Changes to bytecode decoding and source
reconstruction should be accompanied by focused tests.

## Before opening a change

1. Build with warnings enabled.
2. Run the offline test suite.
3. When network access is available, run the Luau-generated fixture suite.
4. Update the relevant documentation when behavior, opcode support, or options
   change.

## Build and test

```sh
cmake -S . -B build \
  -DINSANELUAU_BUILD_TESTS=ON \
  -DINSANELUAU_WARNINGS_AS_ERRORS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

For bytecode fixture tests, use a separate build directory with
`-DINSANELUAU_WITH_LUAU_FIXTURES=ON`.

## Bytecode changes

- Keep raw opcode numbers in `src/IR/InstructionDecoder.cpp` only.
- Verify operand meanings and AUX behavior against the pinned Luau bytecode
  definition before changing the decoder or expression builder.
- Add hand-crafted tests for operand direction, indices, and edge cases.
- If the upstream bytecode revision changes, update the revision pin and
  re-check every opcode mapping.

## Style

- Keep implementation code in C++17.
- Use the `insaneluau` namespace and the public include prefix
  `InsaneLuau/`.
- Avoid adding runtime dependencies to the core library without a strong
  reason.
- Do not claim semantic equivalence unless a test actually demonstrates it.
