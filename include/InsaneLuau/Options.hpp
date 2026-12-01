#pragma once

#include <cstddef>
#include <cstdint>

namespace insaneluau {

struct Options {
    // Reconstruction behaviour.
    bool semanticNaming = true;
    bool reconstructControlFlow = true;
    bool preserveDebugNames = true;
    bool validateOutputWithParser = false;

    // Input and output limits. Set maxWallClockMs to zero to disable the
    // phase-boundary time budget.
    std::size_t maxInputBytes = 256ull * 1024 * 1024;
    std::size_t maxStringBytes = 64ull * 1024 * 1024;
    std::size_t maxStringCount = 2'000'000;
    std::size_t maxPrototypes = 100'000;
    std::size_t maxInstructionsPerProto = 10'000'000;
    std::size_t maxConstantsPerProto = 1'000'000;
    std::size_t maxTotalConstants = 2'000'000;
    std::size_t maxTotalDebugLocals = 2'000'000;
    std::size_t maxTotalChildIndices = 2'000'000;
    std::size_t maxTotalInstructions = 50'000'000;
    std::size_t maxEmittedSourceBytes = 128ull * 1024 * 1024;
    std::uint32_t maxWallClockMs = 30'000;
};

} // namespace insaneluau
