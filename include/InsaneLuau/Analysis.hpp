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
// Per-function analysis result
// -----------------------------------------------------------------------------
struct ControlFlowAnalysis {
    ControlFlowGraph cfg;
    DominatorInfo    dominators;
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
