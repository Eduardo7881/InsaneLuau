#include "InsaneLuau/Bytecode.hpp"
#include "InsaneLuau/Decompiler.hpp"

#include <cstdint>
#include <iostream>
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

using Bytes = std::vector<std::uint8_t>;

// Convenience: run the reader against a hand-crafted byte sequence and
// return the first diagnostic code (empty if none).
std::string firstCode(const Bytes& bytes, const insaneluau::Options& opts = {}) {
    insaneluau::Diagnostics diags;
    insaneluau::bytecode::Chunk chunk;
    insaneluau::bytecode::readChunk(bytes.data(), bytes.size(), opts, diags, chunk);
    if (diags.items().empty()) return {};
    for (const auto& d : diags.items()) {
        if (d.severity == insaneluau::Severity::Error ||
            d.severity == insaneluau::Severity::Fatal) {
            return d.code;
        }
    }
    return diags.items()[0].code;
}

// --- Tests -----------------------------------------------------------------

void testInputTooSmall() {
    Bytes b;   // empty
    IL_CHECK(firstCode(b) == "IL2002");

    Bytes one{0x06};
    IL_CHECK(firstCode(one) == "IL2001");
}

void testVersionZeroRejected() {
    Bytes b{0x00, 0x03};
    IL_CHECK(firstCode(b) == "IL2003");
}

void testVersionTooHighRejected() {
    Bytes b{0xFF, 0x03};
    IL_CHECK(firstCode(b) == "IL2004");
}

void testLegacyVersionUsesLegacyLayout() {
    // v3 has no separate type byte. A truncated v3 chunk therefore fails
    // while reading its string table, rather than being rejected by version.
    Bytes b{0x03, 0x03};
    IL_CHECK(firstCode(b) == "IL2006");
}

void testTypeVersionTooHighRejected() {
    Bytes b{0x06, 0xFF};
    IL_CHECK(firstCode(b) == "IL2005");
}

void testTruncatedAfterVersions() {
    Bytes b{0x06, 0x03};
    IL_CHECK(firstCode(b) == "IL2001");
}

void testHugeStringCountRejected() {
    // Version bytes + string count varint = 0xFFFFFFFF (5-byte varint).
    // 0xFF 0xFF 0xFF 0xFF 0x0F == 0xFFFFFFFF.
    Bytes b{0x06, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F};
    IL_CHECK(firstCode(b) == "IL2006");
}

void testVarintOverflowRejected() {
    // Version bytes then 5 continuation bytes with nonzero upper bits in
    // the 5th — overflows u32.
    Bytes b{0x06, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F};
    IL_CHECK(firstCode(b) == "IL2010");
}

void testVarintNoTerminatorRejected() {
    // 5 bytes all with high bit set (no terminator).
    Bytes b{0x06, 0x03, 0x80, 0x80, 0x80, 0x80, 0x80};
    IL_CHECK(firstCode(b) == "IL2010");
}

void testStringLengthExceedsLimit() {
    insaneluau::Options opts;
    opts.maxStringBytes = 4;

    // Versions, string count = 1, string length = 1_000_000 (varint
    // encoding: 0xC0 0x84 0x3D) followed by truncated content.
    Bytes b{0x06, 0x03, 0x01, 0xC0, 0x84, 0x3D};
    IL_CHECK(firstCode(b, opts) == "IL2011");
}

void testHugeInstructionCountRejected() {
    insaneluau::Options opts;
    opts.maxInstructionsPerProto = 10;

    // Versions, string count = 0, userdata count = 0 (tv3),
    // proto: bytecodeid=0, maxstack=0, numparams=0, nups=0, vararg=0,
    // flags=0, typeinfo=0, then huge code size varint.
    Bytes b{
        0x06, 0x03,         // versions
        0x00,               // string count
        0x00,               // userdata remap terminator (tv3)
        0x01,               // prototype count
        // bytecodeid is the implicit prototype table index
        0x00, 0x00, 0x00, 0x00,  // maxstack, numparams, nups, vararg
        0x00,               // flags
        0x00,               // typeinfo (tv3, varint)
        0xFF, 0xFF, 0x03,   // code size = 65535 (varint)
    };
    IL_CHECK(firstCode(b, opts) == "IL2021");
}

void testConfiguredStringTableCountLimit() {
    insaneluau::Options opts;
    opts.maxStringCount = 1;
    // Luau v4 + type v1, followed by a string table count of two.
    const Bytes bytes{0x04, 0x01, 0x02};
    IL_CHECK(firstCode(bytes, opts) == "IL2044");
}

void testAggregateConstantLimit() {
    insaneluau::Options opts;
    opts.maxTotalConstants = 0;
    // Minimal v3 chunk with one nil constant.
    const Bytes bytes{
        0x03,             // bytecode version
        0x01, 0x01, 'x', // one string, "x"
        0x01,             // one prototype
        0x01, 0x00, 0x00, 0x00, // stack, params, upvalues, vararg
        0x00,             // code count
        0x01,             // constant count
        0x00,             // nil constant
    };
    IL_CHECK(firstCode(bytes, opts) == "IL2038");
}

void testInvalidLineInfoGapExponentRejected() {
    // Minimal v3 chunk with one code word and line info gap exponent 32.
    const Bytes bytes{
        0x03,             // bytecode version
        0x01, 0x01, 'x', // one string, "x"
        0x01,             // one prototype
        0x01, 0x00, 0x00, 0x00, // stack, params, upvalues, vararg
        0x01,             // one code word
        0x16, 0x01, 0x00, 0x00, // RETURN R0, B=1
        0x00,             // no constants
        0x00,             // no children
        0x00,             // line defined
        0x00,             // debug name = string 0
        0x01,             // line info present
        0x20,             // invalid exponent 32
    };
    IL_CHECK(firstCode(bytes) == "IL2040");
}

void testDebugLocalsMayOutnumberCodeWords() {
    // Debug locals are source metadata and can exceed bytecode word count.
    // Two zero-width locals with valid registers and lifetimes are accepted.
    const Bytes bytes{
        0x03,             // bytecode version
        0x01, 0x01, 'x', // one string, "x"
        0x01,             // one prototype
        0x02, 0x00, 0x00, 0x00, // max stack 2, params, upvalues, vararg
        0x01,             // one code word
        0x16, 0x01, 0x00, 0x00, // RETURN R0, B=1
        0x00,             // no constants
        0x00,             // no children
        0x00,             // line defined
        0x00,             // debug name = string 0
        0x00,             // no line info
        0x01,             // debug info present
        0x02,             // two local records
        0x00, 0x00, 0x01, 0x00, // name 0, start 0, end 1, reg 0
        0x00, 0x00, 0x01, 0x01, // name 0, start 0, end 1, reg 1
        0x00,             // zero upvalue names
        0x00,             // main prototype index
    };
    insaneluau::Diagnostics diagnostics;
    insaneluau::bytecode::Chunk chunk;
    IL_CHECK(insaneluau::bytecode::readChunk(
        bytes.data(), bytes.size(), {}, diagnostics, chunk));
}


void testBooleanConstantMustBeCanonical() {
    // Minimal Luau v3 chunk with one Boolean constant encoded as 2.
    const Bytes bytes{
        0x03,       // bytecode version
        0x00,       // string count
        0x01,       // prototype count
        0x00, 0x00, 0x00, 0x00, // function header
        0x00,       // code size
        0x01,       // constant count
        0x01, 0x02  // Boolean tag, invalid value
    };
    IL_CHECK(firstCode(bytes) == "IL2054");
}

void testDeclaredStringTableMustFitBeforeReserve() {
    const Bytes bytes{0x03, 0x01}; // v3, one string entry, but no entry bytes.
    IL_CHECK(firstCode(bytes) == "IL2045");
}

void testDeclaredPrototypeTableMustFitBeforeReserve() {
    const Bytes bytes{0x03, 0x00, 0x01}; // v3, no strings, one missing prototype.
    IL_CHECK(firstCode(bytes) == "IL2045");
}

void testDeclaredCodeMustFitBeforeReserve() {
    const Bytes bytes{
        0x03, 0x00, 0x01, // v3, no strings, one prototype
        0x01, 0x00, 0x00, 0x00, // max stack, params, upvalues, vararg
        0x01 // one code word declared, no code bytes
    };
    IL_CHECK(firstCode(bytes) == "IL2045");
}

void testDeclaredConstantsMustFitBeforeReserve() {
    const Bytes bytes{
        0x03, 0x00, 0x01, // v3, no strings, one prototype
        0x01, 0x00, 0x00, 0x00, // max stack, params, upvalues, vararg
        0x00, // zero code words
        0x01 // one constant declared, no constant record
    };
    IL_CHECK(firstCode(bytes) == "IL2045");
}

void testTableTemplateConstantIndicesAreValidated() {
    const Bytes bytes{
        0x03, 0x00, 0x01, // v3, no strings, one prototype
        0x01, 0x00, 0x00, 0x00, // max stack, params, upvalues, vararg
        0x00, // zero code words
        0x01, // one constant
        0x05, // TABLE constant tag
        0x01, // one key index
        0x01  // invalid: only constant index 0 exists
    };
    IL_CHECK(firstCode(bytes) == "IL2051");
}

void testDuplicateUserdataRemapsAreRejected() {
    const Bytes bytes{
        0x06, 0x03, 0x00, // v6/tv3, empty string table
        0x01, 0x00, // userdata remap index 1 with absent optional name
        0x01, 0x00, // duplicate remap index
        0x00 // remap terminator
    };
    IL_CHECK(firstCode(bytes) == "IL2053");
}
void testDecompilerSurfacesParserErrors() {
    insaneluau::Decompiler d;
    Bytes b{0xFF, 0x03};
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(b.data()), b.size()));
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(!r.diagnostics.items().empty());
    IL_CHECK(r.diagnostics.items()[0].code == "IL2004");
}

void testHugeInputRejectedByDecompiler() {
    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.maxInputBytes = 4;
    d.setOptions(o);

    const std::string s(8, '\x00');
    auto r = d.decompileBytes(s);
    IL_CHECK(!r.success);
    IL_CHECK(r.diagnostics.hasErrors());
    IL_CHECK(r.diagnostics.items()[0].code == "IL1002");
}

} // namespace

int main() {
    testInputTooSmall();
    testVersionZeroRejected();
    testVersionTooHighRejected();
    testLegacyVersionUsesLegacyLayout();
    testTypeVersionTooHighRejected();
    testTruncatedAfterVersions();
    testHugeStringCountRejected();
    testVarintOverflowRejected();
    testVarintNoTerminatorRejected();
    testStringLengthExceedsLimit();
    testHugeInstructionCountRejected();
    testConfiguredStringTableCountLimit();
    testAggregateConstantLimit();
    testInvalidLineInfoGapExponentRejected();
    testDebugLocalsMayOutnumberCodeWords();
    testDeclaredStringTableMustFitBeforeReserve();
    testDeclaredPrototypeTableMustFitBeforeReserve();
    testDeclaredCodeMustFitBeforeReserve();
    testDeclaredConstantsMustFitBeforeReserve();
    testTableTemplateConstantIndicesAreValidated();
    testBooleanConstantMustBeCanonical();
    testDuplicateUserdataRemapsAreRejected();
    testDecompilerSurfacesParserErrors();
    testHugeInputRejectedByDecompiler();

    if (failures != 0) {
        std::cerr << failures << " malformed-input check(s) failed\n";
        return 1;
    }
    std::cout << "All malformed-input tests passed\n";
    return 0;
}
