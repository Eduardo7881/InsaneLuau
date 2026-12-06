#pragma once

#include "AST.hpp"
#include "Diagnostics.hpp"

namespace insaneluau {
namespace output {

// Performs structural and lexical checks on the reconstructed AST before the
// source emitter runs. This is not a proof of runtime equivalence.
bool validateAst(const ast::Block& block, Diagnostics& diagnostics, bool isVararg = false);

// Reports unresolved LocalExpr references as non-fatal warnings. This is a
// scope-consistency audit, not a proof of runtime equivalence or type safety.
void validateAstSemantics(const ast::Block& block, Diagnostics& diagnostics,
                          bool isVararg = false);

} // namespace output
} // namespace insaneluau
