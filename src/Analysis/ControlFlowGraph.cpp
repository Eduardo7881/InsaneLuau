#include "InsaneLuau/Analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <queue>
#include <vector>

namespace insaneluau {
namespace ir {

namespace {

constexpr std::uint32_t kUndef = 0xFFFFFFFFu;

// word pc -> instruction index; kUndef if pc is not an instruction boundary.
std::vector<std::uint32_t> buildWordToInstruction(const Function& fn,
                                                  std::uint32_t codeWords) {
    std::vector<std::uint32_t> map(codeWords, kUndef);
    for (std::uint32_t i = 0; i < fn.instructions.size(); ++i) {
        const auto& insn = fn.instructions[i];
        if (insn.pc < codeWords) map[insn.pc] = i;
    }
    return map;
}

} // namespace

bool buildControlFlowGraph(const Function& fn, ControlFlowGraph& out,
                           Diagnostics& diagnostics) {
    out = ControlFlowGraph{};
    out.functionId    = fn.id;
    out.codeWordCount = functionCodeWordCount(fn);

    if (out.codeWordCount == 0) {
        BasicBlock b;
        b.id = 0;
        b.reachable = true;
        out.blocks.push_back(std::move(b));
        out.entryBlock = 0;
        return true;
    }

    const auto wordToInsn = buildWordToInstruction(fn, out.codeWordCount);

    // ---- Leaders ----------------------------------------------------------
    std::vector<std::uint8_t> isLeader(out.codeWordCount, 0);
    isLeader[0] = 1;

    auto markLeader = [&](std::int64_t pc) -> bool {
        if (pc < 0 || pc > static_cast<std::int64_t>(out.codeWordCount)) {
            diagnostics.error("IL4002",
                "Jump target " + std::to_string(pc) +
                " out of range (function #" + std::to_string(fn.id) + ", " +
                std::to_string(out.codeWordCount) + " words)");
            return false;
        }
        if (pc == static_cast<std::int64_t>(out.codeWordCount)) return true;
        if (wordToInsn[static_cast<std::size_t>(pc)] == kUndef) {
            diagnostics.error("IL4003",
                "Jump target " + std::to_string(pc) +
                " is not an instruction boundary (function #" +
                std::to_string(fn.id) + ")");
            return false;
        }
        isLeader[static_cast<std::size_t>(pc)] = 1;
        return true;
    };

    for (const auto& insn : fn.instructions) {
        const auto kind = classifyBranch(insn);

        if (kind == BranchKind::Unconditional || kind == BranchKind::Conditional) {
            if (!markLeader(getJumpTarget(insn))) return false;
        }

        if (kind == BranchKind::Conditional ||
            kind == BranchKind::Unconditional ||
            kind == BranchKind::Return ||
            kind == BranchKind::FastCall) {
            const std::int64_t after = static_cast<std::int64_t>(insn.pc) + insn.size;
            if (after < static_cast<std::int64_t>(out.codeWordCount))
                isLeader[static_cast<std::size_t>(after)] = 1;
        }

        if (kind == BranchKind::FastCall) {
            const std::int64_t slow =
                static_cast<std::int64_t>(insn.pc) + insn.size;
            const std::int64_t merge = getJumpTarget(insn);
            // The fallback call starts at the slow-path leader. Do not split
            // it from the following fallback instructions; only the merge is
            // a second successor of FASTCALL.
            if (!markLeader(slow))  return false;
            if (!markLeader(merge)) return false;
        }

        // LOADB with C != 0 unconditionally skips C words. The skip destination
        // is a leader; the skipped range is dead unless targeted elsewhere.
        if (isSkipC(insn.opcode) && insn.c != 0) {
            const std::int64_t skip =
                static_cast<std::int64_t>(insn.pc) + 1 + insn.c;
            if (!markLeader(skip)) return false;
        }
    }

    // ---- Blocks -----------------------------------------------------------
    std::vector<std::uint32_t> leaders;
    leaders.reserve(out.codeWordCount);
    for (std::uint32_t pc = 0; pc < out.codeWordCount; ++pc)
        if (isLeader[pc]) leaders.push_back(pc);

    out.blockOfWord.assign(out.codeWordCount, kNoBlock);
    out.blocks.reserve(leaders.size());

    for (std::size_t i = 0; i < leaders.size(); ++i) {
        BasicBlock b;
        b.id      = static_cast<std::uint32_t>(i);
        b.startPc = leaders[i];
        b.endPc   = (i + 1 < leaders.size()) ? leaders[i + 1]
                                             : out.codeWordCount;
        for (std::uint32_t pc = b.startPc; pc < b.endPc; ++pc)
            out.blockOfWord[pc] = b.id;
        out.blocks.push_back(std::move(b));
    }

    for (std::uint32_t i = 0; i < fn.instructions.size(); ++i) {
        const auto& insn = fn.instructions[i];
        const std::uint32_t bid = out.blockOfWord[insn.pc];
        if (bid == kNoBlock) {
            diagnostics.error("IL4004",
                "Instruction at word " + std::to_string(insn.pc) +
                " is not covered by any basic block");
            return false;
        }
        out.blocks[bid].instructionIndices.push_back(i);
    }

    out.entryBlock = out.blocks.empty() ? kNoBlock : 0;

    // ---- Edges ------------------------------------------------------------
    auto addEdge = [&](std::uint32_t from, std::uint32_t to) {
        if (from == kNoBlock || to == kNoBlock) return;
        auto& succ = out.blocks[from].successors;
        if (std::find(succ.begin(), succ.end(), to) == succ.end())
            succ.push_back(to);
        auto& pred = out.blocks[to].predecessors;
        if (std::find(pred.begin(), pred.end(), from) == pred.end())
            pred.push_back(from);
    };

    for (auto& b : out.blocks) {
        if (b.instructionIndices.empty()) continue;
        const auto& last = fn.instructions[b.instructionIndices.back()];
        const auto kind  = classifyBranch(last);

        switch (kind) {
        case BranchKind::None: {
            const std::int64_t next =
                static_cast<std::int64_t>(last.pc) + last.size;
            if (next < static_cast<std::int64_t>(out.codeWordCount))
                addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(next)]);
            break;
        }
        case BranchKind::Unconditional: {
            const bool genericForPrep =
                last.opcode == Opcode::ForGPrep ||
                last.opcode == Opcode::ForGPrepInext ||
                last.opcode == Opcode::ForGPrepNext;
            if (genericForPrep) {
                // FORGPREP transfers to the FORGLOOP tail in VM bytecode.
                // For source-level analysis, model the preheader as entering
                // the loop body; FORGLOOP remains the loop's conditional latch.
                const std::int64_t bodyPc =
                    static_cast<std::int64_t>(last.pc) + last.size;
                if (bodyPc >= 0 &&
                    bodyPc < static_cast<std::int64_t>(out.codeWordCount))
                    addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(bodyPc)]);
            } else {
                const auto t = getJumpTarget(last);
                if (t >= 0 && t < static_cast<std::int64_t>(out.codeWordCount))
                    addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(t)]);
            }
            break;
        }
        case BranchKind::Conditional: {
            const auto t = getJumpTarget(last);
            if (t >= 0 && t < static_cast<std::int64_t>(out.codeWordCount))
                addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(t)]);
            const std::int64_t next =
                static_cast<std::int64_t>(last.pc) + last.size;
            if (next < static_cast<std::int64_t>(out.codeWordCount))
                addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(next)]);
            break;
        }
        case BranchKind::FastCall: {
            const std::int64_t slow =
                static_cast<std::int64_t>(last.pc) + last.size;
            const std::int64_t merge = getJumpTarget(last);
            if (slow < static_cast<std::int64_t>(out.codeWordCount))
                addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(slow)]);
            if (merge < static_cast<std::int64_t>(out.codeWordCount))
                addEdge(b.id, out.blockOfWord[static_cast<std::size_t>(merge)]);
            break;
        }
        case BranchKind::Return:
            break;
        }
    }

    // ---- Reachability -----------------------------------------------------
    if (out.entryBlock != kNoBlock) {
        std::vector<std::uint8_t> seen(out.blocks.size(), 0);
        std::queue<std::uint32_t> q;
        seen[out.entryBlock] = 1;
        q.push(out.entryBlock);
        while (!q.empty()) {
            const auto u = q.front(); q.pop();
            for (auto v : out.blocks[u].successors)
                if (!seen[v]) { seen[v] = 1; q.push(v); }
        }
        for (std::size_t i = 0; i < out.blocks.size(); ++i)
            out.blocks[i].reachable = (seen[i] != 0);
    }

    return !diagnostics.hasErrors();
}

bool analyzeControlFlow(const Function& fn, ControlFlowAnalysis& out,
                        Diagnostics& diagnostics) {
    out = ControlFlowAnalysis{};
    if (!buildControlFlowGraph(fn, out.cfg, diagnostics)) return false;

    computeDominators(out.cfg, out.dominators);
    if (!buildSsa(fn, out.cfg, out.dominators, out.ssa, diagnostics))
        return false;

    // FASTCALL opcodes are VM optimizations with a source-level fallback.
    // Record the fallback CALL so reconstruction and diagnostics can verify
    // that the ordinary semantics are represented exactly once.
    for (std::uint32_t index = 0; index < fn.instructions.size(); ++index) {
        const auto& instruction = fn.instructions[index];
        if (classifyBranch(instruction) != BranchKind::FastCall) continue;
        FastCallSite site;
        site.instructionIndex = index;
        site.builtinFunction = instruction.a;
        site.block = instruction.pc < out.cfg.blockOfWord.size()
            ? out.cfg.blockOfWord[instruction.pc] : kNoBlock;
        const auto slowPc = static_cast<std::uint64_t>(instruction.pc) + instruction.size;
        const auto mergePc = getJumpTarget(instruction);
        if (slowPc < out.cfg.blockOfWord.size())
            site.slowPathBlock = out.cfg.blockOfWord[static_cast<std::size_t>(slowPc)];
        if (mergePc >= 0 && mergePc < static_cast<std::int64_t>(out.cfg.blockOfWord.size()))
            site.mergeBlock = out.cfg.blockOfWord[static_cast<std::size_t>(mergePc)];

        for (std::uint32_t candidate = index + 1; candidate < fn.instructions.size(); ++candidate) {
            const auto& fallback = fn.instructions[candidate];
            if (mergePc >= 0 && fallback.pc >= static_cast<std::uint64_t>(mergePc)) break;
            if (fallback.opcode == Opcode::Call) {
                site.fallbackCallInstruction = candidate;
                site.hasFallbackCall = true;
                break;
            }
            // The fallback sequence prepares the ordinary call (typically
            // GETIMPORT/MOVE/GETUPVAL and argument moves). Retain it so later
            // reconstruction can validate and emit only the source path.
            site.fallbackSetupInstructions.push_back(candidate);
            if (classifyBranch(fallback) == BranchKind::Return) break;
        }
        if (!site.hasFallbackCall) {
            diagnostics.warning("IL4103",
                "FASTCALL at word " + std::to_string(instruction.pc) +
                " has no recognizable fallback CALL before its fast-path merge");
        }
        out.fastCalls.push_back(site);
    }

    findNaturalLoops(out.cfg, out.dominators, out.loops);

    for (const auto& b : out.cfg.blocks)
        if (!b.reachable) out.unreachableBlocks.push_back(b.id);

    if (!out.unreachableBlocks.empty()) {
        diagnostics.warning("IL4005",
            std::to_string(out.unreachableBlocks.size()) +
            " unreachable block(s) in function #" + std::to_string(fn.id));
    }

    if (!out.cfg.reducible) {
        diagnostics.warning("IL4006",
            "Function #" + std::to_string(fn.id) +
            " has irreducible control flow; reconstruction will attempt a "
            "guarded block dispatcher and retain the conservative fallback "
            "when register/lexical safety cannot be established");
    }

    return !diagnostics.hasErrors();
}

bool analyzeModule(const Module& module, ModuleAnalysis& out,
                   Diagnostics& diagnostics) {
    out.functions.clear();
    out.functions.reserve(module.functions.size());
    for (const auto& fn : module.functions) {
        ControlFlowAnalysis cfa;
        if (!analyzeControlFlow(fn, cfa, diagnostics)) return false;

        // NEWCLOSURE is immediately followed by one CAPTURE per child
        // upvalue. Record the exact capture mode and source so reconstruction
        // and future alias/lifetime passes do not have to rediscover it.
        for (std::uint32_t index = 0; index < fn.instructions.size(); ++index) {
            const auto& closure = fn.instructions[index];
            if (closure.opcode != Opcode::NewClosure || closure.d < 0) continue;
            ClosureSite site;
            site.instructionIndex = index;
            const auto childOrdinal = static_cast<std::uint32_t>(closure.d);
            if (childOrdinal < fn.childFunctionIndices.size())
                site.childFunctionIndex = fn.childFunctionIndices[childOrdinal];
            else
                site.childFunctionIndex = childOrdinal;

            if (site.childFunctionIndex >= module.functions.size()) {
                diagnostics.warning("IL4104",
                    "NEWCLOSURE at word " + std::to_string(closure.pc) +
                    " references an unknown child function; capture semantics cannot be verified");
                cfa.closures.push_back(std::move(site));
                continue;
            }

            site.expectedCaptureCount = module.functions[site.childFunctionIndex].numUpvalues;
            for (std::uint32_t upvalue = 0; upvalue < site.expectedCaptureCount; ++upvalue) {
                const auto captureIndex = index + 1u + upvalue;
                if (captureIndex >= fn.instructions.size() ||
                    fn.instructions[captureIndex].opcode != Opcode::Capture)
                    break;
                const auto& capture = fn.instructions[captureIndex];
                ClosureCaptureInfo info;
                info.instructionIndex = captureIndex;
                info.upvalueIndex = upvalue;
                info.sourceIndex = capture.b;
                if (capture.a <= 2)
                    info.kind = static_cast<CaptureKind>(capture.a);

                if (info.kind == CaptureKind::Value ||
                    info.kind == CaptureKind::Reference) {
                    if (capture.b >= fn.maxStackSize) {
                        diagnostics.warning("IL4105",
                            "Closure capture at word " + std::to_string(capture.pc) +
                            " references a register outside the function stack");
                    } else if (captureIndex < cfa.ssa.instructions.size()) {
                        for (const auto& use : cfa.ssa.instructions[captureIndex].uses)
                            if (use.reg == capture.b) info.reachingSsaValue = use.value;
                    }
                } else if (info.kind == CaptureKind::Upvalue) {
                    if (capture.b >= fn.numUpvalues)
                        diagnostics.warning("IL4106",
                            "UPVAL capture at word " + std::to_string(capture.pc) +
                            " references an unavailable parent upvalue");
                } else {
                    diagnostics.warning("IL4107",
                        "Closure capture at word " + std::to_string(capture.pc) +
                        " uses an unknown capture mode");
                }
                site.captures.push_back(std::move(info));
            }
            site.complete = site.captures.size() == site.expectedCaptureCount;
            if (!site.complete)
                diagnostics.warning("IL4108",
                    "NEWCLOSURE at word " + std::to_string(closure.pc) +
                    " has an incomplete CAPTURE sequence; upvalue aliasing may not be reconstructed exactly");
            cfa.closures.push_back(std::move(site));
        }

        out.functions.push_back(std::move(cfa));
    }
    return true;
}

} // namespace ir
} // namespace insaneluau
