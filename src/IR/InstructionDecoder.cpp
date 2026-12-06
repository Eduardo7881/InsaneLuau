#include "InsaneLuau/InstructionDecoder.hpp"

#include <string>

namespace insaneluau {
namespace ir {

namespace {

struct OpInfo {
    Opcode   opcode;
    Encoding encoding;
    bool     hasAux;
};

// Raw opcode values pinned to Luau 0.636 (Common/include/Luau/Bytecode.h).
// If the pinned Luau revision is changed, this table MUST be re-verified
// against the new Bytecode.h; a mismatch surfaces as IL3001 at runtime.
bool lookup(std::uint8_t raw, OpInfo& out) {
    switch (raw) {
    case 0:  out = {Opcode::Nop,          Encoding::ABC, false}; return true;
    case 1:  out = {Opcode::Break,        Encoding::ABC, false}; return true;
    case 2:  out = {Opcode::LoadNil,      Encoding::ABC, false}; return true;
    case 3:  out = {Opcode::LoadB,        Encoding::ABC, false}; return true;
    case 4:  out = {Opcode::LoadN,        Encoding::AD,  false}; return true;
    case 5:  out = {Opcode::LoadK,        Encoding::AD,  false}; return true;
    case 6:  out = {Opcode::Move,         Encoding::ABC, false}; return true;
    case 7:  out = {Opcode::GetGlobal,    Encoding::ABC, true }; return true;
    case 8:  out = {Opcode::SetGlobal,    Encoding::ABC, true }; return true;
    case 9:  out = {Opcode::GetUpval,     Encoding::ABC, false}; return true;
    case 10: out = {Opcode::SetUpval,     Encoding::ABC, false}; return true;
    case 11: out = {Opcode::CloseUpvals,  Encoding::ABC, false}; return true;
    case 12: out = {Opcode::GetImport,    Encoding::AD,  true }; return true;
    case 13: out = {Opcode::GetTable,     Encoding::ABC, false}; return true;
    case 14: out = {Opcode::SetTable,     Encoding::ABC, false}; return true;
    case 15: out = {Opcode::GetTableKs,   Encoding::ABC, true }; return true;
    case 16: out = {Opcode::SetTableKs,   Encoding::ABC, true }; return true;
    case 17: out = {Opcode::GetTableN,    Encoding::ABC, false}; return true;
    case 18: out = {Opcode::SetTableN,    Encoding::ABC, false}; return true;
    case 19: out = {Opcode::NewClosure,   Encoding::AD,  false}; return true;
    case 20: out = {Opcode::NameCall,     Encoding::ABC, true }; return true;
    case 21: out = {Opcode::Call,         Encoding::ABC, false}; return true;
    case 22: out = {Opcode::Return,       Encoding::ABC, false}; return true;
    case 23: out = {Opcode::Jump,         Encoding::AD,  false}; return true;
    case 24: out = {Opcode::JumpBack,     Encoding::AD,  false}; return true;
    case 25: out = {Opcode::JumpIf,       Encoding::AD,  false}; return true;
    case 26: out = {Opcode::JumpIfNot,    Encoding::AD,  false}; return true;
    case 27: out = {Opcode::JumpIfEq,     Encoding::AD,  true }; return true;
    case 28: out = {Opcode::JumpIfLe,     Encoding::AD,  true }; return true;
    case 29: out = {Opcode::JumpIfLt,     Encoding::AD,  true }; return true;
    case 30: out = {Opcode::JumpIfNotEq,  Encoding::AD,  true }; return true;
    case 31: out = {Opcode::JumpIfNotLe,  Encoding::AD,  true }; return true;
    case 32: out = {Opcode::JumpIfNotLt,  Encoding::AD,  true }; return true;
    case 33: out = {Opcode::Add,          Encoding::ABC, false}; return true;
    case 34: out = {Opcode::Sub,          Encoding::ABC, false}; return true;
    case 35: out = {Opcode::Mul,          Encoding::ABC, false}; return true;
    case 36: out = {Opcode::Div,          Encoding::ABC, false}; return true;
    case 37: out = {Opcode::Mod,          Encoding::ABC, false}; return true;
    case 38: out = {Opcode::Pow,          Encoding::ABC, false}; return true;
    case 39: out = {Opcode::AddK,         Encoding::ABC, false}; return true;
    case 40: out = {Opcode::SubK,         Encoding::ABC, false}; return true;
    case 41: out = {Opcode::MulK,         Encoding::ABC, false}; return true;
    case 42: out = {Opcode::DivK,         Encoding::ABC, false}; return true;
    case 43: out = {Opcode::ModK,         Encoding::ABC, false}; return true;
    case 44: out = {Opcode::PowK,         Encoding::ABC, false}; return true;
    case 45: out = {Opcode::And,          Encoding::ABC, false}; return true;
    case 46: out = {Opcode::Or,           Encoding::ABC, false}; return true;
    case 47: out = {Opcode::AndK,         Encoding::ABC, false}; return true;
    case 48: out = {Opcode::OrK,          Encoding::ABC, false}; return true;
    case 49: out = {Opcode::Concat,       Encoding::ABC, false}; return true;
    case 50: out = {Opcode::Not,          Encoding::ABC, false}; return true;
    case 51: out = {Opcode::Minus,        Encoding::ABC, false}; return true;
    case 52: out = {Opcode::Length,       Encoding::ABC, false}; return true;
    case 53: out = {Opcode::NewTable,     Encoding::ABC, true }; return true;
    case 54: out = {Opcode::DupTable,     Encoding::AD,  false}; return true;
    case 55: out = {Opcode::SetList,      Encoding::ABC, true }; return true;
    case 56: out = {Opcode::ForNPrep,     Encoding::AD,  false}; return true;
    case 57: out = {Opcode::ForNLoop,     Encoding::AD,  false}; return true;
    case 58: out = {Opcode::ForGLoop,     Encoding::AD,  true }; return true;
    case 59: out = {Opcode::ForGPrepInext,Encoding::AD,  false}; return true;
    case 60: out = {Opcode::FastCall3,    Encoding::ABC, true }; return true;
    case 61: out = {Opcode::ForGPrepNext, Encoding::AD,  false}; return true;
    case 62: out = {Opcode::NativeCall,   Encoding::ABC, false}; return true;
    case 63: out = {Opcode::GetVarArgs,   Encoding::ABC, false}; return true;
    case 64: out = {Opcode::DupClosure,   Encoding::AD,  false}; return true;
    case 65: out = {Opcode::PrepVarArgs,  Encoding::ABC, false}; return true;
    case 66: out = {Opcode::LoadKx,       Encoding::ABC, true }; return true;
    case 67: out = {Opcode::JumpX,        Encoding::E,   false}; return true;
    case 68: out = {Opcode::FastCall,     Encoding::ABC, false}; return true;
    case 69: out = {Opcode::Coverage,     Encoding::E,   false}; return true;
    case 70: out = {Opcode::Capture,      Encoding::ABC, false}; return true;
    case 71: out = {Opcode::SubRk,        Encoding::ABC, false}; return true;
    case 72: out = {Opcode::DivRk,        Encoding::ABC, false}; return true;
    case 73: out = {Opcode::FastCall1,    Encoding::ABC, false}; return true;
    case 74: out = {Opcode::FastCall2,    Encoding::ABC, true }; return true;
    case 75: out = {Opcode::FastCall2K,   Encoding::ABC, true }; return true;
    case 76: out = {Opcode::ForGPrep,     Encoding::AD,  false}; return true;
    case 77: out = {Opcode::JumpXEqKNil,  Encoding::AD,  true }; return true;
    case 78: out = {Opcode::JumpXEqKB,    Encoding::AD,  true }; return true;
    case 79: out = {Opcode::JumpXEqKN,    Encoding::AD,  true }; return true;
    case 80: out = {Opcode::JumpXEqKS,    Encoding::AD,  true }; return true;
    case 81: out = {Opcode::IDiv,         Encoding::ABC, false}; return true;
    case 82: out = {Opcode::IDivK,        Encoding::ABC, false}; return true;
    // Luau bytecode v9: userdata-field instructions share the semantics of
    // their generic table counterparts. AUX carries key constant in low 16 bits
    // and a VM cache slot in the upper 16 bits.
    case 83: out = {Opcode::GetTableKs,   Encoding::ABC, true }; return true;
    case 84: out = {Opcode::SetTableKs,   Encoding::ABC, true }; return true;
    case 85: out = {Opcode::NameCall,     Encoding::ABC, true }; return true;
    default: return false;
    }
}

bool decodeOne(const bytecode::Prototype& proto, std::uint32_t& pc,
               Instruction& out, Diagnostics& diag,
               std::uint32_t functionId) {
    const std::uint32_t raw = proto.code[pc];
    const std::uint8_t  op  = static_cast<std::uint8_t>(raw & 0xff);

    OpInfo info{};
    if (!lookup(op, info)) {
        diag.error("IL3001",
            "Unknown raw opcode " + std::to_string(op) +
            " at word " + std::to_string(pc) +
            " in function #" + std::to_string(functionId));
        return false;
    }

    out = Instruction{};
    out.opcode   = info.opcode;
    out.encoding = info.encoding;
    out.hasAux   = info.hasAux;
    out.pc       = pc;
    out.a = static_cast<std::uint8_t>((raw >> 8) & 0xff);
    out.b = static_cast<std::uint8_t>((raw >> 16) & 0xff);
    out.c = static_cast<std::uint8_t>((raw >> 24) & 0xff);

    if (info.encoding == Encoding::AD) {
        out.d = static_cast<std::int32_t>(raw) >> 16;   // sign-extend 16-bit
    } else if (info.encoding == Encoding::E) {
        out.e = static_cast<std::int32_t>(raw) >> 8;    // sign-extend 24-bit
    }

    std::uint32_t consumed = 1;

    if (info.hasAux) {
        if (pc + 1 >= proto.code.size()) {
            diag.error("IL3002",
                "Auxiliary word missing for opcode " + std::to_string(op) +
                " at word " + std::to_string(pc) +
                " in function #" + std::to_string(functionId));
            return false;
        }
        out.aux = proto.code[pc + 1];
        if (op >= 83 && op <= 85)
            out.aux &= 0xFFFFu; // strip the 16-bit runtime cache-slot hint
        consumed = 2;
    }

    // Special case: NEWCLOSURE is followed by exactly one CAPTURE per upvalue.
    // The CAPTURE instructions are decoded normally on subsequent iterations.

    out.size = static_cast<std::uint8_t>(consumed);
    pc += consumed;
    return true;
}

} // namespace

bool decodeChunk(const bytecode::Chunk& chunk, Module& out,
                 Diagnostics& diagnostics) {
    out.functions.clear();
    out.functions.reserve(chunk.prototypes.size());

    for (std::uint32_t i = 0; i < chunk.prototypes.size(); ++i) {
        const auto& proto = *chunk.prototypes[i];
        Function fn;
        fn.id           = proto.bytecodeId;
        fn.maxStackSize = proto.maxStackSize;
        fn.numParams    = proto.numParams;
        fn.numUpvalues  = proto.numUpvalues;
        fn.isVararg     = proto.isVararg;
        fn.flags        = proto.flags;
        fn.childFunctionIndices = proto.childIndices;

        fn.instructions.reserve(proto.code.size());
        std::uint32_t pc = 0;
        while (pc < proto.code.size()) {
            Instruction insn;
            if (!decodeOne(proto, pc, insn, diagnostics, i)) return false;
            fn.instructions.push_back(insn);
        }

        if (fn.instructions.size() > chunk.prototypes[i]->code.size()) {
            diagnostics.error("IL3003",
                "Decoded instruction count exceeds word count in function #" +
                std::to_string(i));
            return false;
        }

        out.functions.push_back(std::move(fn));
    }

    out.mainFunctionIndex = chunk.mainProtoIndex;
    return !diagnostics.hasErrors();
}

} // namespace ir
} // namespace insaneluau
