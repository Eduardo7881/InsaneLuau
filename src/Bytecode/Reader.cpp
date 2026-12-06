#include "InsaneLuau/Bytecode.hpp"

#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace insaneluau {
namespace bytecode {

namespace {

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size,
           const Options& options, Diagnostics& diagnostics)
        : data_(data), size_(size), pos_(0),
          options_(options), diagnostics_(diagnostics) {}

    bool readU8(std::uint8_t& out) {
        if (!require(1)) return false;
        out = data_[pos_++];
        return true;
    }

    bool readU32(std::uint32_t& out) {
        if (!require(4)) return false;
        out = static_cast<std::uint32_t>(data_[pos_])
            | (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8)
            | (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16)
            | (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    bool readI32(std::int32_t& out) {
        std::uint32_t u;
        if (!readU32(u)) return false;
        std::memcpy(&out, &u, 4);
        return true;
    }

    bool readF32(float& out) {
        std::uint32_t u;
        if (!readU32(u)) return false;
        std::memcpy(&out, &u, 4);
        return true;
    }

    bool readI64(std::int64_t& out) {
        if (!require(8)) return false;
        std::uint64_t bits = 0;
        for (int i = 0; i < 8; ++i) {
            bits |= static_cast<std::uint64_t>(data_[pos_ + static_cast<std::size_t>(i)])
                    << (8 * i);
        }
        std::memcpy(&out, &bits, 8);
        pos_ += 8;
        return true;
    }

    bool readF64(double& out) {
        if (!require(8)) return false;
        std::uint64_t u = 0;
        for (int i = 0; i < 8; ++i) {
            u |= static_cast<std::uint64_t>(data_[pos_ + static_cast<std::size_t>(i)])
                 << (8 * i);
        }
        std::memcpy(&out, &u, 8);
        pos_ += 8;
        return true;
    }

    bool readVarInt(std::uint32_t& out) {
        out = 0;
        for (int i = 0; i < 5; ++i) {
            std::uint8_t b;
            if (!readU8(b)) return false;
            const std::uint32_t chunk = b & 0x7F;
            if (i == 4 && chunk > 0x0F) {
                diagnostics_.error("IL2010",
                    "Varint overflows 32 bits at offset " + std::to_string(pos_));
                return false;
            }
            out |= chunk << (7 * i);
            if ((b & 0x80) == 0) return true;
        }
        diagnostics_.error("IL2010",
            "Varint has no terminator within 5 bytes at offset " +
            std::to_string(pos_));
        return false;
    }

    // Length-prefixed byte string, used only for the string table itself.
    bool readStringTableEntry(std::string& out) {
        std::uint32_t len;
        if (!readVarInt(len)) return false;
        if (len > options_.maxStringBytes) {
            diagnostics_.error("IL2011",
                "String length " + std::to_string(len) +
                " exceeds limit " + std::to_string(options_.maxStringBytes));
            return false;
        }
        if (!require(len)) return false;
        out.assign(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return true;
    }

    /*
    bool readStringRef(const Chunk& chunk, std::uint32_t& out) {
        if (!readVarInt(out)) return false;
        if (out >= chunk.strings.size()) {
            diagnostics_.error("IL2012",
                "String reference " + std::to_string(out) +
                " out of bounds (string table size " +
                std::to_string(chunk.strings.size()) + ")");
            return false;
        }
        return true;
    }
    */

    bool readStringRef(const Chunk& chunk, std::uint32_t& out) {
        std::uint32_t encodedIndex = 0;

        if (!readVarInt(encodedIndex))
            return false;

        // Index 0 represents a missing string reference.
        if (encodedIndex == 0) {
            out = std::numeric_limits<std::uint32_t>::max();
            return true;
        }

        // Luau string table indices are 1-based.
        if (encodedIndex > chunk.strings.size()) {
            diagnostics_.error("IL2012",
                "String reference " + std::to_string(encodedIndex) +
                " out of bounds (string table size " +
                std::to_string(chunk.strings.size()) + ")");
            return false;
        }

        // Convert to InsaneLuau's internal 0-based indexing.
        out = encodedIndex - 1;
        return true;
    }

    bool skip(std::size_t count) {
        if (!require(count)) return false;
        pos_ += count;
        return true;
    }

    std::size_t position() const noexcept { return pos_; }
    std::size_t remaining() const noexcept { return size_ - pos_; }
    bool atEnd() const noexcept { return pos_ >= size_; }

private:
    bool require(std::size_t n) {
        if (n > size_ - pos_) {
            diagnostics_.error("IL2001",
                "Unexpected end of bytecode (need " + std::to_string(n) +
                " bytes at offset " + std::to_string(pos_) +
                ", only " + std::to_string(size_ - pos_) + " remaining)");
            return false;
        }
        return true;
    }

    const std::uint8_t* data_;
    std::size_t         size_;
    std::size_t         pos_;
    const Options&      options_;
    Diagnostics&        diagnostics_;
};

bool parsePrototype(Reader& r, const Chunk& chunk, const Options& options,
                    Diagnostics& diag, std::uint32_t index,
                    std::size_t& totalConstants,
                    std::size_t& totalDebugLocals,
                    std::size_t& totalChildIndices,
                    std::unique_ptr<Prototype>& out) {
    auto p = std::make_unique<Prototype>();
    p->bytecodeId = index;

    if (!r.readU8(p->maxStackSize)) return false;
    if (!r.readU8(p->numParams))    return false;
    if (!r.readU8(p->numUpvalues))  return false;
    if (!r.readU8(p->isVararg))     return false;
    if (p->numParams > p->maxStackSize || p->isVararg > 1) {
        diag.error("IL2052",
            "Invalid function header in prototype " + std::to_string(index) +
            " (parameter count or vararg flag)");
        return false;
    }

    const auto& version = chunk.version;

    if (version.hasTypeByte()) {
        if (!r.readU8(p->flags)) return false;

        // Typeinfo: tv1/tv2/tv3 all use a varint size followed by that many
        // bytes. We do not interpret the payload yet for reconstruction; we skip it
        // safely with bounds checks.
        std::uint32_t typeSize = 0;
        if (!r.readVarInt(typeSize)) return false;
        if (typeSize > options.maxInputBytes) {
            diag.error("IL2022",
                "Type info size " + std::to_string(typeSize) +
                " exceeds configured input limit");
            return false;
        }
        p->typeInfoSize = typeSize;
        if (!r.skip(typeSize)) return false;
    }

    // Code
    std::uint32_t codeSize = 0;
    if (!r.readVarInt(codeSize)) return false;
    if (codeSize > options.maxInstructionsPerProto) {
        diag.error("IL2021",
            "Instruction count " + std::to_string(codeSize) +
            " exceeds limit " + std::to_string(options.maxInstructionsPerProto));
        return false;
    }
    if (codeSize > r.remaining() / sizeof(std::uint32_t)) {
        diag.error("IL2045",
            "Declared code section cannot fit in the remaining bytecode data");
        return false;
    }
    p->code.resize(codeSize);
    for (std::uint32_t i = 0; i < codeSize; ++i) {
        if (!r.readU32(p->code[i])) return false;
    }

    // Constants
    std::uint32_t constSize = 0;
    if (!r.readVarInt(constSize)) return false;
    if (constSize > options.maxConstantsPerProto) {
        diag.error("IL2023",
            "Constant count " + std::to_string(constSize) +
            " exceeds per-prototype limit " +
            std::to_string(options.maxConstantsPerProto));
        return false;
    }
    if (constSize > options.maxTotalConstants - totalConstants) {
        diag.error("IL2038",
            "Total constant count exceeds configured limit " +
            std::to_string(options.maxTotalConstants));
        return false;
    }
    if (constSize > r.remaining()) {
        diag.error("IL2045",
            "Declared constant records cannot fit in the remaining bytecode data");
        return false;
    }
    totalConstants += constSize;
    p->constants.resize(constSize);
    for (std::uint32_t i = 0; i < constSize; ++i) {
        std::uint8_t tagByte = 0;
        if (!r.readU8(tagByte)) return false;
        auto& c = p->constants[i];
        c.tag = static_cast<ConstantTag>(tagByte);

        switch (c.tag) {
        case ConstantTag::Nil:
            break;
        case ConstantTag::Boolean: {
            std::uint8_t b = 0;
            if (!r.readU8(b)) return false;
            if (b > 1) {
                diag.error("IL2054",
                    "Boolean constant has invalid encoded value " +
                    std::to_string(b) + " in prototype " + std::to_string(index));
                return false;
            }
            c.boolValue = (b != 0);
            break;
        }
        case ConstantTag::Number:
            if (!r.readF64(c.numberValue)) return false;
            break;
        case ConstantTag::IntegerDeprecated:
            if (version.bytecode != 8) {
                diag.error("IL2055", "Integer constant tag is only valid in bytecode version 8");
                return false;
            }
            if (!r.readI64(c.integerValue)) return false;
            break;
        case ConstantTag::Vector:
            for (int j = 0; j < 4; ++j) {
                if (!r.readF32(c.vector[j])) return false;
            }
            break;
        case ConstantTag::String:
            if (!r.readStringRef(chunk, c.stringIndex)) return false;
            break;
        case ConstantTag::Import:
            if (!r.readU32(c.importId)) return false;
            break;
        case ConstantTag::Table: {
            std::uint32_t keyCount = 0;
            if (!r.readVarInt(keyCount)) return false;
            if (keyCount > constSize) {
                diag.error("IL2031",
                    "Table constant key count " + std::to_string(keyCount) +
                    " exceeds constant pool size " + std::to_string(constSize));
                return false;
            }
            if (keyCount > r.remaining()) {
                diag.error("IL2045",
                    "Declared table-template keys cannot fit in the remaining bytecode data");
                return false;
            }
            c.tableKeys.resize(keyCount);
            for (std::uint32_t j = 0; j < keyCount; ++j) {
                if (!r.readVarInt(c.tableKeys[j])) return false;
                if (c.tableKeys[j] >= constSize) {
                    diag.error("IL2051",
                        "Table-template key constant index " +
                        std::to_string(c.tableKeys[j]) +
                        " is out of bounds in prototype " + std::to_string(index));
                    return false;
                }
            }
            break;
        }
        case ConstantTag::TableWithConstants: {
            if (version.bytecode < 7) {
                diag.error("IL2056", "TABLE_WITH_CONSTANTS requires bytecode version 7 or newer");
                return false;
            }
            std::uint32_t entryCount = 0;
            if (!r.readVarInt(entryCount)) return false;
            if (entryCount > constSize || entryCount > r.remaining() / 5) {
                diag.error("IL2057",
                    "TABLE_WITH_CONSTANTS entry count cannot fit in the constant pool or input");
                return false;
            }
            c.tableKeys.resize(entryCount);
            c.tableValues.resize(entryCount);
            for (std::uint32_t j = 0; j < entryCount; ++j) {
                if (!r.readVarInt(c.tableKeys[j]) || !r.readU32(c.tableValues[j]))
                    return false;
                if (c.tableKeys[j] >= constSize || c.tableValues[j] >= constSize) {
                    diag.error("IL2058",
                        "TABLE_WITH_CONSTANTS key/value index is out of bounds in prototype " +
                        std::to_string(index));
                    return false;
                }
            }
            break;
        }
        case ConstantTag::Closure:
            if (!r.readVarInt(c.protoIndex)) return false;
            break;
        default:
            diag.error("IL2024",
                "Unknown constant tag " + std::to_string(tagByte) +
                " at offset " + std::to_string(r.position()));
            return false;
        }
    }

    // Child proto indices (flat table — NOT recursive)
    std::uint32_t childCount = 0;
    if (!r.readVarInt(childCount)) return false;
    if (childCount > options.maxPrototypes) {
        diag.error("IL2025",
            "Child prototype count " + std::to_string(childCount) +
            " exceeds limit " + std::to_string(options.maxPrototypes));
        return false;
    }
    if (childCount > options.maxTotalChildIndices - totalChildIndices) {
        diag.error("IL2039",
            "Total child-prototype reference count exceeds configured limit " +
            std::to_string(options.maxTotalChildIndices));
        return false;
    }
    totalChildIndices += childCount;
    if (childCount > r.remaining()) {
        diag.error("IL2045",
            "Declared child-prototype references cannot fit in the remaining bytecode data");
        return false;
    }
    p->childIndices.resize(childCount);
    for (std::uint32_t i = 0; i < childCount; ++i) {
        if (!r.readVarInt(p->childIndices[i])) return false;
    }

    // linedefined + debugname
    if (!r.readVarInt(p->debug.lineDefined)) return false;
    if (!r.readStringRef(chunk, p->debug.debugNameIndex)) return false;

    // Line info
    std::uint8_t lineInfoFlag = 0;
    if (!r.readU8(lineInfoFlag)) return false;
    if (lineInfoFlag) {
        p->debug.present         = true;
        p->debug.lineInfoPresent = true;
        if (!r.readU8(p->debug.lineGapLog2)) return false;
        if (p->debug.lineGapLog2 > 31) {
            diag.error("IL2040",
                "Line-info gap exponent " +
                std::to_string(p->debug.lineGapLog2) + " is out of range");
            return false;
        }

        if (codeSize == 0) {
            diag.error("IL2028",
                "Line info present but code section is empty");
            return false;
        }
        const std::uint32_t intervals =
            ((codeSize - 1) >> p->debug.lineGapLog2) + 1;

        p->debug.lineInfo.resize(codeSize);
        for (std::uint32_t i = 0; i < codeSize; ++i) {
            if (!r.readU8(p->debug.lineInfo[i])) return false;
        }

        p->debug.absLineInfo.resize(intervals);
        for (std::uint32_t i = 0; i < intervals; ++i) {
            if (!r.readI32(p->debug.absLineInfo[i])) return false;
        }
    }

    // Debug locals / upvalues
    std::uint8_t debugInfoFlag = 0;
    if (!r.readU8(debugInfoFlag)) return false;
    if (debugInfoFlag) {
        p->debug.present = true;

        std::uint32_t localCount = 0;
        if (!r.readVarInt(localCount)) return false;
        if (localCount > options.maxTotalDebugLocals - totalDebugLocals) {
            diag.error("IL2041",
                "Total debug-local count exceeds configured limit " +
                std::to_string(options.maxTotalDebugLocals));
            return false;
        }
        // A local record needs at least four bytes: three one-byte varints
        // and its register byte. This prevents oversized allocations from a
        // truncated or malicious count without assuming locals <= code words.
        if (localCount > r.remaining() / 4) {
            diag.error("IL2027",
                "Local variable count cannot fit in the remaining debug data");
            return false;
        }
        totalDebugLocals += localCount;
        p->debug.locals.resize(localCount);
        for (std::uint32_t i = 0; i < localCount; ++i) {
            auto& lv = p->debug.locals[i];
            if (!r.readStringRef(chunk, lv.nameIndex)) return false;
            if (!r.readVarInt(lv.startpc)) return false;
            if (!r.readVarInt(lv.endpc))   return false;
            if (!r.readU8(lv.reg))         return false;
            if (lv.startpc > lv.endpc || lv.endpc > codeSize ||
                lv.reg >= p->maxStackSize) {
                diag.error("IL2042",
                    "Invalid debug-local lifetime or register in prototype " +
                    std::to_string(index));
                return false;
            }
        }

        std::uint32_t upCount = 0;
        if (!r.readVarInt(upCount)) return false;
        if (upCount > 255 || upCount > r.remaining()) {
            diag.error("IL2043",
                "Debug upvalue-name count is impossible for this prototype");
            return false;
        }
        if (upCount != p->numUpvalues) {
            diag.warning("IL2033",
                "Upvalue debug names count " + std::to_string(upCount) +
                " differs from prototype nups " + std::to_string(p->numUpvalues));
        }
        p->debug.upvalues.resize(upCount);
        for (std::uint32_t i = 0; i < upCount; ++i) {
            if (!r.readStringRef(chunk, p->debug.upvalues[i].nameIndex)) return false;
        }
    }

    out = std::move(p);
    return true;
}

} // namespace

bool readChunk(const std::uint8_t* data, std::size_t size,
               const Options& options, Diagnostics& diagnostics, Chunk& out) {
    if (data == nullptr || size < 1) {
        diagnostics.error("IL2002", "Input too small to contain a version byte");
        return false;
    }

    Reader r(data, size, options, diagnostics);

    std::uint8_t version = 0;
    if (!r.readU8(version)) return false;

    if (version == 0) {
        diagnostics.error("IL2003",
            "Bytecode version 0 is the error sentinel and cannot be loaded");
        return false;
    }
    if (version < versions::kBytecodeMin || version > versions::kBytecodeMax) {
        diagnostics.error("IL2004",
            "Unsupported bytecode version " + std::to_string(version) +
            " (supported: " + std::to_string(versions::kBytecodeMin) + "-" +
            std::to_string(versions::kBytecodeMax) + ")");
        return false;
    }

    out.version.bytecode = version;

    if (version >= 4) {
        std::uint8_t types = 0;
        if (!r.readU8(types)) return false;
        if (types < versions::kTypeVersionMin || types > versions::kTypeVersionMax) {
            diagnostics.error("IL2005",
                "Unsupported type version " + std::to_string(types) +
                " (supported: " + std::to_string(versions::kTypeVersionMin) + "-" +
                std::to_string(versions::kTypeVersionMax) + ")");
            return false;
        }
        out.version.types = types;
    }

    // String table
    std::uint32_t stringCount = 0;
    if (!r.readVarInt(stringCount)) return false;
    if (static_cast<std::uint64_t>(stringCount) > size) {
        diagnostics.error("IL2006",
            "Declared string count " + std::to_string(stringCount) +
            " exceeds total input size " + std::to_string(size));
        return false;
    }
    if (stringCount > options.maxStringCount) {
        diagnostics.error("IL2044",
            "String count " + std::to_string(stringCount) +
            " exceeds configured limit " +
            std::to_string(options.maxStringCount));
        return false;
    }
    if (stringCount > r.remaining()) {
        diagnostics.error("IL2045",
            "Declared string table cannot fit in the remaining bytecode data");
        return false;
    }
    out.strings.reserve(stringCount);
    for (std::uint32_t i = 0; i < stringCount; ++i) {
        std::string s;
        if (!r.readStringTableEntry(s)) return false;
        out.strings.push_back(std::move(s));
    }

    // Userdata remapping (tv3 only): repeated (uint8 index, string ref) until 0.
    if (out.version.types == 3) {
        std::array<bool, 256> seenRemaps{};
        while (true) {
            std::uint8_t index = 0;
            if (!r.readU8(index)) return false;
            if (index == 0) break;
            if (seenRemaps[index]) {
                diagnostics.error("IL2053",
                    "Duplicate userdata remap index " + std::to_string(index));
                return false;
            }
            seenRemaps[index] = true;
            std::uint32_t nameIndex = 0;
            if (!r.readStringRef(out, nameIndex)) return false;
            out.userdataRemaps.push_back(UserdataRemap{index, nameIndex});
        }
    }

    // Flat proto table
    std::uint32_t protoCount = 0;
    if (!r.readVarInt(protoCount)) return false;
    if (protoCount == 0) {
        diagnostics.error("IL2034", "Chunk declares zero prototypes");
        return false;
    }
    if (protoCount > options.maxPrototypes) {
        diagnostics.fatal("IL2009",
            "Prototype count " + std::to_string(protoCount) +
            " exceeds limit " + std::to_string(options.maxPrototypes));
        return false;
    }
    if (protoCount > r.remaining() / 4) {
        diagnostics.error("IL2045",
            "Declared prototype table cannot fit in the remaining bytecode data");
        return false;
    }
    out.prototypes.reserve(protoCount);
    std::size_t totalConstants = 0;
    std::size_t totalDebugLocals = 0;
    std::size_t totalChildIndices = 0;
    for (std::uint32_t i = 0; i < protoCount; ++i) {
        std::unique_ptr<Prototype> p;
        if (!parsePrototype(r, out, options, diagnostics, i,
                            totalConstants, totalDebugLocals,
                            totalChildIndices, p)) return false;
        out.prototypes.push_back(std::move(p));
    }

    // Main proto index
    if (!r.readVarInt(out.mainProtoIndex)) return false;
    if (out.mainProtoIndex >= out.prototypes.size()) {
        diagnostics.error("IL2035",
            "Main prototype index " + std::to_string(out.mainProtoIndex) +
            " out of bounds (proto count " +
            std::to_string(out.prototypes.size()) + ")");
        return false;
    }

    // Child indices must refer to valid protos.
    for (const auto& p : out.prototypes) {
        for (auto idx : p->childIndices) {
            if (idx >= out.prototypes.size()) {
                diagnostics.error("IL2036",
                    "Child prototype index " + std::to_string(idx) +
                    " out of bounds (proto count " +
                    std::to_string(out.prototypes.size()) + ")");
                return false;
            }
        }
        for (const auto& c : p->constants) {
            if (c.tag == ConstantTag::Closure &&
                c.protoIndex >= out.prototypes.size()) {
                diagnostics.error("IL2037",
                    "Closure constant proto index " +
                    std::to_string(c.protoIndex) + " out of bounds");
                return false;
            }
        }
    }

    if (!r.atEnd()) {
        diagnostics.warning("IL2008",
            "Trailing bytes after chunk at offset " +
            std::to_string(r.position()) +
            " (input size " + std::to_string(size) + ")");
    }

    return !diagnostics.hasErrors();
}

std::uint32_t Chunk::totalPrototypeCount() const {
    return static_cast<std::uint32_t>(prototypes.size());
}

std::uint64_t Chunk::totalInstructionCount() const {
    std::uint64_t count = 0;
    for (const auto& prototype : prototypes) {
        const auto words = static_cast<std::uint64_t>(prototype->code.size());
        if (words > std::numeric_limits<std::uint64_t>::max() - count)
            return std::numeric_limits<std::uint64_t>::max();
        count += words;
    }
    return count;
}

std::uint64_t Chunk::totalStringConstantCount() const {
    std::uint64_t count = 0;
    for (const auto& prototype : prototypes)
        for (const auto& constant : prototype->constants)
            if (constant.tag == ConstantTag::String) ++count;
    return count;
}

std::uint64_t Chunk::totalNumericConstantCount() const {
    std::uint64_t count = 0;
    for (const auto& prototype : prototypes)
        for (const auto& constant : prototype->constants)
            if (constant.tag == ConstantTag::Number) ++count;
    return count;
}

} // namespace bytecode
} // namespace insaneluau
