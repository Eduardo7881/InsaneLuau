cmake_minimum_required(VERSION 3.20)

project(InsaneLuau
    VERSION 1.0.0
    DESCRIPTION "Luau bytecode decompiler library"
    HOMEPAGE_URL "https://github.com/Eduardo7881/InsaneLuau"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(INSANELUAU_BUILD_TESTS            "Build tests"                                    ON)
option(INSANELUAU_BUILD_EXAMPLES         "Build examples"                                 ON)
option(INSANELUAU_BUILD_FUZZERS          "Build fuzz targets"                             OFF)
option(INSANELUAU_BUILD_BENCHMARKS       "Build benchmark harness"                        OFF)
option(INSANELUAU_WITH_LUAU_FIXTURES     "Fetch pinned Luau to generate test fixtures"    OFF)
option(INSANELUAU_WITH_LUAU_VALIDATION   "Enable output validation via Luau parser"       OFF)
option(INSANELUAU_BUILD_ROUNDTRIP_TEST   "Build source-to-bytecode-to-source test CLI" OFF)
option(INSANELUAU_WARNINGS_AS_ERRORS     "Treat warnings as errors"                       OFF)

set(INSANELUAU_LUAU_AVAILABLE FALSE)
if (INSANELUAU_WITH_LUAU_VALIDATION OR
    (INSANELUAU_BUILD_TESTS AND INSANELUAU_WITH_LUAU_FIXTURES) OR
    INSANELUAU_BUILD_BENCHMARKS OR
    INSANELUAU_BUILD_ROUNDTRIP_TEST)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/PinnedLuau.cmake)
endif()

add_library(InsaneLuau
    src/Bytecode/Reader.cpp
    src/IR/BranchInfo.cpp
    src/IR/InstructionDecoder.cpp
    src/Analysis/ControlFlowGraph.cpp
    src/Analysis/Dominators.cpp
    src/Analysis/SSA.cpp
    src/Analysis/LoopDetection.cpp
    src/Naming/SemanticNaming.cpp
    src/Reconstruction/ExpressionBuilder.cpp
    src/Reconstruction/ControlFlowReconstruction.cpp
    src/Output/LuauEmitter.cpp
    src/Output/OutputValidator.cpp
    src/Output/SemanticValidator.cpp
    src/Decompiler.cpp
)

add_library(InsaneLuau::InsaneLuau ALIAS InsaneLuau)

target_include_directories(InsaneLuau
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

target_compile_features(InsaneLuau PUBLIC cxx_std_17)

if (INSANELUAU_WITH_LUAU_VALIDATION)
    if (NOT TARGET Luau.Ast)
        message(FATAL_ERROR "Luau.Ast target is required for output validation")
    endif()
    target_compile_definitions(InsaneLuau PRIVATE INSANELUAU_WITH_LUAU_VALIDATION=1)
    target_link_libraries(InsaneLuau PRIVATE Luau.Ast)
endif()

if (MSVC)
    target_compile_options(InsaneLuau PRIVATE /W4)
    if (INSANELUAU_WARNINGS_AS_ERRORS)
        target_compile_options(InsaneLuau PRIVATE /WX)
    endif()
else()
    target_compile_options(InsaneLuau PRIVATE -Wall -Wextra -Wpedantic)
    if (INSANELUAU_WARNINGS_AS_ERRORS)
        target_compile_options(InsaneLuau PRIVATE -Werror)
    endif()
endif()

install(TARGETS InsaneLuau
    EXPORT InsaneLuauTargets
    ARCHIVE  DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY  DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME  DESTINATION ${CMAKE_INSTALL_BINDIR})

install(DIRECTORY include/InsaneLuau
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(FILES LICENSE THIRD_PARTY_NOTICES.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/InsaneLuau)

install(EXPORT InsaneLuauTargets
    FILE      InsaneLuauTargets.cmake
    NAMESPACE InsaneLuau::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/InsaneLuau)

configure_package_config_file(
    cmake/InsaneLuauConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/InsaneLuauConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/InsaneLuau)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/InsaneLuauConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/InsaneLuauConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/InsaneLuauConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/InsaneLuau)

if (INSANELUAU_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if (INSANELUAU_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if (INSANELUAU_BUILD_FUZZERS)
    add_executable(insaneluau_fuzz_tests tests/FuzzTests.cpp)
    target_link_libraries(insaneluau_fuzz_tests PRIVATE InsaneLuau::InsaneLuau)
    if (MSVC)
        target_compile_options(insaneluau_fuzz_tests PRIVATE /W4)
    else()
        target_compile_options(insaneluau_fuzz_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if (INSANELUAU_BUILD_TESTS)
        add_test(NAME insaneluau_fuzz_tests COMMAND insaneluau_fuzz_tests 100)
    endif()
endif()

