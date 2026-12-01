#include "InsaneLuau/IR.hpp"

#include <cstdint>

namespace insaneluau {
namespace ir {

// Set confirmed against Luau/Compiler/src/BytecodeBuilder.cpp `isJumpD`.
bool isJumpD(Opcode op) noexcept {
    switch (op) {
    case Opcode::Jump:
    case Opcode::JumpBack:
    case Opcode::JumpIf:
    case Opcode::JumpIfNot:
    case Opcode::JumpIfEq:
    case Opcode::JumpIfLe:
    case Opcode::JumpIfLt:
    case Opcode::JumpIfNotEq:
    case Opcode::JumpIfNotLe:
    case Opcode::JumpIfNotLt:
    case Opcode::ForNPrep:
    case Opcode::ForNLoop:
    case Opcode::ForGPrep:
    case Opcode::ForGLoop:
    case Opcode::ForGPrepInext:
    case Opcode::ForGPrepNext:
    case Opcode::JumpXEqKNil:
    case Opcode::JumpXEqKB:
    case Opcode::JumpXEqKN:
    case Opcode::JumpXEqKS:
        return true;
    default:
        return false;
    }
}

bool isFastCall(Opcode op) noexcept {
    switch (op) {
    case Opcode::FastCall:
    case Opcode::FastCall1:
    case Opcode::FastCall2:
    case Opcode::FastCall2K:
    case Opcode::FastCall3:
        return true;
    default:
        return false;
    }
}

bool isSkipC(Opcode op) noexcept {
    return op == Opcode::LoadB;
}

// Verified against upstream `getJumpTarget`:
//   isJumpD(op)                      -> pc + D + 1
//   isFastCall(op)                   -> pc + C + 2
//   isSkipC(op) && C != 0            -> pc + C + 1
//   op == JUMPX                      -> pc + E + 1
std::int64_t getJumpTarget(const Instruction& insn) noexcept {
    if (isJumpD(insn.opcode))
        return static_cast<std::int64_t>(insn.pc) + insn.d + 1;
    if (insn.opcode == Opcode::JumpX)
        return static_cast<std::int64_t>(insn.pc) + insn.e + 1;
    if (isFastCall(insn.opcode))
        return static_cast<std::int64_t>(insn.pc) + insn.c + 2;
    if (isSkipC(insn.opcode) && insn.c != 0)
        return static_cast<std::int64_t>(insn.pc) + insn.c + 1;
    return -1;
}

BranchKind classifyBranch(const Instruction& insn) noexcept {
    // LOADB uses C as an unconditional skip count when nonzero.
    if (isSkipC(insn.opcode) && insn.c != 0)
        return BranchKind::Unconditional;

    switch (insn.opcode) {
    case Opcode::Return:
        return BranchKind::Return;

    // Unconditional single-target jumps.
    case Opcode::Jump:
    case Opcode::JumpBack:
    case Opcode::JumpX:
    // Generic FORGPREP jumps to FORGLOOP for the first iteration. The CFG
    // builder models its source-level entry edge as a fallthrough edge.
    case Opcode::ForGPrep:
    case Opcode::ForGPrepInext:
    case Opcode::ForGPrepNext:
        return BranchKind::Unconditional;

    // Conditional two-target jumps.
    // FORNPREP skips the loop when the initial numeric range is empty;
    // otherwise execution falls through into the first iteration.
    case Opcode::ForNPrep:
    case Opcode::JumpIf:
    case Opcode::JumpIfNot:
    case Opcode::JumpIfEq:
    case Opcode::JumpIfLe:
    case Opcode::JumpIfLt:
    case Opcode::JumpIfNotEq:
    case Opcode::JumpIfNotLe:
    case Opcode::JumpIfNotLt:
    case Opcode::JumpXEqKNil:
    case Opcode::JumpXEqKB:
    case Opcode::JumpXEqKN:
    case Opcode::JumpXEqKS:
    // Loop tail: jump back to body on continue, else fall through.
    case Opcode::ForNLoop:
    case Opcode::ForGLoop:
        return BranchKind::Conditional;

    case Opcode::FastCall:
    case Opcode::FastCall1:
    case Opcode::FastCall2:
    case Opcode::FastCall2K:
    case Opcode::FastCall3:
        return BranchKind::FastCall;

    default:
        return BranchKind::None;
    }
}

std::uint32_t functionCodeWordCount(const Function& fn) noexcept {
    std::uint32_t maxWord = 0;
    for (const auto& insn : fn.instructions) {
        const std::uint32_t end = insn.pc + insn.size;
        if (end > maxWord) maxWord = end;
    }
    return maxWord;
}

} // namespace ir
} // namespace insaneluau
