#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Diagnostics.hpp"
#include "Options.hpp"

namespace insaneluau {
namespace bytecode {

namespace versions {
constexpr std::uint8_t kBytecodeMin    = 3;   // v3: no type byte
constexpr std::uint8_t kBytecodeMax    = 9;
constexpr std::uint8_t kTypeVersionMin = 1;
constexpr std::uint8_t kTypeVersionMax = 3;
} // namespace versions

enum class ConstantTag : std::uint8_t {
    Nil     = 0,
    Boolean = 1,
    Number  = 2,
    String  = 3,
    Import  = 4,
    Table   = 5,
    Closure = 6,
    Vector  = 7,
    TableWithConstants = 8,
    IntegerDeprecated = 9,
};

struct BytecodeVersion {
    std::uint8_t bytecode = 0;
    std::uint8_t types    = 0;   // 0 when bytecode == 3
    bool hasTypeByte() const noexcept { return bytecode >= 4; }
};

struct Constant {
    ConstantTag   tag = ConstantTag::Nil;
    bool          boolValue   = false;
    double        numberValue = 0.0;
    std::int64_t  integerValue = 0;
    std::uint32_t stringIndex = 0;      // index into Chunk::strings
    std::uint32_t importId    = 0;
    std::uint32_t protoIndex  = 0;      // index into Chunk::prototypes
    std::vector<std::uint32_t> tableKeys;
    std::vector<std::uint32_t> tableValues; // populated by TABLE_WITH_CONSTANTS
    float         vector[4] = {0, 0, 0, 0};
};

struct LocalVar {
    std::uint32_t nameIndex = 0;
    std::uint32_t startpc   = 0;
    std::uint32_t endpc     = 0;
    std::uint8_t  reg       = 0;
};

struct UpvalueDesc {
    std::uint32_t nameIndex = 0;
};

struct DebugInfo {
    bool          present         = false;
    std::uint32_t lineDefined     = 0;
    std::uint32_t debugNameIndex  = 0;
    bool          lineInfoPresent = false;
    std::uint8_t  lineGapLog2     = 0;
    std::vector<std::uint8_t>  lineInfo;      // per-instruction byte deltas
    std::vector<std::int32_t>  absLineInfo;   // absolute line intervals
    std::vector<LocalVar>      locals;
    std::vector<UpvalueDesc>   upvalues;
};

struct UserdataRemap {
    std::uint8_t  typeIndex       = 0;
    std::uint32_t nameStringIndex = 0;
};

struct Prototype {
    std::uint32_t bytecodeId   = 0;
    std::uint8_t  maxStackSize = 0;
    std::uint8_t  numParams    = 0;
    std::uint8_t  numUpvalues  = 0;
    std::uint8_t  isVararg     = 0;
    std::uint8_t  flags        = 0;
    std::uint32_t typeInfoSize = 0;

    std::vector<std::uint32_t> code;          // raw words; decoded in IR layer
    std::vector<Constant>      constants;
    std::vector<std::uint32_t> childIndices;  // indices into Chunk::prototypes
    DebugInfo                  debug;
};

struct Chunk {
    BytecodeVersion                            version;
    std::vector<std::string>                   strings;
    std::vector<UserdataRemap>                 userdataRemaps;  // tv3 only
    std::vector<std::unique_ptr<Prototype>>    prototypes;
    std::uint32_t                              mainProtoIndex = 0;

    std::uint32_t totalPrototypeCount() const;
    std::uint64_t totalInstructionCount() const;
    std::uint64_t totalStringConstantCount() const;
    std::uint64_t totalNumericConstantCount() const;

    const Prototype* main() const {
        return mainProtoIndex < prototypes.size()
                   ? prototypes[mainProtoIndex].get()
                   : nullptr;
    }
};

bool readChunk(const std::uint8_t* data,
               std::size_t        size,
               const Options&     options,
               Diagnostics&       diagnostics,
               Chunk&             out);

} // namespace bytecode
} // namespace insaneluau
