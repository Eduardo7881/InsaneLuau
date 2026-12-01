#include "InsaneLuau/Decompiler.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << " : " #c "\n"; ++failures; } } while (0)

// Inputs are generated into the build tree. Golden source files are kept
// separately in tests/fixtures/golden so generated files never overwrite
// checked-in baselines during an ordinary test run.
#ifdef INSANELUAU_FIXTURE_DIR
std::vector<std::uint8_t> readFixture(const std::string& name) {
    std::ifstream in(std::string(INSANELUAU_FIXTURE_DIR) + "/" + name + ".luac", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string readGolden(const std::string& name) {
    std::ifstream in(std::string(INSANELUAU_GOLDEN_DIR) + "/" + name + ".luau");
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
}

void writeGolden(const std::string& name, const std::string& source) {
    // Only update baselines when explicitly requested.
    if (std::getenv("INSANELUAU_UPDATE_GOLDEN") == nullptr) return;
    std::filesystem::create_directories(INSANELUAU_GOLDEN_DIR);
    std::ofstream out(std::string(INSANELUAU_GOLDEN_DIR) + "/" + name + ".luau");
    if (!out) return;
    out.write(source.data(), static_cast<std::streamsize>(source.size()));
}

void checkRegression(const std::string& name) {
    auto bytes = readFixture(name);
    if (bytes.empty()) { CHECK(false); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(r.success);

    const std::string golden = readGolden(name);
    if (golden.empty()) {
        // No committed baseline yet. A baseline can be created explicitly with
        // INSANELUAU_UPDATE_GOLDEN=1, but a normal test run never writes files.
        writeGolden(name, r.source);
        std::cerr << "[regression] no golden baseline for " << name
                  << " (comparison skipped)\n";
        return;
    }

    if (r.source != golden) {
        std::cerr << "[regression] MISMATCH: " << name << "\n";
        CHECK(false);
    }
}

void testFixtureRegressions() {
    for (const char* name :
         {"simple_arith", "call_table", "closures",
          "control_flow", "strings", "loops", "while_loop"}) {
        checkRegression(name);
    }
}

void testDeterminism() {
    auto bytes = readFixture("control_flow");
    if (bytes.empty()) return;
    insaneluau::Decompiler d1, d2, d3;
    auto r1 = d1.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    auto r2 = d2.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    auto r3 = d3.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(r1.source == r2.source);
    CHECK(r2.source == r3.source);
}

void testWallClockCap() {
    auto bytes = readFixture("closures");
    if (bytes.empty()) return;
    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.maxWallClockMs = 1;
    d.setOptions(o);
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    // Either succeeds quickly or reports IL7002; both are acceptable.
    bool ok = r.success;
    for (const auto& diag : r.diagnostics.items())
        if (diag.code == "IL7002") ok = true;
    CHECK(ok);
}

void testSourceSizeCap() {
    auto bytes = readFixture("control_flow");
    if (bytes.empty()) return;
    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.maxEmittedSourceBytes = 1;
    d.setOptions(o);
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(!r.success);
    bool saw = false;
    for (const auto& diag : r.diagnostics.items())
        if (diag.code == "IL7003") { saw = true; break; }
    CHECK(saw);
}
#endif
} // namespace

int main() {
#ifdef INSANELUAU_FIXTURE_DIR
    testFixtureRegressions();
    testDeterminism();
    testWallClockCap();
    testSourceSizeCap();
#endif
    if (failures) { std::cerr << failures << " failures\n"; return 1; }
    std::cout << "All regression tests passed\n";
    return 0;
}
