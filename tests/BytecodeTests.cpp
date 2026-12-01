#include "InsaneLuau/Bytecode.hpp"
#include "InsaneLuau/Decompiler.hpp"

#include <cstdio>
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

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
}

struct Parsed {
    bool                      ok = false;
    insaneluau::bytecode::Chunk       chunk;
    insaneluau::Diagnostics           diags;
};

Parsed parseFixture(const std::string& name, const insaneluau::Options& opts = {}) {
    Parsed p;
    const std::string path = std::string(INSANELUAU_FIXTURE_DIR) + "/" + name + ".luac";
    const auto bytes = readFile(path);
    if (bytes.empty()) {
        std::cerr << "fixture missing: " << path << "\n";
        p.diags.error("TEST000", "fixture missing: " + path);
        return p;
    }
    p.ok = insaneluau::bytecode::readChunk(bytes.data(), bytes.size(), opts,
                                   p.diags, p.chunk);
    return p;
}

// --- Tests -----------------------------------------------------------------

void testSimpleArithParses() {
    auto p = parseFixture("simple_arith");
    IL_CHECK(p.ok);
    IL_CHECK(!p.diags.hasErrors());
    IL_CHECK(p.chunk.main() != nullptr);
    IL_CHECK(p.chunk.version.bytecode >= 4);
    IL_CHECK(p.chunk.version.bytecode <= 6);
    IL_CHECK(p.chunk.version.types    >= 1);
    IL_CHECK(p.chunk.version.types    <= 3);

    IL_CHECK(p.chunk.totalPrototypeCount() == 1);
    IL_CHECK(p.chunk.totalInstructionCount() >= 3);
    IL_CHECK(p.chunk.main()->code.back() != 0);  // last word is not zero padding
    IL_CHECK(p.chunk.main()->debug.present);
}

void testCallTableParses() {
    auto p = parseFixture("call_table");
    IL_CHECK(p.ok);
    IL_CHECK(!p.diags.hasErrors());
    IL_CHECK(p.chunk.main() != nullptr);
    IL_CHECK(p.chunk.totalInstructionCount() >= 3);

    // The chunk should contain the string "Players" somewhere in the pool.
    bool foundPlayers = false;
    for (const auto& s : p.chunk.strings) {
        if (s == "Players") { foundPlayers = true; break; }
    }
    IL_CHECK(foundPlayers);
}

void testClosuresHaveNestedPrototype() {
    auto p = parseFixture("closures");
    IL_CHECK(p.ok);
    IL_CHECK(!p.diags.hasErrors());
    // makeCounter + inner anonymous function: at least 2 protos total.
    IL_CHECK(p.chunk.totalPrototypeCount() >= 2);
}

void testControlFlowParses() {
    auto p = parseFixture("control_flow");
    IL_CHECK(p.ok);
    IL_CHECK(!p.diags.hasErrors());
    IL_CHECK(p.chunk.main() != nullptr);
    // classify is a child; the main chunk has at least one child.
    IL_CHECK(!p.chunk.main()->childIndices.empty());
}

void testStringsFixture() {
    auto p = parseFixture("strings");
    IL_CHECK(p.ok);
    IL_CHECK(!p.diags.hasErrors());
    // "hello" and "world" appear as string constants.
    bool foundHello = false, foundWorld = false;
    for (const auto& c : p.chunk.main()->constants) {
        if (c.tag != insaneluau::bytecode::ConstantTag::String) continue;
        if (c.stringIndex >= p.chunk.strings.size()) continue;
        const auto& s = p.chunk.strings[c.stringIndex];
        if (s == "hello") foundHello = true;
        if (s == "world") foundWorld = true;
    }
    IL_CHECK(foundHello);
    IL_CHECK(foundWorld);
}

void testDecompilerPopulatesStats() {
    const std::string path = std::string(INSANELUAU_FIXTURE_DIR) + "/simple_arith.luac";
    insaneluau::Decompiler d;
    auto r = d.decompileFile(path);
    IL_CHECK(r.success);
    IL_CHECK(!r.source.empty());
    IL_CHECK(r.irModule != nullptr);
    IL_CHECK(r.analysis != nullptr);
    IL_CHECK(r.stats.prototypeCount == 1);
    IL_CHECK(r.stats.instructionCount >= 3);
    IL_CHECK(r.bytecodeVersion.major >= 4);
    IL_CHECK(r.bytecodeVersion.major <= 6);
}

} // namespace

int main() {
    testSimpleArithParses();
    testCallTableParses();
    testClosuresHaveNestedPrototype();
    testControlFlowParses();
    testStringsFixture();
    testDecompilerPopulatesStats();

    if (failures != 0) {
        std::cerr << failures << " bytecode fixture check(s) failed\n";
        return 1;
    }
    std::cout << "All bytecode fixture tests passed\n";
    return 0;
}
