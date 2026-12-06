#include "InsaneLuau/Analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace insaneluau {
namespace ir {
namespace {

struct RegisterAccess {
    std::vector<std::uint32_t> reads;
    std::vector<std::uint32_t> writes;
};

void addRegister(std::vector<std::uint32_t>& list, std::uint32_t reg,
                 std::uint32_t registerCount) {
    if (reg >= registerCount) return;
    if (std::find(list.begin(), list.end(), reg) == list.end())
        list.push_back(reg);
}

void addRange(std::vector<std::uint32_t>& list, std::uint32_t first,
              std::uint32_t lastExclusive, std::uint32_t registerCount) {
    const auto end = std::min(lastExclusive, registerCount);
    for (std::uint32_t reg = first; reg < end; ++reg)
        addRegister(list, reg, registerCount);
}

RegisterAccess getRegisterAccess(const Function& fn, const Instruction& insn,
                                 std::uint32_t registerCount) {
    RegisterAccess access;
    const auto read = [&](std::uint32_t reg) {
        addRegister(access.reads, reg, registerCount);
    };
    const auto write = [&](std::uint32_t reg) {
        addRegister(access.writes, reg, registerCount);
    };
    const auto readRange = [&](std::uint32_t first, std::uint32_t end) {
        addRange(access.reads, first, end, registerCount);
    };
    const auto writeRange = [&](std::uint32_t first, std::uint32_t end) {
        addRange(access.writes, first, end, registerCount);
    };
    const auto openEnd = registerCount;

    switch (insn.opcode) {
    case Opcode::LoadNil: case Opcode::LoadB: case Opcode::LoadN:
    case Opcode::LoadK: case Opcode::LoadKx: case Opcode::GetGlobal:
    case Opcode::GetUpval: case Opcode::GetImport: case Opcode::NewClosure:
    case Opcode::NewTable: case Opcode::DupTable: case Opcode::DupClosure:
        write(insn.a);
        break;
    case Opcode::Move:
        read(insn.b); write(insn.a);
        break;
    case Opcode::SetGlobal: case Opcode::SetUpval:
        read(insn.a);
        break;
    case Opcode::CloseUpvals: case Opcode::PrepVarArgs:
    case Opcode::Coverage: case Opcode::Break: case Opcode::Nop:
    case Opcode::NativeCall:
        break;
    case Opcode::GetTable: case Opcode::GetTableN:
        read(insn.b); if (insn.opcode == Opcode::GetTable) read(insn.c);
        write(insn.a);
        break;
    case Opcode::GetTableKs:
        read(insn.b); write(insn.a);
        break;
    case Opcode::SetTable:
        read(insn.a); read(insn.b); read(insn.c);
        break;
    case Opcode::SetTableKs: case Opcode::SetTableN:
        read(insn.a); read(insn.b);
        break;
    case Opcode::NameCall:
        read(insn.b); write(insn.a); write(static_cast<std::uint32_t>(insn.a) + 1u);
        break;
    case Opcode::Call:
        read(insn.a);
        if (insn.b == 0)
            readRange(static_cast<std::uint32_t>(insn.a) + 1u, openEnd);
        else
            readRange(static_cast<std::uint32_t>(insn.a) + 1u,
                      static_cast<std::uint32_t>(insn.a) + insn.b);
        if (insn.c == 0)
            write(insn.a); // dynamic result tuple: base register is statically known
        else
            writeRange(insn.a, static_cast<std::uint32_t>(insn.a) + insn.c - 1u);
        break;
    case Opcode::Return:
        if (insn.b == 0)
            readRange(insn.a, openEnd);
        else
            readRange(insn.a, static_cast<std::uint32_t>(insn.a) + insn.b - 1u);
        break;
    case Opcode::JumpIf: case Opcode::JumpIfNot:
        read(insn.a);
        break;
    case Opcode::JumpIfEq: case Opcode::JumpIfLe: case Opcode::JumpIfLt:
    case Opcode::JumpIfNotEq: case Opcode::JumpIfNotLe: case Opcode::JumpIfNotLt:
        read(insn.a); read(insn.aux & 0xffu);
        break;
    case Opcode::JumpXEqKNil: case Opcode::JumpXEqKB:
    case Opcode::JumpXEqKN: case Opcode::JumpXEqKS:
        read(insn.a);
        break;
    case Opcode::Add: case Opcode::Sub: case Opcode::Mul: case Opcode::Div:
    case Opcode::Mod: case Opcode::Pow: case Opcode::IDiv:
    case Opcode::And: case Opcode::Or:
        read(insn.b); read(insn.c); write(insn.a);
        break;
    case Opcode::AddK: case Opcode::SubK: case Opcode::MulK:
    case Opcode::DivK: case Opcode::ModK: case Opcode::PowK:
    case Opcode::AndK: case Opcode::OrK: case Opcode::IDivK:
        read(insn.b); write(insn.a);
        break;
    case Opcode::SubRk: case Opcode::DivRk:
        read(insn.c); write(insn.a);
        break;
    case Opcode::Concat:
        readRange(insn.b, static_cast<std::uint32_t>(insn.c) + 1u);
        write(insn.a);
        break;
    case Opcode::Not: case Opcode::Minus: case Opcode::Length:
        read(insn.b); write(insn.a);
        break;
    case Opcode::SetList:
        read(insn.a);
        if (insn.c == 0)
            readRange(insn.b, openEnd);
        else
            readRange(insn.b, static_cast<std::uint32_t>(insn.b) + insn.c - 1u);
        break;
    case Opcode::ForNPrep:
        read(insn.a); read(static_cast<std::uint32_t>(insn.a) + 1u);
        read(static_cast<std::uint32_t>(insn.a) + 2u);
        write(static_cast<std::uint32_t>(insn.a) + 2u);
        break;
    case Opcode::ForNLoop:
        read(insn.a); read(static_cast<std::uint32_t>(insn.a) + 1u);
        read(static_cast<std::uint32_t>(insn.a) + 2u);
        write(static_cast<std::uint32_t>(insn.a) + 2u);
        write(static_cast<std::uint32_t>(insn.a) + 3u);
        break;
    case Opcode::ForGLoop: {
        readRange(insn.a, static_cast<std::uint32_t>(insn.a) + 3u);
        const std::uint32_t variableCount = insn.aux & 0xffu;
        write(static_cast<std::uint32_t>(insn.a) + 2u);
        writeRange(static_cast<std::uint32_t>(insn.a) + 3u,
                   static_cast<std::uint32_t>(insn.a) + 3u + variableCount);
        break;
    }
    case Opcode::ForGPrep: case Opcode::ForGPrepInext: case Opcode::ForGPrepNext:
        readRange(insn.a, static_cast<std::uint32_t>(insn.a) + 3u);
        break;
    case Opcode::GetVarArgs:
        if (insn.b == 0)
            writeRange(insn.a, openEnd);
        else
            writeRange(insn.a, static_cast<std::uint32_t>(insn.a) + insn.b - 1u);
        break;
    case Opcode::Capture:
        // Luau capture type 0 = VAL, 1 = REF, 2 = UPVAL.
        if (insn.a == 0 || insn.a == 1) read(insn.b);
        break;
    case Opcode::FastCall1:
        read(insn.b);
        break;
    case Opcode::FastCall2:
        read(insn.b); read(insn.aux & 0xffu);
        break;
    case Opcode::FastCall2K:
        read(insn.b);
        break;
    case Opcode::FastCall3:
        read(insn.b); read(insn.aux & 0xffu); read((insn.aux >> 8u) & 0xffu);
        break;
    case Opcode::FastCall:
        // The following fallback CALL carries the register-window operands.
        break;
    case Opcode::Jump: case Opcode::JumpBack: case Opcode::JumpX:
        break;
    case Opcode::Unknown:
        break;
    }

    (void)fn;
    return access;
}

std::uint32_t appendValue(SsaAnalysis& out, std::uint32_t reg,
                          std::uint32_t version, std::uint32_t block,
                          std::uint32_t instruction, bool isPhi, bool liveIn) {
    const auto id = static_cast<std::uint32_t>(out.values.size());
    SsaValue value;
    value.id = id;
    value.reg = reg;
    value.version = version;
    value.definitionBlock = block;
    value.definitionInstruction = instruction;
    value.isPhi = isPhi;
    value.isLiveIn = liveIn;
    out.values.push_back(std::move(value));
    return id;
}

} // namespace

bool buildSsa(const Function& fn, const ControlFlowGraph& cfg,
              const DominatorInfo& dominators, SsaAnalysis& out,
              Diagnostics& diagnostics) {
    out = SsaAnalysis{};
    const std::size_t blockCount = cfg.blocks.size();
    const std::size_t instructionCount = fn.instructions.size();
    const std::uint32_t registerCount = fn.maxStackSize;

    out.instructions.resize(instructionCount);
    out.blockPhiValues.resize(blockCount);
    out.dominatorChildren.resize(blockCount);
    out.dominanceFrontier.resize(blockCount);

    if (blockCount == 0 || cfg.entryBlock == kNoBlock || registerCount == 0)
        return true;
    if (dominators.idom.size() != blockCount) {
        diagnostics.warning("IL4101", "SSA skipped: dominator information is incomplete");
        return true;
    }

    std::vector<std::unordered_set<std::uint32_t>> definingBlocks(registerCount);

    for (const auto& block : cfg.blocks) {
        if (!block.reachable) continue;
        for (const auto instructionIndex : block.instructionIndices) {
            if (instructionIndex >= instructionCount) continue;
            const auto access = getRegisterAccess(fn, fn.instructions[instructionIndex], registerCount);
            for (const auto reg : access.reads)
                (void)reg;
            for (const auto reg : access.writes) {
                definingBlocks[reg].insert(block.id);
            }
            // The exact SSA use/def IDs are assigned by the rename pass below.
            out.instructions[instructionIndex].uses.reserve(access.reads.size());
            out.instructions[instructionIndex].definitions.reserve(access.writes.size());
        }
    }

    // Dominator tree.
    for (std::uint32_t block = 0; block < blockCount; ++block) {
        if (!cfg.blocks[block].reachable || block == cfg.entryBlock) continue;
        const auto parent = dominators.idom[block];
        if (parent != kNoBlock && parent < blockCount && parent != block)
            out.dominatorChildren[parent].push_back(block);
    }

    // Dominance frontiers using the standard predecessor walk.
    for (std::uint32_t block = 0; block < blockCount; ++block) {
        if (!cfg.blocks[block].reachable || cfg.blocks[block].predecessors.size() < 2)
            continue;
        const auto stop = dominators.idom[block];
        for (const auto predecessor : cfg.blocks[block].predecessors) {
            if (predecessor >= blockCount || !cfg.blocks[predecessor].reachable) continue;
            std::uint32_t runner = predecessor;
            std::size_t guard = 0;
            while (runner != kNoBlock && runner != stop && runner < blockCount) {
                auto& frontier = out.dominanceFrontier[runner];
                if (std::find(frontier.begin(), frontier.end(), block) == frontier.end())
                    frontier.push_back(block);
                const auto parent = dominators.idom[runner];
                if (parent == runner || parent == kNoBlock) break;
                runner = parent;
                if (++guard > blockCount) break;
            }
        }
    }

    // Iterated dominance-frontier phi placement, independently per register.
    std::vector<std::unordered_set<std::uint32_t>> phiBlocks(registerCount);
    for (std::uint32_t reg = 0; reg < registerCount; ++reg) {
        std::deque<std::uint32_t> work;
        std::unordered_set<std::uint32_t> queued;
        for (const auto block : definingBlocks[reg]) {
            work.push_back(block);
            queued.insert(block);
        }
        while (!work.empty()) {
            const auto block = work.front();
            work.pop_front();
            for (const auto frontierBlock : out.dominanceFrontier[block]) {
                if (!phiBlocks[reg].insert(frontierBlock).second) continue;
                if (!definingBlocks[reg].count(frontierBlock) &&
                    queued.insert(frontierBlock).second)
                    work.push_back(frontierBlock);
            }
        }
    }

    std::vector<std::vector<std::uint32_t>> phiRegisters(blockCount);
    for (std::uint32_t reg = 0; reg < registerCount; ++reg) {
        for (const auto block : phiBlocks[reg])
            phiRegisters[block].push_back(reg);
    }

    std::vector<std::vector<std::uint32_t>> valueStacks(registerCount);
    std::vector<std::uint32_t> nextVersion(registerCount, 0);
    std::vector<std::uint32_t> liveInValues(registerCount, kNoSsaValue);

    // Allocate every phi up front. Predecessors can be visited before their
    // join block in dominator-tree order, and still need a stable destination
    // to receive their incoming value.
    for (std::uint32_t block = 0; block < blockCount; ++block) {
        if (!cfg.blocks[block].reachable) continue;
        for (const auto reg : phiRegisters[block]) {
            const auto id = appendValue(out, reg, nextVersion[reg]++,
                                        block, kNoInstruction, true, false);
            out.blockPhiValues[block].push_back(id);
            ++out.phiCount;
        }
    }

    auto currentValue = [&](std::uint32_t reg) -> std::uint32_t {
        if (reg >= registerCount) return kNoSsaValue;
        if (!valueStacks[reg].empty()) return valueStacks[reg].back();
        if (liveInValues[reg] == kNoSsaValue) {
            liveInValues[reg] = appendValue(out, reg, nextVersion[reg]++,
                                            kNoBlock, kNoInstruction, false, true);
        }
        return liveInValues[reg];
    };

    struct Frame {
        std::uint32_t block = kNoBlock;
        std::size_t nextChild = 0;
        bool entered = false;
        std::vector<std::uint32_t> pushedRegisters;
    };
    std::vector<Frame> stack;
    stack.push_back({cfg.entryBlock, 0, false, {}});

    while (!stack.empty()) {
        Frame& frame = stack.back();
        const std::uint32_t blockId = frame.block;
        if (blockId >= blockCount) {
            stack.pop_back();
            continue;
        }

        if (!frame.entered) {
            frame.entered = true;

            // Phi definitions dominate every ordinary instruction in the block.
            for (const auto id : out.blockPhiValues[blockId]) {
                const auto reg = out.values[id].reg;
                valueStacks[reg].push_back(id);
                frame.pushedRegisters.push_back(reg);
            }

            for (const auto instructionIndex : cfg.blocks[blockId].instructionIndices) {
                if (instructionIndex >= instructionCount) continue;
                auto& info = out.instructions[instructionIndex];
                const auto access = getRegisterAccess(
                    fn, fn.instructions[instructionIndex], registerCount);
                for (const auto reg : access.reads)
                    info.uses.push_back({reg, currentValue(reg)});
                for (const auto reg : access.writes) {
                    const auto id = appendValue(out, reg, nextVersion[reg]++,
                                                blockId, instructionIndex, false, false);
                    valueStacks[reg].push_back(id);
                    frame.pushedRegisters.push_back(reg);
                    info.definitions.push_back({reg, id});
                }
            }

            // Complete successor phi operands with the value visible on this edge.
            for (const auto successor : cfg.blocks[blockId].successors) {
                if (successor >= blockCount || !cfg.blocks[successor].reachable) continue;
                for (const auto phiId : out.blockPhiValues[successor]) {
                    if (phiId >= out.values.size()) continue;
                    const auto reg = out.values[phiId].reg;
                    // currentValue() may append a live-in SSA value and reallocate
                    // out.values. Resolve it before taking a reference to the phi.
                    const auto incomingValue = currentValue(reg);
                    out.values[phiId].incoming.push_back(
                        {blockId, incomingValue});
                }
            }
        }

        if (frame.nextChild < out.dominatorChildren[blockId].size()) {
            const auto child = out.dominatorChildren[blockId][frame.nextChild++];
            stack.push_back({child, 0, false, {}});
            continue;
        }

        for (auto it = frame.pushedRegisters.rbegin();
             it != frame.pushedRegisters.rend(); ++it) {
            if (*it < valueStacks.size() && !valueStacks[*it].empty())
                valueStacks[*it].pop_back();
        }
        stack.pop_back();
    }

    // The graph may contain malformed or disconnected predecessor edges. Keep
    // SSA useful, but surface incomplete phi inputs for diagnostics.
    for (std::uint32_t block = 0; block < out.blockPhiValues.size(); ++block) {
        for (const auto phiId : out.blockPhiValues[block]) {
            if (phiId >= out.values.size()) continue;
            const auto expected = static_cast<std::size_t>(std::count_if(
                cfg.blocks[block].predecessors.begin(),
                cfg.blocks[block].predecessors.end(), [&](std::uint32_t pred) {
                    return pred < blockCount && cfg.blocks[pred].reachable;
                }));
            if (out.values[phiId].incoming.size() != expected) {
                diagnostics.warning("IL4102", "SSA phi node has incomplete incoming edges in block " +
                                    std::to_string(block));
            }
        }
    }

    return true;
}

} // namespace ir
} // namespace insaneluau
