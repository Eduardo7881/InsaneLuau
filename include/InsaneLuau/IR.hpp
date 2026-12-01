#pragma once

#include <cstdint>
#include <vector>

#include "Bytecode.hpp"

namespace insaneluau {
namespace ir {

// Version-independent semantic opcode. No raw Luau bytecode value appears
// below this layer.
enum class Opcode : std::uint8_t {
    Unknown = 0,
    Nop, Break, LoadNil, LoadB, LoadN, LoadK, Move,
    GetGlobal, SetGlobal, GetUpval, SetUpval, CloseUpvals, GetImport,
    GetTable, SetTable, GetTableKs, SetTableKs, GetTableN, SetTableN,
    NewClosure, NameCall, Call, Return,
    Jump, JumpBack, JumpIf, JumpIfNot,
    JumpIfEq, JumpIfLe, JumpIfLt, JumpIfNotEq, JumpIfNotLe, JumpIfNotLt,
    Add, Sub, Mul, Div, Mod, Pow,
    AddK, SubK, MulK, DivK, ModK, PowK,
    And, Or, AndK, OrK, Concat,
    Not, Minus, Length,
    NewTable, DupTable, SetList,
    ForNPrep, ForNLoop, ForGLoop,
    ForGPrepInext, FastCall3, ForGPrepNext, NativeCall,
    GetVarArgs, DupClosure, PrepVarArgs, LoadKx, JumpX,
    FastCall, Coverage, Capture,
    SubRk, DivRk,
    FastCall1, FastCall2, FastCall2K,
    ForGPrep,
    JumpXEqKNil, JumpXEqKB, JumpXEqKN, JumpXEqKS,
    IDiv, IDivK,
};

enum class Encoding : std::uint8_t { ABC, AD, E };

struct Instruction {
    Opcode   opcode   = Opcode::Unknown;
    Encoding encoding = Encoding::ABC;
    bool     hasAux   = false;

    std::uint8_t  a = 0, b = 0, c = 0;
    std::int32_t  d = 0;   // AD operand (signed 16-bit)
    std::int32_t  e = 0;   // E operand  (signed 24-bit)
    std::uint32_t aux = 0;

    std::uint32_t pc   = 0;   // word index of the header
    std::uint8_t  size = 1;   // words consumed (1 or 2)
};

struct Function {
    std::uint32_t id            = 0;
    std::uint8_t  maxStackSize  = 0;
    std::uint8_t  numParams     = 0;
    std::uint8_t  numUpvalues   = 0;
    std::uint8_t  isVararg      = 0;
    std::uint8_t  flags         = 0;

    std::vector<Instruction> instructions;
    std::vector<std::uint32_t> childFunctionIndices;
};

struct Module {
    std::vector<Function> functions;
    std::uint32_t         mainFunctionIndex = 0;
};

// -----------------------------------------------------------------------------
// Branch classification
// -----------------------------------------------------------------------------
enum class BranchKind : std::uint8_t {
    None = 0,        // straight-line; successor at pc + size
    Unconditional,   // single successor at target
    Conditional,     // two successors: target and pc + size
    FastCall,        // two successors: pc + instruction size (slow) and jump target (merge)
    Return,          // no successors
};

bool isJumpD(Opcode op) noexcept;
bool isFastCall(Opcode op) noexcept;
bool isSkipC(Opcode op) noexcept;

// Returns -1 if the instruction is not a jump.
std::int64_t getJumpTarget(const Instruction& insn) noexcept;

BranchKind classifyBranch(const Instruction& insn) noexcept;

// Highest word index touched by the function's instructions (pc + size).
std::uint32_t functionCodeWordCount(const Function& fn) noexcept;

} // namespace ir
} // namespace insaneluau
