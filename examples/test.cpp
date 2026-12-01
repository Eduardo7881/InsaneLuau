// Compile a Luau source file, decompile the resulting bytecode with InsaneLuau,
// and save the reconstructed source.
//
// Usage: test <input.luau> <output.luau>

#include "InsaneLuau/Decompiler.hpp"
#include "Luau/Compiler.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <input.luau> <output.luau>\n";
        return 2;
    }

    const std::string inputPath = argv[1];
    const std::string outputPath = argv[2];

    std::ifstream input(inputPath, std::ios::binary);
    if (!input) {
        std::cerr << "Error: cannot open input file: " << inputPath << '\n';
        return 1;
    }

    const std::string source{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
    if (input.bad()) {
        std::cerr << "Error: failed while reading input file.\n";
        return 1;
    }

    std::cout << "[1/3] Compiling Luau source...\n";
    std::string bytecode;
    try {
        Luau::CompileOptions compileOptions;
        compileOptions.optimizationLevel = 1;
        compileOptions.debugLevel = 2;
        compileOptions.typeInfoLevel = 0;
        bytecode = Luau::compile(source, compileOptions);
    } catch (const std::exception& e) {
        std::cerr << "Luau compilation failed: " << e.what() << '\n';
        return 1;
    }

    if (bytecode.empty()) {
        std::cerr << "Error: Luau compiler returned empty bytecode.\n";
        return 1;
    }
    if (bytecode[0] == '\0') {
        std::cerr << "Luau compilation failed: " << bytecode.substr(1) << '\n';
        return 1;
    }

    std::cout << "[2/3] Decompiling bytecode with InsaneLuau...\n";
    insaneluau::Decompiler decompiler;
    insaneluau::Options options;
    options.semanticNaming = true;
    options.reconstructControlFlow = true;
    decompiler.setOptions(options);

    const auto result = decompiler.decompileBytes(bytecode);
    if (!result.success) {
        std::cerr << "InsaneLuau decompilation failed:\n";
        for (const auto& diagnostic : result.diagnostics.items()) {
            std::cerr << "  " << diagnostic.code << ": "
                      << diagnostic.message;
            if (!diagnostic.context.empty())
                std::cerr << " (" << diagnostic.context << ')';
            std::cerr << '\n';
        }
        return 1;
    }

    std::cout << "[3/3] Writing reconstructed source...\n";
    std::ofstream output(outputPath, std::ios::binary);
    if (!output) {
        std::cerr << "Error: cannot create output file: " << outputPath << '\n';
        return 1;
    }

    output.write(result.source.data(),
                 static_cast<std::streamsize>(result.source.size()));
    if (!output) {
        std::cerr << "Error: failed while writing output file.\n";
        return 1;
    }

    std::cout << "Success! Reconstructed source saved to: " << outputPath << '\n'
              << "Bytecode size: " << bytecode.size() << " bytes\n"
              << "Prototypes: " << result.stats.prototypeCount << '\n'
              << "Instructions: " << result.stats.decodedInstructionCount << '\n';
    return 0;
}
