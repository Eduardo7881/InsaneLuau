#include "InsaneLuau/Validation.hpp"

#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace insaneluau {
namespace output {
namespace {

class ScopeValidator {
public:
    explicit ScopeValidator(Diagnostics& diagnostics) : diagnostics_(diagnostics) {}

    void validate(const ast::Block& block, bool vararg) {
        scopes_.emplace_back();
        validateStatements(block, vararg);
        scopes_.pop_back();
    }

private:
    Diagnostics& diagnostics_;
    std::vector<std::unordered_set<std::string>> scopes_;
    std::unordered_set<std::string> reported_;

    void pushScope() { scopes_.emplace_back(); }
    void popScope() { if (!scopes_.empty()) scopes_.pop_back(); }

    void declare(const std::string& name) {
        if (!scopes_.empty() && !name.empty()) scopes_.back().insert(name);
    }

    bool isDeclared(const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it)
            if (it->count(name)) return true;
        return false;
    }

    void unresolved(const std::string& name) {
        if (name.empty() || isDeclared(name)) return;
        if (reported_.insert(name).second) {
            diagnostics_.warning("IL6010",
                "Semantic scope check: local '" + name +
                "' is referenced without a visible declaration; output may contain a missing or mis-scoped local");
        }
    }

    void validateExpr(const ast::ExprPtr& expr, bool vararg) {
        if (!expr) return;
        switch (expr->kind) {
        case ast::ExprKind::Local:
            unresolved(static_cast<const ast::LocalExpr&>(*expr).name);
            break;
        case ast::ExprKind::Index: {
            const auto& index = static_cast<const ast::IndexExpr&>(*expr);
            validateExpr(index.table, vararg);
            validateExpr(index.key, vararg);
            break;
        }
        case ast::ExprKind::Call: {
            const auto& call = static_cast<const ast::CallExpr&>(*expr);
            validateExpr(call.callee, vararg);
            for (const auto& arg : call.args) validateExpr(arg, vararg);
            break;
        }
        case ast::ExprKind::MethodCall: {
            const auto& call = static_cast<const ast::MethodCallExpr&>(*expr);
            validateExpr(call.self, vararg);
            for (const auto& arg : call.args) validateExpr(arg, vararg);
            break;
        }
        case ast::ExprKind::Binary: {
            const auto& binary = static_cast<const ast::BinaryExpr&>(*expr);
            validateExpr(binary.lhs, vararg);
            validateExpr(binary.rhs, vararg);
            break;
        }
        case ast::ExprKind::Unary:
            validateExpr(static_cast<const ast::UnaryExpr&>(*expr).operand, vararg);
            break;
        case ast::ExprKind::Table: {
            const auto& table = static_cast<const ast::TableExpr&>(*expr);
            for (const auto& field : table.fields) {
                validateExpr(field.key, vararg);
                validateExpr(field.value, vararg);
            }
            break;
        }
        case ast::ExprKind::Function:
            validateFunction(static_cast<const ast::FunctionExpr&>(*expr));
            break;
        default:
            break;
        }
    }

    void validateFunction(const ast::FunctionExpr& function) {
        pushScope();
        for (const auto& parameter : function.params) declare(parameter);
        validateStatements(function.body, function.vararg);
        popScope();
    }

    void validateNestedBlock(const ast::Block& block, bool vararg) {
        pushScope();
        validateStatements(block, vararg);
        popScope();
    }

    void validateStatements(const ast::Block& block, bool vararg) {
        for (const auto& statement : block) {
            if (!statement) continue;
            switch (statement->kind) {
            case ast::StmtKind::LocalAssign: {
                const auto& assignment = static_cast<const ast::LocalAssignStmt&>(*statement);
                // Lua evaluates initializers before introducing the new names.
                for (const auto& value : assignment.values) validateExpr(value, vararg);
                for (const auto& name : assignment.names) declare(name);
                break;
            }
            case ast::StmtKind::Assign: {
                const auto& assignment = static_cast<const ast::AssignStmt&>(*statement);
                for (const auto& target : assignment.targets) validateExpr(target, vararg);
                for (const auto& value : assignment.values) validateExpr(value, vararg);
                break;
            }
            case ast::StmtKind::CallStmt:
                validateExpr(static_cast<const ast::CallStmt&>(*statement).call, vararg);
                break;
            case ast::StmtKind::If: {
                const auto& conditional = static_cast<const ast::IfStmt&>(*statement);
                for (const auto& branch : conditional.branches) {
                    validateExpr(branch.first, vararg);
                    validateNestedBlock(branch.second, vararg);
                }
                if (conditional.hasElse) validateNestedBlock(conditional.elseBody, vararg);
                break;
            }
            case ast::StmtKind::While: {
                const auto& loop = static_cast<const ast::WhileStmt&>(*statement);
                validateExpr(loop.condition, vararg);
                validateNestedBlock(loop.body, vararg);
                break;
            }
            case ast::StmtKind::Repeat: {
                const auto& loop = static_cast<const ast::RepeatStmt&>(*statement);
                pushScope();
                validateStatements(loop.body, vararg);
                // Repeat-body locals remain visible in the until condition.
                validateExpr(loop.condition, vararg);
                popScope();
                break;
            }
            case ast::StmtKind::NumericFor: {
                const auto& loop = static_cast<const ast::NumericForStmt&>(*statement);
                validateExpr(loop.init, vararg);
                validateExpr(loop.limit, vararg);
                validateExpr(loop.step, vararg);
                pushScope();
                declare(loop.var);
                validateStatements(loop.body, vararg);
                popScope();
                break;
            }
            case ast::StmtKind::GenericFor: {
                const auto& loop = static_cast<const ast::GenericForStmt&>(*statement);
                for (const auto& expr : loop.exprs) validateExpr(expr, vararg);
                pushScope();
                for (const auto& name : loop.vars) declare(name);
                validateStatements(loop.body, vararg);
                popScope();
                break;
            }
            case ast::StmtKind::Return:
                for (const auto& value : static_cast<const ast::ReturnStmt&>(*statement).values)
                    validateExpr(value, vararg);
                break;
            case ast::StmtKind::Do:
                validateNestedBlock(static_cast<const ast::DoStmt&>(*statement).body, vararg);
                break;
            case ast::StmtKind::FunctionDecl: {
                const auto& declaration = static_cast<const ast::FunctionDeclStmt&>(*statement);
                if (declaration.isLocal) declare(declaration.name);
                if (declaration.fn) validateFunction(*declaration.fn);
                break;
            }
            case ast::StmtKind::Break:
            case ast::StmtKind::Continue:
            case ast::StmtKind::Label:
                break;
            }
        }
    }
};

} // namespace

void validateAstSemantics(const ast::Block& block, Diagnostics& diagnostics,
                          bool isVararg) {
    ScopeValidator validator(diagnostics);
    validator.validate(block, isVararg);
}

} // namespace output
} // namespace insaneluau
