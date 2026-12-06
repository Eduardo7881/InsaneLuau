#include "InsaneLuau/Decompiler.hpp"
#include "InsaneLuau/Diagnostics.hpp"
#include "InsaneLuau/Validation.hpp"
#include "InsaneLuau/Naming.hpp"

#include <unordered_set>

#if defined(INSANELUAU_WITH_LUAU_VALIDATION)
#include "Luau/Allocator.h"
#include "Luau/Ast.h"
#include "Luau/ParseOptions.h"
#include "Luau/ParseResult.h"
#include "Luau/Parser.h"
#endif

namespace insaneluau {
namespace output {

namespace {

struct AstValidationContext {
    Diagnostics& diagnostics;
    bool vararg = false;
    unsigned loopDepth = 0;
    std::unordered_set<const ast::FunctionExpr*> activeFunctions;
};

void astError(AstValidationContext& context, const std::string& message) {
    context.diagnostics.error("IL6002", "Reconstructed AST is not structurally valid: " + message);
}

bool validName(const std::string& name) {
    return naming::isValidIdentifier(name);
}

bool validateExpr(const ast::ExprPtr& expression, AstValidationContext& context,
                  bool allowMultret = false);
bool validateBlock(const ast::Block& block, AstValidationContext& context);

bool isMultretExpression(const ast::ExprPtr& expression) {
    if (!expression) return false;
    if (expression->kind == ast::ExprKind::Vararg) return true;
    if (expression->kind == ast::ExprKind::Call)
        return static_cast<const ast::CallExpr&>(*expression).multret;
    if (expression->kind == ast::ExprKind::MethodCall)
        return static_cast<const ast::MethodCallExpr&>(*expression).multret;
    return false;
}

bool validateExprList(const std::vector<ast::ExprPtr>& expressions,
                      AstValidationContext& context,
                      bool allowFinalMultret = true) {
    bool valid = true;
    for (std::size_t index = 0; index < expressions.size(); ++index) {
        const bool finalPosition = index + 1 == expressions.size();
        const bool allow = allowFinalMultret && finalPosition;
        if (isMultretExpression(expressions[index]) && !allow) {
            astError(context,
                "a multiple-return expression appears before the final position of an expression list");
            valid = false;
        }
        valid = validateExpr(expressions[index], context, allow) && valid;
    }
    return valid;
}

bool validateFunction(const ast::FunctionExpr& function, AstValidationContext& context) {
    if (!context.activeFunctions.insert(&function).second) return true;

    std::unordered_set<std::string> parameters;
    bool valid = true;
    for (const auto& parameter : function.params) {
        if (!validName(parameter)) {
            astError(context, "invalid function parameter name '" + parameter + "'");
            valid = false;
        } else if (!parameters.insert(parameter).second) {
            astError(context, "duplicate function parameter '" + parameter + "'");
            valid = false;
        }
    }

    AstValidationContext nested{context.diagnostics, function.vararg, 0, context.activeFunctions};
    if (!validateBlock(function.body, nested)) valid = false;
    context.activeFunctions.erase(&function);
    return valid;
}

bool validateExpr(const ast::ExprPtr& expression, AstValidationContext& context,
                  bool allowMultret) {
    if (!expression) {
        astError(context, "a required expression is null");
        return false;
    }
    bool valid = true;
    if (isMultretExpression(expression) && !allowMultret) {
        astError(context,
            "a multiple-return expression appears in a single-value expression context");
        valid = false;
    }
    switch (expression->kind) {
    case ast::ExprKind::Vararg:
        if (!context.vararg) {
            astError(context, "vararg expression appears outside a variadic function");
            valid = false;
        }
        break;
    case ast::ExprKind::Local: {
        const auto& name = static_cast<const ast::LocalExpr&>(*expression).name;
        if (!validName(name)) { astError(context, "invalid local name '" + name + "'"); valid = false; }
        break;
    }
    case ast::ExprKind::Upvalue: {
        const auto& name = static_cast<const ast::UpvalueExpr&>(*expression).name;
        if (!validName(name)) { astError(context, "invalid upvalue name '" + name + "'"); valid = false; }
        break;
    }
    case ast::ExprKind::Global: {
        const auto& name = static_cast<const ast::GlobalExpr&>(*expression).name;
        if (name.empty()) { astError(context, "empty global reference"); valid = false; }
        break;
    }
    case ast::ExprKind::Index: {
        const auto& index = static_cast<const ast::IndexExpr&>(*expression);
        valid = validateExpr(index.table, context) && valid;
        valid = validateExpr(index.key, context) && valid;
        break;
    }
    case ast::ExprKind::Call: {
        const auto& call = static_cast<const ast::CallExpr&>(*expression);
        valid = validateExpr(call.callee, context) && valid;
        valid = validateExprList(call.args, context) && valid;
        break;
    }
    case ast::ExprKind::MethodCall: {
        const auto& call = static_cast<const ast::MethodCallExpr&>(*expression);
        valid = validateExpr(call.self, context) && valid;
        if (!validName(call.method)) {
            astError(context, "invalid method name '" + call.method + "'");
            valid = false;
        }
        valid = validateExprList(call.args, context) && valid;
        break;
    }
    case ast::ExprKind::Binary: {
        const auto& binary = static_cast<const ast::BinaryExpr&>(*expression);
        valid = validateExpr(binary.lhs, context) && valid;
        valid = validateExpr(binary.rhs, context) && valid;
        break;
    }
    case ast::ExprKind::Unary: {
        const auto& unary = static_cast<const ast::UnaryExpr&>(*expression);
        valid = validateExpr(unary.operand, context) && valid;
        break;
    }
    case ast::ExprKind::Table: {
        const auto& table = static_cast<const ast::TableExpr&>(*expression);
        for (std::size_t index = 0; index < table.fields.size(); ++index) {
            const auto& field = table.fields[index];
            if (!field.arrayLike) valid = validateExpr(field.key, context) && valid;
            const bool finalArrayField = field.arrayLike && index + 1 == table.fields.size();
            if (isMultretExpression(field.value) && !finalArrayField) {
                astError(context,
                    "a multiple-return expression in a table constructor must be the final array field");
                valid = false;
            }
            valid = validateExpr(field.value, context, finalArrayField) && valid;
        }
        break;
    }
    case ast::ExprKind::Function:
        valid = validateFunction(static_cast<const ast::FunctionExpr&>(*expression), context) && valid;
        break;
    default:
        break;
    }
    return valid;
}

bool validateBlock(const ast::Block& block, AstValidationContext& context) {
    bool valid = true;
    for (const auto& statement : block) {
        if (!statement) {
            astError(context, "null statement in block");
            valid = false;
            continue;
        }
        switch (statement->kind) {
        case ast::StmtKind::LocalAssign: {
            const auto& assignment = static_cast<const ast::LocalAssignStmt&>(*statement);
            std::unordered_set<std::string> names;
            if (assignment.names.empty()) { astError(context, "local declaration has no names"); valid = false; }
            for (const auto& name : assignment.names) {
                if (!validName(name)) { astError(context, "invalid local declaration name '" + name + "'"); valid = false; }
                if (!names.insert(name).second) { astError(context, "duplicate local declaration name '" + name + "'"); valid = false; }
            }
            valid = validateExprList(assignment.values, context) && valid;
            break;
        }
        case ast::StmtKind::Assign: {
            const auto& assignment = static_cast<const ast::AssignStmt&>(*statement);
            if (assignment.targets.empty() || assignment.values.empty()) {
                astError(context, "assignment has an empty target or value list"); valid = false;
            }
            for (const auto& target : assignment.targets) {
                if (!target || (target->kind != ast::ExprKind::Local &&
                    target->kind != ast::ExprKind::Upvalue && target->kind != ast::ExprKind::Index)) {
                    astError(context, "assignment target is not assignable"); valid = false;
                } else valid = validateExpr(target, context) && valid;
            }
            valid = validateExprList(assignment.values, context) && valid;
            break;
        }
        case ast::StmtKind::CallStmt: {
            const auto& call = static_cast<const ast::CallStmt&>(*statement);
            if (!call.call || (call.call->kind != ast::ExprKind::Call && call.call->kind != ast::ExprKind::MethodCall)) {
                astError(context, "call statement does not contain a call expression"); valid = false;
            } else valid = validateExpr(call.call, context) && valid;
            break;
        }
        case ast::StmtKind::If: {
            const auto& branch = static_cast<const ast::IfStmt&>(*statement);
            if (branch.branches.empty()) { astError(context, "if statement has no branches"); valid = false; }
            for (const auto& arm : branch.branches) {
                valid = validateExpr(arm.first, context) && valid;
                valid = validateBlock(arm.second, context) && valid;
            }
            if (branch.hasElse) valid = validateBlock(branch.elseBody, context) && valid;
            break;
        }
        case ast::StmtKind::While: {
            const auto& loop = static_cast<const ast::WhileStmt&>(*statement);
            valid = validateExpr(loop.condition, context) && valid;
            ++context.loopDepth; valid = validateBlock(loop.body, context) && valid; --context.loopDepth;
            break;
        }
        case ast::StmtKind::Repeat: {
            const auto& loop = static_cast<const ast::RepeatStmt&>(*statement);
            ++context.loopDepth; valid = validateBlock(loop.body, context) && valid; --context.loopDepth;
            valid = validateExpr(loop.condition, context) && valid;
            break;
        }
        case ast::StmtKind::NumericFor: {
            const auto& loop = static_cast<const ast::NumericForStmt&>(*statement);
            if (!validName(loop.var)) { astError(context, "invalid numeric-for variable '" + loop.var + "'"); valid = false; }
            valid = validateExpr(loop.init, context) && valid;
            valid = validateExpr(loop.limit, context) && valid;
            if (loop.step) valid = validateExpr(loop.step, context) && valid;
            ++context.loopDepth; valid = validateBlock(loop.body, context) && valid; --context.loopDepth;
            break;
        }
        case ast::StmtKind::GenericFor: {
            const auto& loop = static_cast<const ast::GenericForStmt&>(*statement);
            std::unordered_set<std::string> names;
            if (loop.vars.empty() || loop.exprs.empty()) { astError(context, "generic-for has no variables or iterator expressions"); valid = false; }
            for (const auto& name : loop.vars) {
                if (!validName(name)) { astError(context, "invalid generic-for variable '" + name + "'"); valid = false; }
                if (!names.insert(name).second) { astError(context, "duplicate generic-for variable '" + name + "'"); valid = false; }
            }
            valid = validateExprList(loop.exprs, context) && valid;
            ++context.loopDepth; valid = validateBlock(loop.body, context) && valid; --context.loopDepth;
            break;
        }
        case ast::StmtKind::Return: {
            const auto& result = static_cast<const ast::ReturnStmt&>(*statement);
            valid = validateExprList(result.values, context) && valid;
            break;
        }
        case ast::StmtKind::Break:
        case ast::StmtKind::Continue:
            if (context.loopDepth == 0) {
                astError(context, statement->kind == ast::StmtKind::Break
                    ? "break appears outside a loop" : "continue appears outside a loop");
                valid = false;
            }
            break;
        case ast::StmtKind::Do:
            valid = validateBlock(static_cast<const ast::DoStmt&>(*statement).body, context) && valid;
            break;
        case ast::StmtKind::FunctionDecl: {
            const auto& declaration = static_cast<const ast::FunctionDeclStmt&>(*statement);
            if (!declaration.fn) { astError(context, "function declaration has no function body"); valid = false; }
            if (!declaration.name.empty() && !validName(declaration.name)) {
                astError(context, "invalid function declaration name '" + declaration.name + "'"); valid = false;
            }
            if (declaration.fn) valid = validateFunction(*declaration.fn, context) && valid;
            break;
        }
        case ast::StmtKind::Label:
            break;
        }
    }
    return valid;
}

} // namespace

bool validateAst(const ast::Block& block, Diagnostics& diagnostics, bool isVararg) {
    AstValidationContext context{diagnostics, isVararg, 0, {}};
    return validateBlock(block, context);
}

} // namespace output
} // namespace insaneluau

#if defined(INSANELUAU_WITH_LUAU_VALIDATION)

namespace insaneluau {
namespace output {

bool validateLuauSource(const std::string& source, Diagnostics& diagnostics) {
    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseOptions options;
    options.captureComments = false;
    options.allowDeclarationSyntax = false;

    Luau::ParseResult result = Luau::Parser::parse(
        source.data(), source.size(), names, allocator, options);

    if (!result.errors.empty()) {
        for (const auto& e : result.errors) {
            diagnostics.error("IL6001",
                std::string("Generated source failed Luau parse: ") +
                e.getMessage());
        }
        return false;
    }
    return true;
}

} // namespace output
} // namespace insaneluau

#else

namespace insaneluau {
namespace output {

bool validateLuauSource(const std::string&, Diagnostics& diagnostics) {
    diagnostics.error(
        "IL6000",
        "Luau parser validation is unavailable in this build; configure with "
        "INSANELUAU_WITH_LUAU_VALIDATION=ON");
    return false;
}

} // namespace output
} // namespace insaneluau

#endif
