#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "Diagnostics.hpp"
#include "Analysis.hpp"
#include "IR.hpp"

namespace insaneluau {

struct Result {
    struct Stats {
        std::uint32_t prototypeCount        = 0;
        std::uint64_t instructionCount      = 0;
        std::uint64_t decodedInstructionCount = 0;
        std::uint64_t basicBlockCount = 0;
        std::uint64_t naturalLoopCount = 0;
        std::uint64_t unreachableBlockCount = 0;
        std::uint64_t stringConstantCount   = 0;
        std::uint64_t numericConstantCount  = 0;
    };

    struct BytecodeVersionInfo {
        std::uint8_t major         = 0;
        std::uint8_t minor         = 0;
        bool         hasTypes      = false;
        bool         hasLineInfo   = false;
        bool         hasDebugInfo  = false;
    };

    bool                        success = false;
    std::string                 source;
    Diagnostics                 diagnostics;
    Stats                       stats;
    BytecodeVersionInfo         bytecodeVersion;
    std::shared_ptr<ir::Module> irModule;
    std::shared_ptr<ir::ModuleAnalysis> analysis;
};

} // namespace insaneluau
