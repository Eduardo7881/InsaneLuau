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
endif()
