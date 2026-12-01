#pragma once

#include "Bytecode.hpp"
#include "Diagnostics.hpp"
#include "IR.hpp"

namespace insaneluau {
namespace ir {

// Decode every prototype's raw instruction words into IR instructions.
// Auxiliary words are consumed according to the per-opcode specification
// pinned to Luau 0.636. Unknown raw opcodes produce IL3001 and abort.
bool decodeChunk(const bytecode::Chunk& chunk, Module& out,
                 Diagnostics& diagnostics);

} // namespace ir
} // namespace insaneluau
