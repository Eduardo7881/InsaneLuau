#include "InsaneLuau/Decompiler.hpp"

#include "InsaneLuau/AST.hpp"
#include "InsaneLuau/Bytecode.hpp"
#include "InsaneLuau/InstructionDecoder.hpp"
#include "InsaneLuau/Reconstruction.hpp"
#include "InsaneLuau/Validation.hpp"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace insaneluau {
namespace output {
std::string emitLuau(const ast::Block&, std::size_t maxBytes, bool& exceeded);
bool validateLuauSource(const std::string&, Diagnostics&);
} // namespace output

void Decompiler::setOptions(Options options) {
    options_ = std::move(options);
}

const Options& Decompiler::options() const noexcept {
    return options_;
}

Result Decompiler::decompileBytes(std::string_view bytes) {
    try {
        Result result;

        if (bytes.empty()) {
            result.diagnostics.error("IL1001", "Empty input buffer");
            return result;
        }
        if (bytes.size() > options_.maxInputBytes) {
            result.diagnostics.fatal(
                "IL1002",
                "Input exceeds configured maximum size (" +
                    std::to_string(options_.maxInputBytes) + " bytes)");
            return result;
        }

        const auto start = std::chrono::steady_clock::now();
        const auto timedOut = [&]() {
            if (options_.maxWallClockMs == 0) return false;
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            return elapsed > static_cast<std::int64_t>(options_.maxWallClockMs);
        };

        bytecode::Chunk chunk;
        const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
        if (!bytecode::readChunk(data, bytes.size(), options_, result.diagnostics, chunk))
            return result;

        const auto totalInstructions = chunk.totalInstructionCount();
        if (totalInstructions > options_.maxTotalInstructions) {
            result.diagnostics.fatal(
                "IL7001",
                "Total instruction count " + std::to_string(totalInstructions) +
                    " exceeds limit " + std::to_string(options_.maxTotalInstructions));
            return result;
        }
        if (timedOut()) {
            result.diagnostics.fatal("IL7002", "Wall-clock budget exceeded after parse");
            return result;
        }

        result.bytecodeVersion.major = chunk.version.bytecode;
        result.bytecodeVersion.minor = chunk.version.types;
        result.bytecodeVersion.hasTypes = chunk.version.hasTypeByte();
        result.bytecodeVersion.hasLineInfo =
            chunk.main() && chunk.main()->debug.lineInfoPresent;
        result.bytecodeVersion.hasDebugInfo =
            chunk.main() && chunk.main()->debug.present;

        result.stats.prototypeCount = chunk.totalPrototypeCount();
        result.stats.instructionCount = totalInstructions;
        result.stats.stringConstantCount = chunk.totalStringConstantCount();
        result.stats.numericConstantCount = chunk.totalNumericConstantCount();

        auto module = std::make_shared<ir::Module>();
        if (!ir::decodeChunk(chunk, *module, result.diagnostics)) return result;

        std::uint64_t decodedInstructions = 0;
        for (const auto& function : module->functions) {
            decodedInstructions += static_cast<std::uint64_t>(function.instructions.size());
        }
        result.stats.decodedInstructionCount = decodedInstructions;

        if (timedOut()) {
            result.diagnostics.fatal("IL7002", "Wall-clock budget exceeded after decode");
            return result;
        }

        auto analysis = std::make_shared<ir::ModuleAnalysis>();
        if (!ir::analyzeModule(*module, *analysis, result.diagnostics)) return result;

        std::uint64_t blockCount = 0;
        std::uint64_t loopCount = 0;
        std::uint64_t unreachableCount = 0;
        for (const auto& functionAnalysis : analysis->functions) {
            blockCount += static_cast<std::uint64_t>(functionAnalysis.cfg.blocks.size());
            loopCount += static_cast<std::uint64_t>(functionAnalysis.loops.size());
            unreachableCount +=
                static_cast<std::uint64_t>(functionAnalysis.unreachableBlocks.size());
        }
        result.stats.basicBlockCount = blockCount;
        result.stats.naturalLoopCount = loopCount;
        result.stats.unreachableBlockCount = unreachableCount;
        result.irModule = module;
        result.analysis = analysis;

        if (timedOut()) {
            result.diagnostics.fatal("IL7002", "Wall-clock budget exceeded after analysis");
            return result;
        }

        ast::Block mainBlock;
        std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
        if (!reconstruction::reconstructModule(
                *module, *analysis, chunk, options_, result.diagnostics,
                mainBlock, functions)) {
            return result;
        }

        // Always validate AST invariants. Parser validation remains optional,
        // but malformed control statements, names, and nested function bodies
        // must never silently reach the source emitter.
        const bool mainIsVararg = module->mainFunctionIndex < module->functions.size() &&
            module->functions[module->mainFunctionIndex].isVararg != 0;
        if (!output::validateAst(mainBlock, result.diagnostics, mainIsVararg))
            return result;
        // Unlike structural validation, unresolved-local checks are advisory:
        // register/closure recovery can be ambiguous for optimized bytecode.
        output::validateAstSemantics(mainBlock, result.diagnostics, mainIsVararg);

        bool outputLimitExceeded = false;
        result.source = output::emitLuau(
            mainBlock, options_.maxEmittedSourceBytes, outputLimitExceeded);
        if (outputLimitExceeded) {
            std::string().swap(result.source);
            result.diagnostics.fatal(
                "IL7003",
                "Generated source exceeded the configured limit of " +
                    std::to_string(options_.maxEmittedSourceBytes) + " bytes");
            return result;
        }
        if (result.source.size() > options_.maxEmittedSourceBytes) {
            result.diagnostics.fatal(
                "IL7003",
                "Emitted source size " + std::to_string(result.source.size()) +
                    " exceeds limit " + std::to_string(options_.maxEmittedSourceBytes));
            return result;
        }

        if (timedOut()) {
            result.diagnostics.fatal("IL7002", "Wall-clock budget exceeded after emit");
            return result;
        }

        if (options_.validateOutputWithParser &&
            !output::validateLuauSource(result.source, result.diagnostics)) {
            return result;
        }

        result.success = true;
        return result;
    } catch (const std::bad_alloc&) {
        Result failed;
        failed.diagnostics.fatal(
            "IL7004", "Memory allocation failed while decompiling bytecode");
        return failed;
    } catch (const std::length_error&) {
        Result failed;
        failed.diagnostics.fatal(
            "IL7005", "A requested bytecode collection exceeded the container limit");
        return failed;
    }
}

Result Decompiler::decompileFile(const std::string& path) {
    try {
        Result result;

        std::ifstream input(path, std::ios::binary);
        if (!input) {
            result.diagnostics.error("IL1003", "Failed to open file: " + path);
            return result;
        }

        input.seekg(0, std::ios::end);
        const std::streamoff end = input.tellg();
        if (end < 0) {
            result.diagnostics.error("IL1004", "Failed to determine size of file: " + path);
            return result;
        }

        const auto size = static_cast<std::uint64_t>(end);
        if (size > options_.maxInputBytes) {
            result.diagnostics.fatal(
                "IL1002",
                "File '" + path + "' exceeds configured maximum size (" +
                    std::to_string(options_.maxInputBytes) + " bytes)");
            return result;
        }

        std::vector<char> buffer(static_cast<std::size_t>(size));
        input.seekg(0, std::ios::beg);
        if (size > 0 &&
            !input.read(buffer.data(), static_cast<std::streamsize>(size))) {
            result.diagnostics.error("IL1005", "Failed to read file: " + path);
            return result;
        }

        const char* data = buffer.empty() ? "" : buffer.data();
        return decompileBytes(std::string_view(data, buffer.size()));
    } catch (const std::bad_alloc&) {
        Result failed;
        failed.diagnostics.fatal(
            "IL7004", "Memory allocation failed while reading bytecode file");
        return failed;
    } catch (const std::length_error&) {
        Result failed;
        failed.diagnostics.fatal(
            "IL7005", "The bytecode file is too large for this platform");
        return failed;
    }
}

} // namespace insaneluau
