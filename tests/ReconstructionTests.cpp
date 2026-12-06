#include "InsaneLuau/Decompiler.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define IL_CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL " << __LINE__ << " : " #cond "\n"; ++failures; } } while (0)

[[maybe_unused]] void dumpSourceIfMissing(const char* fixture, const std::string& source,
                         const char* expected) {
    if (source.find(expected) != std::string::npos)
        return;
    std::cerr << "SOURCE DIAGNOSTIC [" << fixture << "] missing '" << expected
              << "':\n" << source << "\n";
}

[[maybe_unused]] void dumpLoopDiagnostics(const insaneluau::Result& result) {
    if (!result.irModule || !result.analysis)
        return;
    for (std::size_t i = 0; i < result.irModule->functions.size(); ++i) {
        const auto& fn = result.irModule->functions[i];
        const auto& analysis = result.analysis->functions[i];
        std::cerr << "FUNCTION #" << i << " reducible=" << analysis.cfg.reducible
                  << " loops=" << analysis.loops.size() << "\\n";
        for (const auto& insn : fn.instructions) {
            std::cerr << "  pc=" << insn.pc << " op="
                      << static_cast<unsigned int>(insn.opcode)
                      << " A=" << static_cast<unsigned int>(insn.a)
                      << " B=" << static_cast<unsigned int>(insn.b)
                      << " C=" << static_cast<unsigned int>(insn.c)
                      << " D=" << insn.d << " AUX=" << insn.aux
                      << " size=" << static_cast<unsigned int>(insn.size) << "\\n";
        }
        for (const auto& block : analysis.cfg.blocks) {
            std::cerr << "  B" << block.id << " [" << block.startPc << ","
                      << block.endPc << ") succ=";
            for (auto succ : block.successors) std::cerr << succ << ",";
            std::cerr << " pred=";
            for (auto pred : block.predecessors) std::cerr << pred << ",";
            std::cerr << "\\n";
        }
        for (const auto& loop : analysis.loops) {
            std::cerr << "  LOOP header=" << loop.header << " latches=";
            for (auto latch : loop.latches) std::cerr << latch << ",";
            std::cerr << " blocks=";
            for (auto block : loop.blocks) std::cerr << block << ",";
            std::cerr << " exits=";
            for (auto exit : loop.exits) std::cerr << exit << ",";
            std::cerr << "\\n";
        }
    }
}

#ifdef INSANELUAU_FIXTURE_DIR
std::vector<std::uint8_t> readFixture(const std::string& name) {
    std::ifstream in(std::string(INSANELUAU_FIXTURE_DIR) + "/" + name + ".luac", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void testSimpleArithSource() {
    auto bytes = readFixture("simple_arith");
    if (bytes.empty()) { IL_CHECK(false); return; }
    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(r.success);
    IL_CHECK(r.source.find("return") != std::string::npos);
}

void testControlFlowSource() {
    auto bytes = readFixture("control_flow");
    if (bytes.empty()) { IL_CHECK(false); return; }
    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(r.success);
    IL_CHECK(!r.source.empty());
}

void testWhileLoopSource() {
    auto bytes = readFixture("while_loop");
    if (bytes.empty()) { IL_CHECK(false); return; }
    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(r.success);
    IL_CHECK(r.source.find("while") != std::string::npos);
}

void testNumericForSource() {
    auto bytes = readFixture("loops");
    if (bytes.empty()) { IL_CHECK(false); return; }
    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(r.success);
    dumpSourceIfMissing("loops", r.source, "for i =");
    dumpSourceIfMissing("loops", r.source, "total = total + i");
    if (r.source.find("for i =") == std::string::npos ||
        r.source.find("total = total + i") == std::string::npos)
        dumpLoopDiagnostics(r);
    IL_CHECK(r.source.find("for i =") != std::string::npos);
    IL_CHECK(r.source.find("total = total + i") != std::string::npos);
}

void testMultipleReturnsAndVarargsSource() {
    auto bytes = readFixture("multireturns");
    if (bytes.empty()) { IL_CHECK(false); return; }
    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(r.success);
    dumpSourceIfMissing("multireturns", r.source, "local first, second");
    dumpSourceIfMissing("multireturns", r.source, "return ...");
    IL_CHECK(r.source.find("local first, second") != std::string::npos);
    IL_CHECK(r.source.find("return ...") != std::string::npos);
    IL_CHECK(r.source.find("forward(30, 40)") != std::string::npos);
}

void testClosuresSource() {
    auto bytes = readFixture("closures");
    if (bytes.empty()) { IL_CHECK(false); return; }
    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    IL_CHECK(r.success);
    IL_CHECK(r.source.find("function") != std::string::npos);
    dumpSourceIfMissing("closures", r.source, "local function makeCounter()");
    IL_CHECK(r.source.find("local function makeCounter()") != std::string::npos);
    IL_CHECK(r.source.find("return function()") != std::string::npos);
}
#endif
} // namespace

int main() {
#ifdef INSANELUAU_FIXTURE_DIR
    testSimpleArithSource();
    testControlFlowSource();
    testWhileLoopSource();
    testNumericForSource();
    testClosuresSource();
    testMultipleReturnsAndVarargsSource();
#endif
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "All reconstruction tests passed\n";
    return 0;
}
