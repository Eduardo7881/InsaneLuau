// Decompile a serialized Luau bytecode file into readable Luau source.
//
// Usage:
//   insaneluau_file_decompiler <input.luac> [options]
//   insaneluau_file_decompiler - [options]   (read bytecode from stdin)

#include "InsaneLuau/Decompiler.hpp"
#include "InsaneLuau/Version.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

namespace {

const char* severityLabel(insaneluau::Severity severity) {
    switch (severity) {
    case insaneluau::Severity::Info:    return "info";
    case insaneluau::Severity::Warning: return "warning";
    case insaneluau::Severity::Error:   return "error";
    case insaneluau::Severity::Fatal:   return "fatal";
    }
    return "unknown";
}

void usage(const char* argv0) {
    std::cerr
        << "InsaneLuau " << insaneluau::versionString() << "\n"
        << "Usage: " << argv0 << " <input.luac|-> [options]\n\n"
        << "Input/output:\n"
        << "  -o, --output <path>       Write source to a file (default: stdout)\n"
        << "  -                         Read bytecode from stdin\n\n"
        << "Reconstruction:\n"
        << "  --no-semantic-naming      Use neutral register names\n"
        << "  --no-debug-names          Ignore names stored in bytecode debug data\n"
        << "  --linear-control-flow     Disable structured control-flow reconstruction\n"
        << "  --validate                Validate output with the Luau parser\n\n"
        << "Resource limits:\n"
        << "  --max-input-bytes <n>     Maximum input size in bytes\n"
        << "  --max-output-bytes <n>    Maximum generated source size in bytes\n"
        << "  --max-time-ms <n>         Soft phase-boundary time budget (0 disables)\n\n"
        << "Other:\n"
        << "  --stats                   Print detailed decompilation statistics\n"
        << "  --quiet                   Suppress status output (errors remain visible)\n"
        << "  --version                 Print version and exit\n"
        << "  -h, --help                Show this help\n";
}

bool parseUnsigned(const std::string& text, std::uint64_t& value) {
    if (text.empty() || text.front() == '-') return false;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto parsed = std::from_chars(begin, end, value, 10);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

bool readStdin(std::string& bytes, std::size_t maximum) {
    constexpr std::size_t kChunkSize = 64 * 1024;
    char buffer[kChunkSize];
    while (std::cin) {
        std::cin.read(buffer, static_cast<std::streamsize>(sizeof(buffer)));
        const std::streamsize count = std::cin.gcount();
        if (count > 0) {
            const auto amount = static_cast<std::size_t>(count);
            if (amount > maximum - std::min(maximum, bytes.size())) {
                // Keep only a single byte beyond the limit so the library can
                // produce its normal IL1002 diagnostic without unbounded reads.
                const std::size_t room = maximum > bytes.size()
                    ? maximum - bytes.size() : 0;
                bytes.append(buffer, room);
                bytes.push_back('\0');
                return true;
            }
            bytes.append(buffer, amount);
        }
    }
    return std::cin.eof();
}

void printDiagnostics(const insaneluau::Diagnostics& diagnostics, bool quiet) {
    for (const auto& diagnostic : diagnostics.items()) {
        if (quiet && diagnostic.severity != insaneluau::Severity::Error &&
                     diagnostic.severity != insaneluau::Severity::Fatal) {
            continue;
        }
        std::cerr << '[' << severityLabel(diagnostic.severity) << "] "
                  << diagnostic.code << ": " << diagnostic.message;
        if (!diagnostic.context.empty())
            std::cerr << " (" << diagnostic.context << ')';
        std::cerr << '\n';
    }
}

void printStats(const insaneluau::Result& result) {
    std::cerr
        << "Bytecode version: " << static_cast<unsigned>(result.bytecodeVersion.major);
    if (result.bytecodeVersion.hasTypes)
        std::cerr << " (type info v" << static_cast<unsigned>(result.bytecodeVersion.minor) << ')';
    std::cerr << '\n'
        << "Prototypes:       " << result.stats.prototypeCount << '\n'
        << "Instructions:     " << result.stats.instructionCount << " words, "
        << result.stats.decodedInstructionCount << " decoded\n"
        << "Basic blocks:     " << result.stats.basicBlockCount << '\n'
        << "Natural loops:    " << result.stats.naturalLoopCount << '\n'
        << "Unreachable:      " << result.stats.unreachableBlockCount << " block(s)\n"
        << "String constants: " << result.stats.stringConstantCount << '\n'
        << "Number constants: " << result.stats.numericConstantCount << '\n'
        << "Debug info:       " << (result.bytecodeVersion.hasDebugInfo ? "yes" : "no") << '\n'
        << "Line info:        " << (result.bytecodeVersion.hasLineInfo ? "yes" : "no") << '\n'
        << "Output bytes:     " << result.source.size() << '\n';
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        usage(argv[0]);
        return 2;
    }

    std::string inputPath;
    std::string outputPath;
    bool validate = false;
    bool quiet = false;
    bool showStats = false;

    insaneluau::Options options;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        const auto requireValue = [&](const char* flag, std::string& value) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << flag << '\n';
                return false;
            }
            value = argv[++i];
            return true;
        };
        const auto parseLimit = [&](const char* flag, std::size_t& target) -> bool {
            std::string text;
            if (!requireValue(flag, text)) return false;
            std::uint64_t parsed = 0;
            if (!parseUnsigned(text, parsed) ||
                parsed > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
                std::cerr << "invalid non-negative integer for " << flag << ": "
                          << text << '\n';
                return false;
            }
            target = static_cast<std::size_t>(parsed);
            return true;
        };

        if (argument == "--help" || argument == "-h") {
            usage(argv[0]);
            return 0;
        }
        if (argument == "--version") {
            std::cout << "InsaneLuau " << insaneluau::versionString() << '\n';
            return 0;
        }
        if (argument == "-o" || argument == "--output") {
            if (!requireValue(argument.c_str(), outputPath)) return 2;
        } else if (argument == "--validate") {
            validate = true;
        } else if (argument == "--quiet") {
            quiet = true;
        } else if (argument == "--stats") {
            showStats = true;
        } else if (argument == "--no-semantic-naming") {
            options.semanticNaming = false;
        } else if (argument == "--no-debug-names") {
            options.preserveDebugNames = false;
        } else if (argument == "--linear-control-flow") {
            options.reconstructControlFlow = false;
        } else if (argument == "--max-input-bytes") {
            if (!parseLimit(argument.c_str(), options.maxInputBytes)) return 2;
        } else if (argument == "--max-output-bytes") {
            if (!parseLimit(argument.c_str(), options.maxEmittedSourceBytes)) return 2;
        } else if (argument == "--max-time-ms") {
            std::size_t limit = 0;
            if (!parseLimit(argument.c_str(), limit)) return 2;
            if (limit > std::numeric_limits<std::uint32_t>::max()) {
                std::cerr << "max time must fit in an unsigned 32-bit integer\n";
                return 2;
            }
            options.maxWallClockMs = static_cast<std::uint32_t>(limit);
        } else if (!argument.empty() && argument[0] == '-') {
            if (argument != "-") {
                std::cerr << "unknown option: " << argument << '\n';
                usage(argv[0]);
                return 2;
            }
            if (!inputPath.empty()) {
                std::cerr << "only one input file may be specified\n";
                return 2;
            }
            inputPath = argument;
        } else if (inputPath.empty()) {
            inputPath = argument;
        } else {
            std::cerr << "unexpected positional argument: " << argument << '\n';
            usage(argv[0]);
            return 2;
        }
    }

    if (inputPath.empty()) {
        std::cerr << "missing input file\n";
        usage(argv[0]);
        return 2;
    }

    options.validateOutputWithParser = validate;
    insaneluau::Decompiler decompiler;
    decompiler.setOptions(options);

    const auto result = [&]() {
        if (inputPath != "-") return decompiler.decompileFile(inputPath);

        std::string bytes;
        if (!readStdin(bytes, options.maxInputBytes)) {
            insaneluau::Result failed;
            failed.diagnostics.error("IL1005", "Failed to read bytecode from stdin");
            return failed;
        }
        return decompiler.decompileBytes(bytes);
    }();

    printDiagnostics(result.diagnostics, quiet);
    if (!result.success) return 1;

    if (!quiet) {
        if (showStats) {
            printStats(result);
        } else {
            std::cerr << "Decompiled " << result.stats.prototypeCount << " prototype(s), "
                      << result.stats.decodedInstructionCount << " instruction(s), "
                      << result.stats.basicBlockCount << " block(s), "
                      << result.stats.naturalLoopCount << " loop(s)\n";
        }
    }

    if (outputPath.empty()) {
        std::cout.write(result.source.data(),
                        static_cast<std::streamsize>(result.source.size()));
        if (!std::cout) {
            std::cerr << "failed to write source to stdout\n";
            return 1;
        }
    } else {
        std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
        if (!output) {
            std::cerr << "cannot open " << outputPath << " for writing\n";
            return 1;
        }
        output.write(result.source.data(),
                     static_cast<std::streamsize>(result.source.size()));
        if (!output) {
            std::cerr << "failed to write output file: " << outputPath << '\n';
            return 1;
        }
    }

    return 0;
}
