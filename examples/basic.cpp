#include "InsaneLuau/Decompiler.hpp"

#include <iostream>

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

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: " << argv[0] << " <bytecode-file>\n";
        return 2;
    }

    insaneluau::Decompiler decompiler;

    insaneluau::Options options;
    options.semanticNaming         = true;
    options.reconstructControlFlow = true;
    decompiler.setOptions(options);

    const auto result = decompiler.decompileFile(argv[1]);

    if (result.success) {
        std::cout << result.source;
        return 0;
    }

    for (const auto& d : result.diagnostics.items()) {
        std::cerr << '[' << severityLabel(d.severity) << "] "
                  << d.code << ": " << d.message;
        if (!d.context.empty()) {
            std::cerr << " (" << d.context << ')';
        }
        std::cerr << '\n';
    }
    return 1;
}
