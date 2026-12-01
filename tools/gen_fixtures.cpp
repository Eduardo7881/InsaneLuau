// Fixture generator: compiles a .luau source file into serialized Luau
// bytecode using the pinned Luau compiler (test-time only).
//
// The output is written in Luau's serialized bytecode format, exactly as
// the VM's load path expects. It is NEVER executed.

#include "Luau/Compiler.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: " << argv[0] << " <input.luau> <output.luac>\n";
        return 2;
    }

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::cerr << "cannot open " << argv[1] << "\n";
        return 1;
    }
    const std::string source((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());

    Luau::CompileOptions opts;
    opts.optimizationLevel = 1;   // matches what most toolchains emit
    opts.debugLevel        = 1;   // emit line info (needed for debug tests)
    opts.typeInfoLevel     = 0;

    const std::string bytecode = Luau::compile(source, opts);

    if (!bytecode.empty() && bytecode[0] == '\0') {
        std::cerr << "compile error: " << bytecode.substr(1) << "\n";
        return 1;
    }
    if (bytecode.size() < 2) {
        std::cerr << "compile returned an unexpectedly small payload\n";
        return 1;
    }

    std::ofstream out(argv[2], std::ios::binary);
    if (!out) {
        std::cerr << "cannot open " << argv[2] << " for writing\n";
        return 1;
    }
    out.write(bytecode.data(),
              static_cast<std::streamsize>(bytecode.size()));
    return 0;
}
