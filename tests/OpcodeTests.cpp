#include "InsaneLuau/Bytecode.hpp"
#include "InsaneLuau/Decompiler.hpp"
#include "InsaneLuau/IR.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int failures = 0;

#define IL_CHECK(cond)                                                         \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::cerr << "CHECK FAILED at " << __FILE__ << ':' << __LINE__     \
                      << " : " #cond "\n";                                     \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

// Corrected minimal chunk with a 1-entry string table so debugname is valid.
std::vector<std::uint8_t> makeChunkWithString(const std::vector<std::uint32_t>& code) {
    std::vector<std::uint8_t> b;
    auto u8 = [&](std::uint8_t v) { b.push_back(v); };
    auto u32 = [&](std::uint32_t v) {
        b.push_back(static_cast<std::uint8_t>(v & 0xff));
        b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
        b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xff));
        b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xff));
    };
    auto varint = [&](std::uint32_t v) {
        while (v >= 0x80) { u8(static_cast<std::uint8_t>((v & 0x7f) | 0x80)); v >>= 7; }
        u8(static_cast<std::uint8_t>(v));
    };

    u8(4); u8(1);
    varint(1);           // 1 string
    varint(1); u8('x');  // string table entry "x" (index 0)

    varint(1);  // 1 proto
    u8(0); u8(0); u8(0); u8(0); u8(0);
    varint(0);  // typeinfo size
    varint(static_cast<std::uint32_t>(code.size()));
    for (auto w : code) u32(w);
    varint(0);  // constants
    varint(0);  // child indices
    varint(0);  // linedefined
    varint(0);  // debugname -> string 0 ("x")
    u8(0);      // lineinfo flag
    u8(0);      // debuginfo flag
    varint(0);  // main proto index
    return b;
}

std::vector<std::uint8_t> makeChunkWithPayload(
    const std::vector<std::uint32_t>& code,
    const std::vector<std::string>& strings,
    const std::vector<std::uint8_t>& constants,
    std::uint32_t constantCount,
    std::uint8_t maxStack = 8) {
    std::vector<std::uint8_t> b;
    auto u8 = [&](std::uint8_t v) { b.push_back(v); };
    auto u32 = [&](std::uint32_t v) {
        b.push_back(static_cast<std::uint8_t>(v & 0xff));
        b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
        b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xff));
        b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xff));
    };
    auto varint = [&](std::uint32_t v) {
        while (v >= 0x80) {
            u8(static_cast<std::uint8_t>((v & 0x7f) | 0x80));
            v >>= 7;
        }
        u8(static_cast<std::uint8_t>(v));
    };

    u8(4); u8(1);
    varint(static_cast<std::uint32_t>(strings.size()));
    for (const auto& value : strings) {
        varint(static_cast<std::uint32_t>(value.size()));
        b.insert(b.end(), value.begin(), value.end());
    }

    varint(1); // one prototype
    u8(maxStack); u8(0); u8(0); u8(0); u8(0);
    varint(0); // type info
    varint(static_cast<std::uint32_t>(code.size()));
    for (auto word : code) u32(word);
    varint(constantCount);
    b.insert(b.end(), constants.begin(), constants.end());
    varint(0); // child indices
    varint(0); // line defined
    varint(0); // debug name references first string
    u8(0);     // line info absent
    u8(0);     // debug info absent
    varint(0); // main prototype
    return b;
}

std::vector<std::uint8_t> stringConstants(std::initializer_list<std::uint32_t> indices) {
    std::vector<std::uint8_t> payload;
    auto varint = [&](std::uint32_t v) {
        while (v >= 0x80) {
            payload.push_back(static_cast<std::uint8_t>((v & 0x7f) | 0x80));
            v >>= 7;
        }
        payload.push_back(static_cast<std::uint8_t>(v));
    };
    for (auto index : indices) {
        payload.push_back(3); // STRING constant tag
        varint(index + 1); // Serialized string references are 1-based; zero means absent.
    }
    return payload;
}

void testSingleLoadK() {
    // LOADK A=1 D=0  -> raw = (0 << 0) | (1 << 8) | (0 << 16)
    std::uint32_t raw = 5u | (1u << 8);
    auto bytes = makeChunkWithString({raw});

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.success);  // parse, decode, analyze, and emit completed
    IL_CHECK(r.irModule != nullptr);
    IL_CHECK(r.irModule->functions.size() == 1);
    const auto& fn = r.irModule->functions[0];
    IL_CHECK(fn.instructions.size() == 1);
    IL_CHECK(fn.instructions[0].opcode == insaneluau::ir::Opcode::LoadK);
    IL_CHECK(fn.instructions[0].encoding == insaneluau::ir::Encoding::AD);
    IL_CHECK(fn.instructions[0].a == 1);
    IL_CHECK(fn.instructions[0].d == 0);
    IL_CHECK(fn.instructions[0].size == 1);
    IL_CHECK(r.stats.decodedInstructionCount == 1);
}

void testGetImportConsumesAux() {
    // GETIMPORT A=1 D=0 AUX=0x12345678 -> two words
    std::uint32_t header = 12u | (1u << 8);
    std::uint32_t aux    = 0x12345678u;
    auto bytes = makeChunkWithString({header, aux});

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.irModule != nullptr);
    const auto& fn = r.irModule->functions[0];
    IL_CHECK(fn.instructions.size() == 1);
    IL_CHECK(fn.instructions[0].opcode == insaneluau::ir::Opcode::GetImport);
    IL_CHECK(fn.instructions[0].hasAux);
    IL_CHECK(fn.instructions[0].aux == aux);
    IL_CHECK(fn.instructions[0].size == 2);
    IL_CHECK(fn.instructions[0].a == 1);
}

void testAddAndReturn() {
    // ADD A=1 B=2 C=3 ; RETURN A=1 B=1
    std::uint32_t add    = 33u | (1u << 8) | (2u << 16) | (3u << 24);
    std::uint32_t ret    = 22u | (1u << 8) | (1u << 16);
    auto bytes = makeChunkWithString({add, ret});

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.irModule != nullptr);
    const auto& fn = r.irModule->functions[0];
    IL_CHECK(fn.instructions.size() == 2);
    IL_CHECK(fn.instructions[0].opcode == insaneluau::ir::Opcode::Add);
    IL_CHECK(fn.instructions[0].a == 1);
    IL_CHECK(fn.instructions[0].b == 2);
    IL_CHECK(fn.instructions[0].c == 3);
    IL_CHECK(fn.instructions[1].opcode == insaneluau::ir::Opcode::Return);
    IL_CHECK(fn.instructions[1].a == 1);
    IL_CHECK(fn.instructions[1].b == 1);
}

void testJumpXESignExtension() {
    // JUMPX E=-1 -> raw = (67) | (0xFFFFFF << 8)
    std::uint32_t raw = 67u | (0xFFFFFFu << 8);
    auto bytes = makeChunkWithString({raw});

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.irModule != nullptr);
    const auto& fn = r.irModule->functions[0];
    IL_CHECK(fn.instructions.size() == 1);
    IL_CHECK(fn.instructions[0].opcode == insaneluau::ir::Opcode::JumpX);
    IL_CHECK(fn.instructions[0].encoding == insaneluau::ir::Encoding::E);
    IL_CHECK(fn.instructions[0].e == -1);
}

void testCallWithoutResultsIsEmitted() {
    // GETGLOBAL R0, "print"; LOADK R1, "hello"; CALL R0, 1 arg, 0 results.
    const std::uint32_t getGlobal = 7u | (0u << 8);
    const std::uint32_t loadK = 5u | (1u << 8) | (1u << 16);
    const std::uint32_t call = 21u | (0u << 8) | (2u << 16) | (1u << 24);
    const std::uint32_t ret = 22u | (0u << 8) | (1u << 16);
    const auto bytes = makeChunkWithPayload(
        {getGlobal, 0u, loadK, call, ret},
        {"print", "hello"}, stringConstants({0, 1}), 2);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("print(\"hello\")") != std::string::npos);
    IL_CHECK(result.source.find("v0") == std::string::npos);
    IL_CHECK(result.source.find("v1") == std::string::npos);
}

void testGlobalPropertyChainIsReadable() {
    const std::uint32_t getGlobal = 7u;
    const std::uint32_t getPlayers = 15u | (1u << 8);
    const std::uint32_t getLocalPlayer = 15u | (2u << 8) | (1u << 16);
    const std::uint32_t ret = 22u | (2u << 8) | (2u << 16);
    const auto bytes = makeChunkWithPayload(
        {getGlobal, 0u, getPlayers, 1u, getLocalPlayer, 2u, ret},
        {"workspace", "Players", "LocalPlayer"}, stringConstants({0, 1, 2}), 3);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("return workspace.Players.LocalPlayer") != std::string::npos);
}

void testGetTableNUsesOneBasedIndex() {
    // GETGLOBAL R0, "workspace"; GETTABLEN R1, R0, 0; RETURN R1.
    const std::uint32_t getGlobal = 7u;
    const std::uint32_t getTableN = 17u | (1u << 8);
    const std::uint32_t ret = 22u | (1u << 8) | (2u << 16);
    const auto bytes = makeChunkWithPayload(
        {getGlobal, 0u, getTableN, ret},
        {"workspace"}, stringConstants({0}), 1);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("return workspace[1]") != std::string::npos);
}

void testNameCallExcludesImplicitSelfFromExplicitArguments() {
    // GETGLOBAL R0, "workspace"; LOADK R3, "Players";
    // NAMECALL R1, R0, "GetService"; CALL R1, 2 args, 1 result; RETURN R1.
    const std::uint32_t getGlobal = 7u;
    const std::uint32_t loadArgument = 5u | (3u << 8) | (1u << 16);
    const std::uint32_t nameCall = 20u | (1u << 8);
    const std::uint32_t call = 21u | (1u << 8) | (3u << 16) | (2u << 24);
    const std::uint32_t ret = 22u | (1u << 8) | (2u << 16);
    const auto bytes = makeChunkWithPayload(
        {getGlobal, 0u, loadArgument, nameCall, 2u, call, ret},
        {"workspace", "Players", "GetService"},
        stringConstants({0, 1, 2}), 3);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("return workspace:GetService(\"Players\")") !=
             std::string::npos);
}

void testTableLiteralFieldsArePreserved() {
    // NEWTABLE R0; LOADK R1, "value"; SETTABLEKS R1 into R0.Name; RETURN R0.
    const std::uint32_t newTable = 53u;
    const std::uint32_t loadK = 5u | (1u << 8);
    const std::uint32_t setTableKs = 16u | (1u << 8) | (0u << 16);
    const std::uint32_t ret = 22u | (0u << 8) | (2u << 16);
    const auto bytes = makeChunkWithPayload(
        {newTable, 0u, loadK, setTableKs, 1u, ret},
        {"chunk", "value", "Name"}, stringConstants({1, 2}), 2);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("return {Name = \"value\"}") != std::string::npos);
}

void testSetTableUsesLuauOperandOrder() {
    // NEWTABLE R0; LOADK R1, "value"; LOADK R2, "Name";
    // SETTABLE R1, R0, R2 means R0[R2] = R1.
    const std::uint32_t newTable = 53u;
    const std::uint32_t loadValue = 5u | (1u << 8) | (0u << 16);
    const std::uint32_t loadKey = 5u | (2u << 8) | (1u << 16);
    const std::uint32_t setTable = 14u | (1u << 8) | (0u << 16) | (2u << 24);
    const std::uint32_t ret = 22u | (0u << 8) | (2u << 16);
    const auto bytes = makeChunkWithPayload(
        {newTable, 0u, loadValue, loadKey, setTable, ret},
        {"chunk", "value", "Name"}, stringConstants({1, 2}), 2);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("return {Name = \"value\"}") != std::string::npos);
}

void testSetTableNUsesOneBasedIndex() {
    // NEWTABLE R0; LOADK R1, "value"; SETTABLEN R1, R0, 0 means R0[1] = R1.
    const std::uint32_t newTable = 53u;
    const std::uint32_t loadValue = 5u | (1u << 8);
    const std::uint32_t setTableN = 18u | (1u << 8) | (0u << 16) | (0u << 24);
    const std::uint32_t ret = 22u | (0u << 8) | (2u << 16);
    const auto bytes = makeChunkWithPayload(
        {newTable, 0u, loadValue, setTableN, ret},
        {"chunk", "value"}, stringConstants({1}), 1);

    insaneluau::Decompiler decompiler;
    const auto result = decompiler.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(result.success);
    IL_CHECK(result.source.find("return {\"value\"}") != std::string::npos ||
             result.source.find("return {[1] = \"value\"}") != std::string::npos);
}

void testForGPrepVariantsUseAdEncoding() {
    // FORGPREP_INEXT and FORGPREP_NEXT carry signed D jump offsets.
    for (const std::uint32_t opcode : {59u, 61u}) {
        const std::uint32_t prep = opcode | (2u << 16); // D = 2
        const std::uint32_t ret = 22u | (0u << 8) | (1u << 16);
        const auto bytes = makeChunkWithString({prep, 0u, ret});

        insaneluau::Decompiler decompiler;
        const auto result = decompiler.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        IL_CHECK(result.success);
        IL_CHECK(result.irModule != nullptr);
        const auto& instructions = result.irModule->functions[0].instructions;
        IL_CHECK(instructions.size() == 3);
        IL_CHECK(instructions[0].encoding == insaneluau::ir::Encoding::AD);
        IL_CHECK(instructions[0].d == 2);
        IL_CHECK(instructions[0].size == 1);
    }
}

void testUnknownOpcodeRejected() {
    // Opcode 250 is not in the table.
    std::uint32_t raw = 250u;
    auto bytes = makeChunkWithString({raw});

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(!r.success);
    bool sawIL3001 = false;
    for (const auto& diag : r.diagnostics.items())
        if (diag.code == "IL3001") { sawIL3001 = true; break; }
    IL_CHECK(sawIL3001);
}

void testMissingAuxRejected() {
    // GETIMPORT with no following word.
    std::uint32_t header = 12u | (1u << 8);
    auto bytes = makeChunkWithString({header});

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(!r.success);
    bool sawIL3002 = false;
    for (const auto& diag : r.diagnostics.items())
        if (diag.code == "IL3002") { sawIL3002 = true; break; }
    IL_CHECK(sawIL3002);
}

} // namespace

int main() {
    testSingleLoadK();
    testGetImportConsumesAux();
    testAddAndReturn();
    testJumpXESignExtension();
    testCallWithoutResultsIsEmitted();
    testGlobalPropertyChainIsReadable();
    testGetTableNUsesOneBasedIndex();
    testNameCallExcludesImplicitSelfFromExplicitArguments();
    testTableLiteralFieldsArePreserved();
    testSetTableUsesLuauOperandOrder();
    testSetTableNUsesOneBasedIndex();
    testForGPrepVariantsUseAdEncoding();
    testUnknownOpcodeRejected();
    testMissingAuxRejected();

    if (failures != 0) {
        std::cerr << failures << " opcode check(s) failed\n";
        return 1;
    }
    std::cout << "All opcode tests passed\n";
    return 0;
}
