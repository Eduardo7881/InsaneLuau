# Pinned Luau revision used to generate test fixtures.
#
# Use the upstream Luau 0.636 release tag for reproducible fixture builds.
# Update this version deliberately and re-run the fixture tests to confirm compatibility.
#
# The library itself NEVER links against Luau. This revision is only used
# by the test fixture generator and (optionally) the output validation
# target. See THIRD_PARTY_NOTICES.md.

set(INSANELUAU_LUAU_REVISION "0.636")

message(STATUS "InsaneLuau: fetching Luau ${INSANELUAU_LUAU_REVISION} for fixtures")

include(FetchContent)

# Only the compiler library is needed to generate source fixtures. Building
# upstream Luau's CLI, full analyzer, and its own test suites adds minutes to
# every CI run without increasing InsaneLuau test coverage.
set(LUAU_BUILD_CLI OFF CACHE BOOL "Do not build upstream Luau command-line tools" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "Do not build upstream Luau test suites" FORCE)

FetchContent_Declare(
    Luau
    GIT_REPOSITORY https://github.com/luau-lang/luau.git
    GIT_TAG        ${INSANELUAU_LUAU_REVISION}
    GIT_SHALLOW    TRUE
)

set(FETCHCONTENT_QUIET OFF)
FetchContent_MakeAvailable(Luau)

if (NOT TARGET Luau.Compiler)
    message(FATAL_ERROR
        "Luau fetched but target 'Luau.Compiler' is missing. "
        "The pinned Luau revision may have changed its CMake layout. "
        "Update tests/cmake/PinnedLuau.cmake.")
endif()

set(INSANELUAU_LUAU_AVAILABLE TRUE)
