# Third-Party Notices

InsaneLuau is distributed under the MIT License. See `LICENSE`.

## Luau

- Project: [luau-lang/luau](https://github.com/luau-lang/luau)
- License: MIT
- Use: optional fixture generation and optional generated-source parser
  validation, fetched through CMake `FetchContent`.
- Revision: `0.636`, pinned in `tests/cmake/PinnedLuau.cmake`.

Luau is a build-time dependency only when the corresponding CMake options are
enabled. The core InsaneLuau library does not require Luau at runtime.
