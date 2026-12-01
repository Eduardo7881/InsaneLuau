// Public API smoke tests for the decompiler and bytecode reader.

#include "InsaneLuau/Decompiler.hpp"
#include "InsaneLuau/Diagnostics.hpp"
#include "InsaneLuau/Options.hpp"
#include "InsaneLuau/Version.hpp"

#include <iostream>
#include <string>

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

void testVersion() {
    IL_CHECK(std::string(insaneluau::versionString()) == "1.0.0");
    IL_CHECK(insaneluau::versionMajor() == 1);
    IL_CHECK(insaneluau::versionMinor() == 0);
}

void testDecompilerConstruction() {
    insaneluau::Decompiler d;
    IL_CHECK(d.options().semanticNaming == true);

    insaneluau::Options custom;
    custom.semanticNaming = false;
    custom.maxPrototypes = 42;
    d.setOptions(custom);
    IL_CHECK(d.options().semanticNaming == false);
    IL_CHECK(d.options().maxPrototypes == 42);
}

void testEmptyInputRejected() {
    insaneluau::Decompiler d;
    auto r = d.decompileBytes("");
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(r.diagnostics.items()[0].code == "IL1001");
}

void testOversizedInputRejected() {
    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.maxInputBytes = 4;
    d.setOptions(o);

    const std::string buf(8, '\x00');
    auto r = d.decompileBytes(buf);
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(r.diagnostics.items()[0].code == "IL1002");
}

void testVersionZeroRejectedThroughDecompiler() {
    insaneluau::Decompiler d;
    std::string buf(4, '\0');
    buf[0] = static_cast<char>(0x00);
    buf[1] = static_cast<char>(0x03);
    buf[2] = static_cast<char>(0x00);
    buf[3] = static_cast<char>(0x00);
    auto r = d.decompileBytes(buf);
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(r.diagnostics.items()[0].code == "IL2003");
}

void testUnsupportedVersionRejectedThroughDecompiler() {
    insaneluau::Decompiler d;
    std::string buf(4, '\0');
    buf[0] = static_cast<char>(0x63);
    buf[1] = static_cast<char>(0x03);
    buf[2] = static_cast<char>(0x00);
    buf[3] = static_cast<char>(0x00);
    auto r = d.decompileBytes(buf);
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(r.diagnostics.items()[0].code == "IL2004");
}

void testMissingFileReported() {
    insaneluau::Decompiler d;
    auto r = d.decompileFile("/definitely/does/not/exist.luac");
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(r.diagnostics.items()[0].code == "IL1003");
}

void testDiagnosticsCollector() {
    insaneluau::Diagnostics diags;
    IL_CHECK(diags.empty());
    IL_CHECK(!diags.hasErrors());

    diags.info("ILX0", "info");
    diags.warning("ILX1", "warning");
    IL_CHECK(diags.size() == 2);
    IL_CHECK(!diags.hasErrors());

    diags.error("ILX2", "error");
    IL_CHECK(diags.hasErrors());
    IL_CHECK(diags.items().back().severity == insaneluau::Severity::Error);
}

} // namespace

int main() {
    testVersion();
    testDecompilerConstruction();
    testEmptyInputRejected();
    testOversizedInputRejected();
    testVersionZeroRejectedThroughDecompiler();
    testUnsupportedVersionRejectedThroughDecompiler();
    testMissingFileReported();
    testDiagnosticsCollector();

    if (failures != 0) {
        std::cerr << failures << " smoke check(s) failed\n";
        return 1;
    }
    std::cout << "All smoke tests passed\n";
    return 0;
}
