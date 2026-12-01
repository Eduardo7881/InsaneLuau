// Decompile a Luau bytecode file to a Luau source file.
//
// Usage:
//   file_decompiler <input.luac> [options]
//
// Options:
//   -o <path>     Write source to <path> instead of stdout.
//   --validate    Enable Luau-parser output validation
//                 (requires the library to be built with
//                  INSANELUAU_WITH_LUAU_VALIDATION=ON).
//   --quiet       Suppress informational diagnostics; only errors print.
//   --help        Print this message.

#include "InsaneLuau/Decompiler.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

const char* severityLabel(insaneluau::Severity s) {
    switch (s) {
    case insaneluau::Severity::Info:    return "info";
    case insaneluau::Severity::Warning: return "warning";
    case insaneluau::Severity::Error:   return "error";
    case insaneluau::Severity::Fatal:   return "fatal";
    }
    return "unknown";
}

void usage(const char* argv0) {
    std::cerr
        << "usage: " << argv0 << " <input.luac> [-o out.luau] "
           "[--validate] [--quiet]\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        usage(argv[0]);
        return 0;
    }
    if (argc < 2) { usage(argv[0]); return 2; }

    const std::string input = argv[1];
    std::string outputPath;
    bool validate = false;
    bool quiet    = false;

    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if      (a == "-o" && i + 1 < argc) { outputPath = argv[++i]; }
        else if (a == "--validate")         { validate = true; }
        else if (a == "--quiet")            { quiet = true; }
        else if (a == "--help")             { usage(argv[0]); return 0; }
        else {
            std::cerr << "unknown argument: " << a << '\n';
            usage(argv[0]);
            return 2;
        }
    }

    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.semanticNaming           = true;
    o.reconstructControlFlow   = true;
    o.validateOutputWithParser = validate;
    d.setOptions(o);

    const auto r = d.decompileFile(input);

    for (const auto& diag : r.diagnostics.items()) {
        if (quiet && diag.severity != insaneluau::Severity::Error &&
                     diag.severity != insaneluau::Severity::Fatal) {
            continue;
        }
        std::cerr << '[' << severityLabel(diag.severity) << "] "
                  << diag.code << ": " << diag.message;
        if (!diag.context.empty()) std::cerr << " (" << diag.context << ')';
        std::cerr << '\n';
    }

    if (!r.success) {
        return 1;
    }

    if (!quiet) {
        std::cerr << "decompiled v" << static_cast<int>(r.bytecodeVersion.major)
                  << " (types v" << static_cast<int>(r.bytecodeVersion.minor)
                  << "), " << r.stats.prototypeCount << " prototype(s), "
                  << r.stats.decodedInstructionCount << " instruction(s), "
                  << r.stats.basicBlockCount << " block(s), "
                  << r.stats.naturalLoopCount << " loop(s)\n";
    }

    if (outputPath.empty()) {
        std::cout << r.source;
    } else {
        std::ofstream out(outputPath, std::ios::binary);
        if (!out) {
            std::cerr << "cannot open " << outputPath << " for writing\n";
            return 1;
        }
        out.write(r.source.data(),
                  static_cast<std::streamsize>(r.source.size()));
        if (!out) {
            std::cerr << "write failed for " << outputPath << '\n';
            return 1;
        }
    }

    return 0;
}
