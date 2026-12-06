#pragma once

#include "AST.hpp"
#include "Analysis.hpp"
#include "Bytecode.hpp"
#include "Diagnostics.hpp"
#include "IR.hpp"
#include "Naming.hpp"
#include "Options.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace insaneluau {
namespace reconstruction {

struct FunctionContext {
    const ir::Function*            irFn   = nullptr;
    const ir::ControlFlowAnalysis* cfa    = nullptr;
    const bytecode::Prototype*     proto  = nullptr;
    const bytecode::Chunk*         chunk  = nullptr;
    const Options*                 options = nullptr;
    Diagnostics*                   diagnostics = nullptr;
    std::uint32_t                  fnIndex = 0;

    naming::NamingContext                        naming;
    std::vector<std::shared_ptr<ast::FunctionExpr>> childFunctions;
    const std::vector<std::shared_ptr<ast::FunctionExpr>>* moduleFunctions = nullptr;
    // Register expressions captured at the end of each basic block, used to
    // rebuild conditions without replacing expressions with generic locals.
    std::vector<std::vector<ast::ExprPtr>> branchRegisterValues;

    // Debug name for the child proto, if any.
    std::string functionName;
};

bool reconstructModule(const ir::Module& module,
                       const ir::ModuleAnalysis& analysis,
                       const bytecode::Chunk& chunk,
                       const Options& options,
                       Diagnostics& diagnostics,
                       ast::Block& outMain,
                       std::vector<std::shared_ptr<ast::FunctionExpr>>& outFunctions);

// Simplifies only expressions whose result is provable from pure literals.
// IntegerExpr values remain exact and are never coerced to double.
ast::ExprPtr simplifyExpression(ast::ExprPtr expression);
ast::Block buildFunctionStraightLine(FunctionContext& ctx);
std::vector<ast::Block> buildFunctionBlockBodies(FunctionContext& ctx);

// Extract a human-friendly function name from the proto's debugname or
// its child-proto role. Empty if unavailable.
std::string inferFunctionName(const bytecode::Prototype& proto,
                              const bytecode::Chunk& chunk);

} // namespace reconstruction
} // namespace insaneluau
