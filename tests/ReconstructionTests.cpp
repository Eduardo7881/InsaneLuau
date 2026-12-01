#include "InsaneLuau/Decompiler.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define IL_CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL " << __LINE__ << " : " #cond "\n"; ++failures; } } while (0)

void dumpSourceIfMissing(const char* fixture, const std::string& source,
                         const char* expected) {
    if (source.find(expected) != std::string::npos)
        return;
    std::cerr << "SOURCE DIAGNOSTIC [" << fixture << "] missing '" << expected
              << "':\n" << source << "\n";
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
    dumpSourceIfMissing("loops", r.source, "for ");
    IL_CHECK(r.source.find("for") != std::string::npos);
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
#endif
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "All reconstruction tests passed\n";
    return 0;
}
