#include "InsaneLuau/Decompiler.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << " : " #c "\n"; ++failures; } } while (0)

void dumpSourceIfMissing(const char* fixture, const std::string& source,
                         const char* expected) {
    if (source.find(expected) != std::string::npos)
        return;
    std::cerr << "SOURCE DIAGNOSTIC [" << fixture << "] missing '" << expected
              << "':\n" << source << "\n";
}

struct Fixture { const char* name; };

const Fixture kFixtures[] = {
    {"simple_arith"}, {"call_table"}, {"closures"},
    {"control_flow"}, {"strings"},    {"loops"}, {"while_loop"},
    {"roblox_services"}, {"roblox_events"}, {"multireturns"},
    {"table_escape"},
};

#ifdef INSANELUAU_FIXTURE_DIR
std::vector<std::uint8_t> readFixture(const std::string& name) {
    std::ifstream in(std::string(INSANELUAU_FIXTURE_DIR) + "/" + name + ".luac", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void testFullPipelineAllFixtures() {
    for (const auto& f : kFixtures) {
        auto bytes = readFixture(f.name);
        if (bytes.empty()) {
            std::cerr << "missing fixture: " << f.name << "\n";
            CHECK(false);
            continue;
        }
        insaneluau::Decompiler d;
        auto r = d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        CHECK(r.success);
        CHECK(!r.source.empty());
        CHECK(r.stats.prototypeCount >= 1);
        CHECK(r.stats.decodedInstructionCount >= 1);
        CHECK(r.irModule != nullptr);
        CHECK(r.analysis != nullptr);
        CHECK(r.irModule->functions.size() == r.analysis->functions.size());
    }
}

void testDeterministicOutput() {
    for (const auto& f : kFixtures) {
        auto bytes = readFixture(f.name);
        if (bytes.empty()) continue;
        insaneluau::Decompiler d1, d2;
        auto r1 = d1.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        auto r2 = d2.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        CHECK(r1.success == r2.success);
        CHECK(r1.source == r2.source);
    }
}

void testStructuralKeywords() {
    auto bytes = readFixture("control_flow");
    if (!bytes.empty()) {
        insaneluau::Decompiler d;
        auto r = d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        CHECK(r.success);
        CHECK(r.source.find("return") != std::string::npos);
    }

    auto wl = readFixture("while_loop");
    if (!wl.empty()) {
        insaneluau::Decompiler d;
        auto r = d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(wl.data()), wl.size()));
        CHECK(r.success);
        CHECK(r.source.find("while") != std::string::npos ||
              r.source.find("repeat") != std::string::npos);
    }

    auto loops = readFixture("loops");
    if (!loops.empty()) {
        insaneluau::Decompiler d;
        auto r = d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(loops.data()), loops.size()));
        CHECK(r.success);
        CHECK(r.source.find("for") != std::string::npos);
    }

    auto closures = readFixture("closures");
    if (!closures.empty()) {
        insaneluau::Decompiler d;
        auto r = d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(closures.data()), closures.size()));
        CHECK(r.success);
        CHECK(r.source.find("function") != std::string::npos);
    }
}

void testIdenticalSerialisationAcrossRuns() {
    auto bytes = readFixture("closures");
    if (bytes.empty()) return;
    insaneluau::Decompiler d;
    auto r1 = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    auto r2 = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(r1.source.size() == r2.source.size());
    CHECK(r1.source == r2.source);
}

void testRobloxServiceImportReconstruction() {
    auto bytes = readFixture("roblox_services");
    if (bytes.empty()) { CHECK(false); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(r.success);
    if (!r.success) return;

    CHECK(r.source.find("ClockTime") != std::string::npos);
    CHECK(r.source.find(".Parent") != std::string::npos);
    CHECK(r.source.find(":Connect(") != std::string::npos);
    CHECK(r.source.find("print(") != std::string::npos);
    CHECK(r.source.find("tostring(") != std::string::npos);
    CHECK(r.source.find("ClockTime.ClockTime") == std::string::npos);
    CHECK(r.source.find("Heartbeat.Connect.Parent") == std::string::npos);
    CHECK(r.source.find("local RunService = game.RunService") != std::string::npos);
    CHECK(r.source.find("local RS = game.ReplicatedStorage") != std::string::npos);
    CHECK(r.source.find("local Lighting = game.Lighting") != std::string::npos);
    CHECK(r.source.find("RunService.Heartbeat:Connect(function(dt)") != std::string::npos);
    dumpSourceIfMissing("roblox_services", r.source, "print(tostring(dt))");
    CHECK(r.source.find("print(tostring(dt))") != std::string::npos);
    CHECK(r.source.find(":Connect(value)") == std::string::npos);
}

void testTableMutationOrderAfterAliasRead() {
    auto bytes = readFixture("table_escape");
    if (bytes.empty()) { CHECK(false); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(r.success);
    if (!r.success) return;

    dumpSourceIfMissing("table_escape", r.source, "t.value = 1");
    const auto read = r.source.find("print(alias.value)");
    const auto write = r.source.find("t.value = 1");
    const auto result = r.source.find("return alias.value");
    CHECK(read != std::string::npos);
    CHECK(write != std::string::npos);
    CHECK(result != std::string::npos);
    CHECK(read < write);
    CHECK(write < result);
}

void testRobloxEventScriptPipeline() {
    auto bytes = readFixture("roblox_events");
    if (bytes.empty()) { CHECK(false); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    CHECK(r.success);
    if (!r.success) return;

    CHECK(r.source.find("PlayerAdded") != std::string::npos);
    CHECK(r.source.find("PlayerRemoving") != std::string::npos);
    CHECK(r.source.find("Heartbeat") != std::string::npos);
    CHECK(r.source.find("WaitForChild") != std::string::npos);
    CHECK(r.source.find("UserId") != std::string::npos);
    dumpSourceIfMissing("roblox_events", r.source, "pairs(");
    CHECK(r.source.find("pairs(") != std::string::npos);
    CHECK(r.source.find("local Players = game:GetService(\"Players\")") != std::string::npos);
    CHECK(r.source.find(":Connect(function(") != std::string::npos);
}
#endif
} // namespace

int main() {
#ifdef INSANELUAU_FIXTURE_DIR
    testFullPipelineAllFixtures();
    testDeterministicOutput();
    testStructuralKeywords();
    testIdenticalSerialisationAcrossRuns();
    testRobloxServiceImportReconstruction();
    testTableMutationOrderAfterAliasRead();
    testRobloxEventScriptPipeline();
#endif
    if (failures) { std::cerr << failures << " failures\n"; return 1; }
    std::cout << "All integration tests passed\n";
    return 0;
}
