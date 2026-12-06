#pragma once

#include <cstdint>
#include <vector>

#include "Diagnostics.hpp"
#include "IR.hpp"

namespace insaneluau {
namespace ir {

constexpr std::uint32_t kNoBlock = 0xFFFFFFFFu;
constexpr std::uint32_t kNoLoop  = 0xFFFFFFFFu;

// -----------------------------------------------------------------------------
// Basic block
// -----------------------------------------------------------------------------
struct BasicBlock {
    std::uint32_t id       = 0;
    std::uint32_t startPc  = 0;   // word index of first instruction header
    std::uint32_t endPc    = 0;   // exclusive word index
    std::vector<std::uint32_t> instructionIndices;  // into Function::instructions
    std::vector<std::uint32_t> successors;
    std::vector<std::uint32_t> predecessors;
    bool          reachable = false;
};

// -----------------------------------------------------------------------------
// Control-flow graph
// -----------------------------------------------------------------------------
struct ControlFlowGraph {
    std::uint32_t functionId    = 0;
    std::uint32_t codeWordCount = 0;
    std::vector<BasicBlock> blocks;
    std::uint32_t entryBlock = kNoBlock;
    // blockOfWord[pc] = block id containing word pc, or kNoBlock.
    std::vector<std::uint32_t> blockOfWord;
    bool reducible = true;

    const BasicBlock* blockAtWord(std::uint32_t pc) const {
        return pc < blockOfWord.size() && blockOfWord[pc] != kNoBlock
                   ? &blocks[blockOfWord[pc]]
                   : nullptr;
    }
};

// -----------------------------------------------------------------------------
// Dominators
// -----------------------------------------------------------------------------
struct DominatorInfo {
    // idom[b] = immediate dominator of b; entry's idom is itself.
    // kNoBlock if b is unreachable.
    std::vector<std::uint32_t> idom;
    // postIdom[b] = immediate post-dominator of b; kNoBlock if b has none
    // (e.g. a block that cannot reach the virtual exit).
    std::vector<std::uint32_t> postIdom;
    bool hasPostDominators = false;
};

// -----------------------------------------------------------------------------
// Register SSA (static single assignment) analysis
// -----------------------------------------------------------------------------
constexpr std::uint32_t kNoSsaValue = 0xFFFFFFFFu;
constexpr std::uint32_t kNoInstruction = 0xFFFFFFFFu;

struct SsaValueRef {
    std::uint32_t reg = 0;
    std::uint32_t value = kNoSsaValue;
};

struct SsaIncomingValue {
    std::uint32_t predecessor = kNoBlock;
    std::uint32_t value = kNoSsaValue;
};

struct SsaValue {
    std::uint32_t id = kNoSsaValue;
    std::uint32_t reg = 0;
    std::uint32_t version = 0;
    std::uint32_t definitionBlock = kNoBlock;
    std::uint32_t definitionInstruction = kNoInstruction;
    bool isPhi = false;
    bool isLiveIn = false;
    std::vector<SsaIncomingValue> incoming;
};

struct SsaInstructionInfo {
    std::vector<SsaValueRef> uses;
    std::vector<SsaValueRef> definitions;
};

struct SsaAnalysis {
    std::vector<SsaValue> values;                    // indexed by value id
    std::vector<SsaInstructionInfo> instructions;   // indexed by IR instruction
    std::vector<std::vector<std::uint32_t>> blockPhiValues;
    std::vector<std::vector<std::uint32_t>> dominatorChildren;
    std::vector<std::vector<std::uint32_t>> dominanceFrontier;
    std::uint64_t phiCount = 0;
};

// -----------------------------------------------------------------------------
// Natural loops
// -----------------------------------------------------------------------------
struct NaturalLoop {
    std::uint32_t header = kNoBlock;
    std::uint32_t parent = kNoLoop;    // enclosing loop, or kNoLoop
    std::uint32_t depth  = 0;          // 0 = outermost
    std::vector<std::uint32_t> latches;
    std::vector<std::uint32_t> blocks; // includes header
    std::vector<std::uint32_t> exits;  // blocks outside the loop with a pred inside
};

// -----------------------------------------------------------------------------
// Fastcall fast-path / fallback metadata
// -----------------------------------------------------------------------------
struct FastCallSite {
    std::uint32_t instructionIndex = kNoInstruction;
    std::uint32_t block = kNoBlock;
    std::uint32_t slowPathBlock = kNoBlock;
    std::uint32_t mergeBlock = kNoBlock;
    std::uint32_t fallbackCallInstruction = kNoInstruction;
    std::uint32_t builtinFunction = 0;
    std::vector<std::uint32_t> fallbackSetupInstructions;
    bool hasFallbackCall = false;
};

enum class CaptureKind : std::uint8_t { Value = 0, Reference = 1, Upvalue = 2, Unknown = 0xff };

struct ClosureCaptureInfo {
    std::uint32_t instructionIndex = kNoInstruction;
    std::uint32_t upvalueIndex = 0;
    CaptureKind kind = CaptureKind::Unknown;
    std::uint32_t sourceIndex = 0; // parent register for VAL/REF, upvalue index for UPVAL
    std::uint32_t reachingSsaValue = kNoSsaValue;
};

struct ClosureSite {
    std::uint32_t instructionIndex = kNoInstruction;
    std::uint32_t childFunctionIndex = kNoInstruction;
    std::uint32_t expectedCaptureCount = 0;
    bool complete = false;
    std::vector<ClosureCaptureInfo> captures;
};

// -----------------------------------------------------------------------------
// Per-function analysis result
// -----------------------------------------------------------------------------
struct ControlFlowAnalysis {
    ControlFlowGraph cfg;
    DominatorInfo    dominators;
    SsaAnalysis      ssa;
    std::vector<FastCallSite> fastCalls;
    std::vector<ClosureSite> closures;
    std::vector<NaturalLoop> loops;
    std::vector<std::uint32_t> unreachableBlocks;
};

// -----------------------------------------------------------------------------
// Per-module analysis result (index-aligned with Module::functions)
// -----------------------------------------------------------------------------
struct ModuleAnalysis {
    std::vector<ControlFlowAnalysis> functions;
};

// -----------------------------------------------------------------------------
// Passes
// -----------------------------------------------------------------------------

// Build the CFG for one IR function. Returns false on malformed control flow
// (out-of-range jump target, target in the middle of an instruction, etc.).
bool buildControlFlowGraph(const Function& fn, ControlFlowGraph& out,
                           Diagnostics& diagnostics);

// Compute immediate dominators and post-dominators. Requires a populated CFG.
void computeDominators(ControlFlowGraph& cfg, DominatorInfo& out);

// Construct register SSA using dominance frontiers and dominator-tree
// renaming. The pass is conservative for open/multiple-return instructions:
// it records the statically identifiable register window and marks dynamic
// results at their base register.
bool buildSsa(const Function& fn, const ControlFlowGraph& cfg,
              const DominatorInfo& dominators, SsaAnalysis& out,
              Diagnostics& diagnostics);

// Find natural loops using the dominator tree. Requires CFG + dominators.
// Also updates cfg.reducible based on the Hecht–Ullman criterion.
void findNaturalLoops(ControlFlowGraph& cfg, const DominatorInfo& dom,
                      std::vector<NaturalLoop>& out);

// Convenience: CFG + dominators + loops + reachability for one function.
bool analyzeControlFlow(const Function& fn, ControlFlowAnalysis& out,
                        Diagnostics& diagnostics);

// Convenience: run analyzeControlFlow for every function in the module.
bool analyzeModule(const Module& module, ModuleAnalysis& out,
                   Diagnostics& diagnostics);

} // namespace ir
} // namespace insaneluau
