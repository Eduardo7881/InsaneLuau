add_executable(insaneluau_basic basic.cpp)
target_link_libraries(insaneluau_basic PRIVATE InsaneLuau::InsaneLuau)

add_executable(insaneluau_file_decompiler file_decompiler.cpp)
target_link_libraries(insaneluau_file_decompiler PRIVATE InsaneLuau::InsaneLuau)

if (MSVC)
    target_compile_options(insaneluau_basic           PRIVATE /W4)
    target_compile_options(insaneluau_file_decompiler PRIVATE /W4)
else()
    target_compile_options(insaneluau_basic           PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(insaneluau_file_decompiler PRIVATE -Wall -Wextra -Wpedantic)
endif()

if (INSANELUAU_BUILD_TESTS)
    add_test(
        NAME insaneluau_cli_help
        COMMAND insaneluau_file_decompiler --help)
    add_test(
        NAME insaneluau_cli_version
        COMMAND insaneluau_file_decompiler --version)
endif()


if (INSANELUAU_BUILD_ROUNDTRIP_TEST)
    if (NOT TARGET Luau.Compiler)
        message(FATAL_ERROR "Luau.Compiler is required for the round-trip test CLI")
    endif()

    add_executable(insaneluau_roundtrip test.cpp)

target_link_libraries(insaneluau_roundtrip
    PRIVATE
        InsaneLuau::InsaneLuau
        Luau.Compiler
)

set_target_properties(insaneluau_roundtrip PROPERTIES
    OUTPUT_NAME "test"
)

if (MSVC)
    target_compile_options(insaneluau_roundtrip PRIVATE /W4)
else()
    target_compile_options(insaneluau_roundtrip PRIVATE -Wall -Wextra -Wpedantic)
endif()
endif()
