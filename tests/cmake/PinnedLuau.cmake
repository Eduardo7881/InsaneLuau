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
