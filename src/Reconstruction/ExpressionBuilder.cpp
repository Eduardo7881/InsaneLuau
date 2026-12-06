#include "InsaneLuau/Reconstruction.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace insaneluau {
namespace reconstruction {

namespace {

const std::string& constantString(const bytecode::Chunk& chunk,
                                  const bytecode::Constant& c) {
    static const std::string empty;
    if (c.tag == bytecode::ConstantTag::String && c.stringIndex < chunk.strings.size())
        return chunk.strings[c.stringIndex];
    return empty;
}

bool decodeImportPath(const bytecode::Prototype& proto,
                       const bytecode::Chunk& chunk,
                       std::int32_t importConstantIndex,
                       std::uint32_t importId,
                       std::string& out) {
    out.clear();

    // GETIMPORT.D selects an Import constant from the prototype constant
    // pool. AUX packs up to three indices into that same constant pool;
    // each selected constant must be a String.
    if (importConstantIndex < 0 ||
        static_cast<std::size_t>(importConstantIndex) >= proto.constants.size())
        return false;

    const auto& importConstant =
        proto.constants[static_cast<std::size_t>(importConstantIndex)];
    if (importConstant.tag != bytecode::ConstantTag::Import ||
        importConstant.importId != importId)
        return false;

    const std::uint32_t count = importId >> 30;
    if (count == 0 || count > 3)
        return false;

    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t constantIndex =
            (importId >> (20 - 10 * i)) & 1023u;
        if (constantIndex >= proto.constants.size())
            return false;

        const auto& component = proto.constants[constantIndex];
        if (component.tag != bytecode::ConstantTag::String ||
            component.stringIndex >= chunk.strings.size())
            return false;

        if (!out.empty())
            out.push_back('.');
        out += chunk.strings[component.stringIndex];
    }

    return !out.empty();
}

std::string lastComponent(const std::string& path) {
    auto dot = path.find_last_of('.');
    return (dot == std::string::npos) ? path : path.substr(dot + 1);
}


bool literalTruthy(const ast::ExprPtr& value, bool& out) {
    if (!value) return false;
    switch (value->kind) {
    case ast::ExprKind::Nil: out = false; return true;
    case ast::ExprKind::Bool:
        out = static_cast<const ast::BoolExpr&>(*value).value; return true;
    case ast::ExprKind::Number:
    case ast::ExprKind::Integer:
    case ast::ExprKind::String:
        out = true; return true;
    default: return false;
    }
}

bool literalNumber(const ast::ExprPtr& value, double& out) {
    if (!value) return false;
    if (value->kind == ast::ExprKind::Number) {
        out = static_cast<const ast::NumberExpr&>(*value).value;
        return true;
    }
    // IntegerExpr stores an exact signed 64-bit value. Converting it to
    // double can silently change values above 2^53 (for example 2^53 + 1),
    // so leave integer arithmetic untouched unless a future exact-int folder
    // can prove that the operation is representable without overflow.
    return false;
}

ast::ExprPtr simplifyExpressionImpl(ast::ExprPtr expression) {
    if (!expression) return expression;
    switch (expression->kind) {
    case ast::ExprKind::Unary: {
        auto unary = std::static_pointer_cast<ast::UnaryExpr>(expression);
        unary->operand = simplifyExpressionImpl(std::move(unary->operand));
        if (unary->op == ast::UnOp::Not) {
            bool truth = false;
            if (literalTruthy(unary->operand, truth))
                return std::make_shared<ast::BoolExpr>(!truth);
            if (unary->operand && unary->operand->kind == ast::ExprKind::Binary) {
                auto binary = std::static_pointer_cast<ast::BinaryExpr>(unary->operand);
                // `not (a and b)` / `not (a or b)` can be transformed with
                // De Morgan while preserving short-circuit order and boolean
                // results. In contrast, `not not x` must NOT be reduced to x:
                // Lua/Luau return a boolean there, even when x is a non-boolean.
                if (binary->op == ast::BinOp::And || binary->op == ast::BinOp::Or) {
                    const auto operation = binary->op == ast::BinOp::And
                        ? ast::BinOp::Or : ast::BinOp::And;
                    auto left = std::make_shared<ast::UnaryExpr>(
                        ast::UnOp::Not, std::move(binary->lhs));
                    auto right = std::make_shared<ast::UnaryExpr>(
                        ast::UnOp::Not, std::move(binary->rhs));
                    return simplifyExpressionImpl(std::make_shared<ast::BinaryExpr>(
                        operation, std::move(left), std::move(right)));
                }
                // Negating equality/inequality is exact even for values with
                // metamethods. Do not invert ordering comparisons: NaN makes
                // `not (a < b)` observably different from `a >= b`.
                if (binary->op == ast::BinOp::Eq || binary->op == ast::BinOp::Ne) {
                    binary->op = binary->op == ast::BinOp::Eq
                        ? ast::BinOp::Ne : ast::BinOp::Eq;
                    return binary;
                }
            }
        } else if (unary->op == ast::UnOp::Neg) {
            double number = 0.0;
            if (literalNumber(unary->operand, number))
                return std::make_shared<ast::NumberExpr>(-number);
        } else if (unary->op == ast::UnOp::Len && unary->operand &&
                   unary->operand->kind == ast::ExprKind::String) {
            const auto& value = static_cast<const ast::StringExpr&>(*unary->operand).value;
            return std::make_shared<ast::IntegerExpr>(static_cast<std::int64_t>(value.size()));
        }
        return expression;
    }
    case ast::ExprKind::Binary: {
        auto binary = std::static_pointer_cast<ast::BinaryExpr>(expression);
        binary->lhs = simplifyExpressionImpl(std::move(binary->lhs));
        binary->rhs = simplifyExpressionImpl(std::move(binary->rhs));

        // Luau's and/or return operands, not normalized booleans. Only fold
        // when the left side is a literal whose truthiness is known.
        bool leftTruth = false;
        if ((binary->op == ast::BinOp::And || binary->op == ast::BinOp::Or) &&
            literalTruthy(binary->lhs, leftTruth)) {
            if (binary->op == ast::BinOp::And)
                return leftTruth ? binary->rhs : binary->lhs;
            return leftTruth ? binary->lhs : binary->rhs;
        }

        if (binary->lhs && binary->rhs &&
            binary->lhs->kind == ast::ExprKind::Integer &&
            binary->rhs->kind == ast::ExprKind::Integer) {
            const auto lhsInteger = static_cast<const ast::IntegerExpr&>(*binary->lhs).value;
            const auto rhsInteger = static_cast<const ast::IntegerExpr&>(*binary->rhs).value;
            switch (binary->op) {
            case ast::BinOp::Eq: return std::make_shared<ast::BoolExpr>(lhsInteger == rhsInteger);
            case ast::BinOp::Ne: return std::make_shared<ast::BoolExpr>(lhsInteger != rhsInteger);
            case ast::BinOp::Lt: return std::make_shared<ast::BoolExpr>(lhsInteger < rhsInteger);
            case ast::BinOp::Le: return std::make_shared<ast::BoolExpr>(lhsInteger <= rhsInteger);
            case ast::BinOp::Gt: return std::make_shared<ast::BoolExpr>(lhsInteger > rhsInteger);
            case ast::BinOp::Ge: return std::make_shared<ast::BoolExpr>(lhsInteger >= rhsInteger);
            default: break;
            }
        }

        double lhs = 0.0, rhs = 0.0;
        if (literalNumber(binary->lhs, lhs) && literalNumber(binary->rhs, rhs)) {
            switch (binary->op) {
            case ast::BinOp::Add: return std::make_shared<ast::NumberExpr>(lhs + rhs);
            case ast::BinOp::Sub: return std::make_shared<ast::NumberExpr>(lhs - rhs);
            case ast::BinOp::Mul: return std::make_shared<ast::NumberExpr>(lhs * rhs);
            case ast::BinOp::Div: return std::make_shared<ast::NumberExpr>(lhs / rhs);
            case ast::BinOp::Mod:
                return std::make_shared<ast::NumberExpr>(rhs == 0.0
                    ? std::numeric_limits<double>::quiet_NaN()
                    : lhs - std::floor(lhs / rhs) * rhs);
            case ast::BinOp::IDiv:
                return std::make_shared<ast::NumberExpr>(std::floor(lhs / rhs));
            case ast::BinOp::Pow: return std::make_shared<ast::NumberExpr>(std::pow(lhs, rhs));
            case ast::BinOp::Eq: return std::make_shared<ast::BoolExpr>(lhs == rhs);
            case ast::BinOp::Ne: return std::make_shared<ast::BoolExpr>(lhs != rhs);
            case ast::BinOp::Lt: return std::make_shared<ast::BoolExpr>(lhs < rhs);
            case ast::BinOp::Le: return std::make_shared<ast::BoolExpr>(lhs <= rhs);
            case ast::BinOp::Gt: return std::make_shared<ast::BoolExpr>(lhs > rhs);
            case ast::BinOp::Ge: return std::make_shared<ast::BoolExpr>(lhs >= rhs);
            default: break;
            }
        }

        if (binary->lhs && binary->rhs) {
            if (binary->lhs->kind == ast::ExprKind::String &&
                binary->rhs->kind == ast::ExprKind::String) {
                const auto& left = static_cast<const ast::StringExpr&>(*binary->lhs).value;
                const auto& right = static_cast<const ast::StringExpr&>(*binary->rhs).value;
                if (binary->op == ast::BinOp::Concat)
                    return std::make_shared<ast::StringExpr>(left + right);
                if (binary->op == ast::BinOp::Eq)
                    return std::make_shared<ast::BoolExpr>(left == right);
                if (binary->op == ast::BinOp::Ne)
                    return std::make_shared<ast::BoolExpr>(left != right);
                if (binary->op == ast::BinOp::Lt)
                    return std::make_shared<ast::BoolExpr>(left < right);
                if (binary->op == ast::BinOp::Le)
                    return std::make_shared<ast::BoolExpr>(left <= right);
                if (binary->op == ast::BinOp::Gt)
                    return std::make_shared<ast::BoolExpr>(left > right);
                if (binary->op == ast::BinOp::Ge)
                    return std::make_shared<ast::BoolExpr>(left >= right);
            }
            if (binary->op == ast::BinOp::Eq || binary->op == ast::BinOp::Ne) {
                bool equal = false;
                bool comparable = true;
                if (binary->lhs->kind == ast::ExprKind::Nil ||
                    binary->rhs->kind == ast::ExprKind::Nil) {
                    equal = binary->lhs->kind == ast::ExprKind::Nil &&
                            binary->rhs->kind == ast::ExprKind::Nil;
                } else if (binary->lhs->kind == ast::ExprKind::Bool &&
                           binary->rhs->kind == ast::ExprKind::Bool) {
                    equal = static_cast<const ast::BoolExpr&>(*binary->lhs).value ==
                            static_cast<const ast::BoolExpr&>(*binary->rhs).value;
                } else comparable = false;
                if (comparable)
                    return std::make_shared<ast::BoolExpr>(
                        binary->op == ast::BinOp::Eq ? equal : !equal);
            }
        }
        return expression;
    }
    case ast::ExprKind::Index: {
        auto index = std::static_pointer_cast<ast::IndexExpr>(expression);
        index->table = simplifyExpressionImpl(std::move(index->table));
        index->key = simplifyExpressionImpl(std::move(index->key));
        return expression;
    }
    case ast::ExprKind::Call: {
        auto call = std::static_pointer_cast<ast::CallExpr>(expression);
        call->callee = simplifyExpressionImpl(std::move(call->callee));
        for (auto& arg : call->args) arg = simplifyExpressionImpl(std::move(arg));
        return expression;
    }
    case ast::ExprKind::MethodCall: {
        auto call = std::static_pointer_cast<ast::MethodCallExpr>(expression);
        call->self = simplifyExpressionImpl(std::move(call->self));
        for (auto& arg : call->args) arg = simplifyExpressionImpl(std::move(arg));
        return expression;
    }
    case ast::ExprKind::Table: {
        auto table = std::static_pointer_cast<ast::TableExpr>(expression);
        for (auto& field : table->fields) {
            field.key = simplifyExpressionImpl(std::move(field.key));
            field.value = simplifyExpressionImpl(std::move(field.value));
        }
        return expression;
    }
    default:
        return expression;
    }
}

class RegisterState {
public:
    RegisterState(naming::NamingContext& naming, std::size_t reserveRegs)
        : naming_(naming) {
        exprs_.resize(reserveRegs);
    }

    ast::ExprPtr get(std::uint32_t reg) {
        if (reg >= exprs_.size()) exprs_.resize(reg + 1);
        if (!exprs_[reg]) {
            const std::string& n = naming_.registerName(reg);
            std::string name = n.empty() ? naming_.suggestForRegister(reg) : n;
            exprs_[reg] = std::make_shared<ast::LocalExpr>(name);
        }
        return exprs_[reg];
    }

    // Reading a table literal means its identity or current contents may
    // become observable. Materialize it exactly once so later mutations stay
    // in their original position instead of being folded into the constructor.
    ast::ExprPtr getRead(std::uint32_t reg, ast::Block& out) {
        auto value = get(reg);
        if (!value || value->kind != ast::ExprKind::Table)
            return value;

        const std::string name = naming_.suggestForRegister(reg, "table");
        auto declaration = std::make_shared<ast::LocalAssignStmt>();
        declaration->names.push_back(name);
        declaration->values.push_back(value);
        out.push_back(declaration);

        auto reference = std::make_shared<ast::LocalExpr>(name);
        for (auto& expression : exprs_) {
            if (expression == value)
                expression = reference;
        }
        std::static_pointer_cast<ast::TableExpr>(value)->foldable = false;
        return reference;
    }

    void set(std::uint32_t reg, ast::ExprPtr e) {
        if (reg >= exprs_.size()) exprs_.resize(reg + 1);
        exprs_[reg] = std::move(e);
    }

    void invalidate(std::uint32_t from, std::uint32_t to = 0xFFFFFFFFu) {
        const auto hi = std::min<std::uint32_t>(
            to, static_cast<std::uint32_t>(exprs_.size()));
        for (std::uint32_t r = from; r < hi; ++r) exprs_[r].reset();
    }

    std::vector<ast::ExprPtr> snapshot() const {
        return exprs_;
    }

    bool hasValue(std::uint32_t reg) const noexcept {
        return reg < exprs_.size() && static_cast<bool>(exprs_[reg]);
    }

    void setOpenResult(std::uint32_t reg) noexcept { openResultReg_ = reg; }
    bool hasOpenResult() const noexcept { return openResultReg_ != kNoRegister; }
    std::uint32_t openResultReg() const noexcept { return openResultReg_; }
    void clearOpenResult() noexcept { openResultReg_ = kNoRegister; }

private:
    static constexpr std::uint32_t kNoRegister = 0xFFFFFFFFu;
    naming::NamingContext& naming_;
    std::vector<ast::ExprPtr> exprs_;
    std::uint32_t openResultReg_ = kNoRegister;
};

// CALL B == 0 consumes registers up to the top established by a preceding
// open-result producer. The multret expression itself is emitted as the final
// argument, where Luau expands its complete return-value list.
static std::vector<ast::ExprPtr> collectOpenArguments(
    RegisterState& regs, ast::Block& out, std::uint32_t first,
    bool materializeTables = true) {
    std::vector<ast::ExprPtr> args;
    if (!regs.hasOpenResult() || regs.openResultReg() < first)
        return args;

    const std::uint32_t last = regs.openResultReg();
    args.reserve(static_cast<std::size_t>(last - first) + 1);
    for (std::uint32_t reg = first; reg <= last; ++reg) {
        args.push_back(materializeTables
            ? regs.getRead(reg, out)
            : regs.get(reg));
    }
    return args;
}

const bytecode::LocalVar* findLocalStartingAt(const FunctionContext& ctx,
                                               std::uint32_t reg,
                                               std::uint32_t pc,
                                               std::uint32_t nextPc) {
    if (!ctx.options || !ctx.options->preserveDebugNames ||
        !ctx.proto || !ctx.chunk || reg < ctx.irFn->numParams)
        return nullptr;

    for (const auto& local : ctx.proto->debug.locals) {
        if (local.reg != reg || local.nameIndex >= ctx.chunk->strings.size())
            continue;
        if (local.endpc <= local.startpc)
            continue;
        if (local.startpc == pc || local.startpc == nextPc)
            return &local;
    }
    return nullptr;
}

const bytecode::LocalVar* findActiveLocal(const FunctionContext& ctx,
                                          std::uint32_t reg,
                                          std::uint32_t pc) {
    if (!ctx.options || !ctx.options->preserveDebugNames ||
        !ctx.proto || !ctx.chunk || reg < ctx.irFn->numParams)
        return nullptr;

    const bytecode::LocalVar* best = nullptr;
    for (const auto& local : ctx.proto->debug.locals) {
        if (local.reg != reg || local.nameIndex >= ctx.chunk->strings.size())
            continue;
        if (local.startpc <= pc && pc < local.endpc) {
            if (!best || (local.endpc - local.startpc) <
                         (best->endpc - best->startpc))
                best = &local;
        }
    }
    return best;
}

std::uint32_t closureLocalStartBoundary(
    const FunctionContext& ctx, const ir::Instruction& insn) {
    std::uint32_t childProtoIndex = 0xFFFFFFFFu;

    if (insn.opcode == ir::Opcode::NewClosure && insn.d >= 0) {
        const auto childOperand = static_cast<std::uint32_t>(insn.d);
        if (ctx.proto && childOperand < ctx.proto->childIndices.size())
            childProtoIndex = ctx.proto->childIndices[childOperand];
        else
            childProtoIndex = childOperand;
    } else if (insn.opcode == ir::Opcode::DupClosure && insn.d >= 0 &&
               static_cast<std::size_t>(insn.d) < ctx.proto->constants.size()) {
        const auto& constant = ctx.proto->constants[static_cast<std::size_t>(insn.d)];
        if (constant.tag == bytecode::ConstantTag::Closure)
            childProtoIndex = constant.protoIndex;
    }

    std::uint32_t captureCount = 0;
    if (ctx.chunk && childProtoIndex < ctx.chunk->prototypes.size())
        captureCount = ctx.chunk->prototypes[childProtoIndex]->numUpvalues;

    // NEWCLOSURE/DUPCLOSURE is followed by one CAPTURE instruction per
    // captured upvalue. Debug local lifetimes commonly begin after those words.
    return insn.pc + 1 + captureCount;
}

std::string debugLocalName(FunctionContext& ctx,
                           const bytecode::LocalVar& local) {
    const std::string& lifetimeName =
        ctx.naming.debugLocalName(local.reg, local.startpc);
    if (!lifetimeName.empty())
        return lifetimeName;

    const std::string& known = ctx.naming.registerName(local.reg);
    if (!known.empty())
        return known;

    const std::string& raw = ctx.chunk->strings[local.nameIndex];
    return ctx.naming.suggestForRegister(local.reg, raw);
}

// Emit a named local function only when prototype debug metadata confirms
// that its source name matches the local variable being reconstructed.
bool emitNamedFunctionDeclaration(ast::Block& out,
                                   const std::string& name,
                                   const ast::ExprPtr& value) {
    if (!value || value->kind != ast::ExprKind::Function ||
        !naming::isValidIdentifier(name))
        return false;

    const auto function = std::static_pointer_cast<ast::FunctionExpr>(value);
    if (!function->debugName.empty() && function->debugName != name)
        return false;

    auto declaration = std::make_shared<ast::FunctionDeclStmt>();
    declaration->name = name;
    declaration->isLocal = true;
    declaration->fn = function;
    out.push_back(declaration);
    return true;
}

void emitLocalDeclaration(ast::Block& out, const std::string& name,
                          ast::ExprPtr value) {
    if (emitNamedFunctionDeclaration(out, name, value))
        return;

    auto declaration = std::make_shared<ast::LocalAssignStmt>();
    declaration->names.push_back(name);
    declaration->values.push_back(std::move(value));
    out.push_back(declaration);
}

// Write a VM register while recovering source-level local declarations from
// debug lifetimes. Debug local start PCs can point at the producing instruction
// or the instruction immediately following it, so accept both boundaries.
void setRegisterValue(FunctionContext& ctx, ast::Block& out,
                      RegisterState& regs, const ir::Instruction& insn,
                      std::uint32_t reg, ast::ExprPtr value) {
    value = simplifyExpressionImpl(std::move(value));
    const std::uint32_t localStartBoundary =
        (insn.opcode == ir::Opcode::NewClosure ||
         insn.opcode == ir::Opcode::DupClosure)
            ? closureLocalStartBoundary(ctx, insn)
            : insn.pc + insn.size;
    if (const auto* local = findLocalStartingAt(
            ctx, reg, insn.pc, localStartBoundary)) {
        const std::string name = debugLocalName(ctx, *local);
        emitLocalDeclaration(out, name, std::move(value));
        regs.set(reg, std::make_shared<ast::LocalExpr>(name));
        return;
    }

    if (const auto* local = findActiveLocal(ctx, reg, insn.pc)) {
        const std::string name = debugLocalName(ctx, *local);
        if (!regs.hasValue(reg)) {
            emitLocalDeclaration(out, name, std::move(value));
        } else {
            auto assignment = std::make_shared<ast::AssignStmt>();
            assignment->targets.push_back(std::make_shared<ast::LocalExpr>(name));
            assignment->values.push_back(std::move(value));
            out.push_back(assignment);
        }
        regs.set(reg, std::make_shared<ast::LocalExpr>(name));
        return;
    }

    regs.set(reg, std::move(value));
}

void setMultipleRegisterValues(FunctionContext& ctx, ast::Block& out,
                               RegisterState& regs,
                               const ir::Instruction& insn,
                               std::uint32_t firstReg,
                               std::uint32_t count,
                               ast::ExprPtr value) {
    value = simplifyExpressionImpl(std::move(value));
    if (count == 0 || !value)
        return;
    if (count == 1) {
        setRegisterValue(ctx, out, regs, insn, firstReg, std::move(value));
        return;
    }

    std::vector<std::string> names;
    names.reserve(count);
    bool allTargetsAlreadyExist = true;

    for (std::uint32_t index = 0; index < count; ++index) {
        const std::uint32_t reg = firstReg + index;
        const auto* starting = findLocalStartingAt(
            ctx, reg, insn.pc, insn.pc + insn.size);
        const auto* active = starting ? nullptr : findActiveLocal(ctx, reg, insn.pc);

        if (starting) {
            names.push_back(debugLocalName(ctx, *starting));
            allTargetsAlreadyExist = false;
        } else if (active) {
            names.push_back(debugLocalName(ctx, *active));
        } else {
            const std::string& existing = ctx.naming.registerName(reg);
            names.push_back(existing.empty()
                ? ctx.naming.suggestForRegister(reg)
                : existing);
            allTargetsAlreadyExist = false;
        }
    }

    if (allTargetsAlreadyExist) {
        auto assignment = std::make_shared<ast::AssignStmt>();
        for (const auto& name : names)
            assignment->targets.push_back(std::make_shared<ast::LocalExpr>(name));
        assignment->values.push_back(std::move(value));
        out.push_back(assignment);
    } else {
        auto declaration = std::make_shared<ast::LocalAssignStmt>();
        declaration->names = names;
        declaration->values.push_back(std::move(value));
        out.push_back(declaration);
    }

    for (std::uint32_t index = 0; index < count; ++index)
        regs.set(firstReg + index, std::make_shared<ast::LocalExpr>(names[index]));
}

std::shared_ptr<ast::FunctionExpr> functionForProto(
    const FunctionContext& ctx, std::uint32_t protoIndex) {
    if (!ctx.moduleFunctions || protoIndex >= ctx.moduleFunctions->size())
        return nullptr;
    return (*ctx.moduleFunctions)[protoIndex];
}

std::shared_ptr<ast::FunctionExpr> functionForChild(
    const FunctionContext& ctx, std::uint32_t childOperand) {
    // NEWCLOSURE's D operand is an ordinal in the current prototype's
    // child-prototype table. The table entries themselves are absolute
    // indices into Chunk::prototypes.
    if (ctx.proto && childOperand < ctx.proto->childIndices.size()) {
        const std::uint32_t protoIndex = ctx.proto->childIndices[childOperand];
        if (auto function = functionForProto(ctx, protoIndex))
            return function;
    }

    // Be tolerant of bytecode producers that encode the absolute prototype
    // index directly, and retain the pre-resolved child vector as a fallback.
    if (auto function = functionForProto(ctx, childOperand))
        return function;
    if (childOperand < ctx.childFunctions.size())
        return ctx.childFunctions[childOperand];
    return nullptr;
}

} // namespace

ast::ExprPtr simplifyExpression(ast::ExprPtr expression) {
    return simplifyExpressionImpl(std::move(expression));
}

std::string inferFunctionName(const bytecode::Prototype& proto,
                              const bytecode::Chunk& chunk) {
    if (proto.debug.debugNameIndex < chunk.strings.size()) {
        const std::string& n = chunk.strings[proto.debug.debugNameIndex];
        if (!n.empty()) return n;
    }
    return {};
}

// Seed semantic names before any register is materialized as a fallback local.
// Direct provenance (globals/imports/property reads) outranks weaker hints
// inferred from writes and copies.
void inferSemanticRegisterNames(FunctionContext& ctx) {
    if (!ctx.options || !ctx.options->semanticNaming || !ctx.irFn ||
        !ctx.proto || !ctx.chunk) return;

    struct Candidate { int score = -1; std::string name; bool ambiguous = false; };
    std::unordered_map<std::uint32_t, Candidate> candidates;
    const auto offer = [&](std::uint32_t reg, const std::string& raw, int score) {
        if (raw.empty() || !naming::isValidIdentifier(naming::sanitizeIdentifier(raw)))
            return;
        auto& current = candidates[reg];
        if (current.score < 0) {
            current.score = score;
            current.name = raw;
            return;
        }
        if (current.name != raw) {
            // One VM register can be reused for unrelated values. Do not
            // assign a confident-looking name when different definitions
            // imply different source concepts.
            current.ambiguous = true;
            if (score > current.score) {
                current.score = score;
                current.name = raw;
            }
            return;
        }
        current.score = std::max(current.score, score);
    };

    // Track only string literals held in registers. This is intentionally a
    // small forward data-flow pass: it lets GETTABLE infer a property name
    // when Luau emitted `R[A] = R[B][R[C]]` instead of GETTABLEKS.
    std::vector<std::string> stringRegisters(ctx.irFn->maxStackSize);
    for (const auto& insn : ctx.irFn->instructions) {
        switch (insn.opcode) {
        case ir::Opcode::LoadK:
        case ir::Opcode::LoadKx: {
            const std::uint32_t constantIndex = insn.opcode == ir::Opcode::LoadK
                ? (insn.d < 0 ? static_cast<std::uint32_t>(-1) : static_cast<std::uint32_t>(insn.d))
                : insn.aux;
            if (insn.a < stringRegisters.size() &&
                constantIndex < ctx.proto->constants.size()) {
                stringRegisters[insn.a] = constantString(
                    *ctx.chunk, ctx.proto->constants[constantIndex]);
            }
            break;
        }
        case ir::Opcode::Move:
            if (insn.a < stringRegisters.size() && insn.b < stringRegisters.size())
                stringRegisters[insn.a] = stringRegisters[insn.b];
            break;
        case ir::Opcode::GetGlobal: {
            if (insn.aux < ctx.proto->constants.size()) {
                const auto name = constantString(*ctx.chunk, ctx.proto->constants[insn.aux]);
                if (!name.empty()) offer(insn.a, lastComponent(name), 100);
            }
            break;
        }
        case ir::Opcode::GetImport: {
            std::string path;
            if (decodeImportPath(*ctx.proto, *ctx.chunk, insn.d, insn.aux, path))
                offer(insn.a, lastComponent(path), 100);
            break;
        }
        case ir::Opcode::GetTableKs: {
            if (insn.aux < ctx.proto->constants.size()) {
                const auto key = constantString(*ctx.chunk, ctx.proto->constants[insn.aux]);
                if (!key.empty()) offer(insn.a, key, 90);
            }
            break;
        }
        case ir::Opcode::GetTable:
            if (insn.c < stringRegisters.size() && !stringRegisters[insn.c].empty())
                offer(insn.a, stringRegisters[insn.c], 85);
            break;
        case ir::Opcode::SetTableKs: {
            if (insn.aux < ctx.proto->constants.size()) {
                const auto key = constantString(*ctx.chunk, ctx.proto->constants[insn.aux]);
                if (!key.empty()) offer(insn.a, key, 40);
            }
            break;
        }
        case ir::Opcode::SetGlobal: {
            if (insn.aux < ctx.proto->constants.size()) {
                const auto name = constantString(*ctx.chunk, ctx.proto->constants[insn.aux]);
                if (!name.empty()) offer(insn.a, lastComponent(name), 35);
            }
            break;
        }
        case ir::Opcode::NameCall: {
            if (insn.aux >= ctx.proto->constants.size()) break;
            const auto method = constantString(*ctx.chunk, ctx.proto->constants[insn.aux]);
            if (method.empty()) break;
            // NAMECALL is followed by CALL, which writes its result back to A.
            // Strip common getter prefixes to provide a cautious result hint.
            std::string result = method;
            for (const char* prefix : {"Find", "WaitFor", "Get"}) {
                const std::string p(prefix);
                if (result.compare(0, p.size(), p) == 0 && result.size() > p.size()) {
                    result.erase(0, p.size());
                    break;
                }
            }
            if (!result.empty()) offer(insn.a, result, 75);
            break;
        }
        default:
            break;
        }

        if (ir::classifyBranch(insn) != ir::BranchKind::None) {
            std::fill(stringRegisters.begin(), stringRegisters.end(), std::string{});
        }

        switch (insn.opcode) {
        case ir::Opcode::LoadNil: case ir::Opcode::LoadB: case ir::Opcode::LoadN:
        case ir::Opcode::GetGlobal: case ir::Opcode::GetUpval: case ir::Opcode::SetUpval:
        case ir::Opcode::GetImport: case ir::Opcode::GetTable: case ir::Opcode::GetTableKs:
        case ir::Opcode::GetTableN: case ir::Opcode::NewClosure: case ir::Opcode::NameCall:
        case ir::Opcode::Call: case ir::Opcode::Add: case ir::Opcode::Sub:
        case ir::Opcode::Mul: case ir::Opcode::Div: case ir::Opcode::Mod:
        case ir::Opcode::Pow: case ir::Opcode::AddK: case ir::Opcode::SubK:
        case ir::Opcode::MulK: case ir::Opcode::DivK: case ir::Opcode::ModK:
        case ir::Opcode::PowK: case ir::Opcode::And: case ir::Opcode::Or:
        case ir::Opcode::Concat: case ir::Opcode::Not: case ir::Opcode::Minus:
        case ir::Opcode::Length: case ir::Opcode::NewTable: case ir::Opcode::DupTable:
        case ir::Opcode::GetVarArgs: case ir::Opcode::DupClosure: case ir::Opcode::SubRk:
        case ir::Opcode::DivRk: case ir::Opcode::IDiv: case ir::Opcode::IDivK:
            if (insn.a < stringRegisters.size() &&
                insn.opcode != ir::Opcode::LoadK && insn.opcode != ir::Opcode::LoadKx &&
                insn.opcode != ir::Opcode::Move)
                stringRegisters[insn.a].clear();
            break;
        default:
            break;
        }
    }

    // SSA-aware context inference handles values that meet at a control-flow
    // join. A hint is accepted only when every incoming value agrees, avoiding
    // the misleading "last textual definition wins" behavior across branches.
    if (ctx.cfa && ctx.cfa->ssa.instructions.size() == ctx.irFn->instructions.size()) {
        const auto useValue = [&](std::uint32_t instructionIndex,
                                  std::uint32_t reg) -> std::uint32_t {
            if (instructionIndex >= ctx.cfa->ssa.instructions.size())
                return ir::kNoSsaValue;
            for (const auto& use : ctx.cfa->ssa.instructions[instructionIndex].uses)
                if (use.reg == reg) return use.value;
            return ir::kNoSsaValue;
        };
        std::function<std::string(std::uint32_t, unsigned)> stringForValue;
        stringForValue = [&](std::uint32_t valueId, unsigned depth) -> std::string {
            if (depth > 12 || valueId >= ctx.cfa->ssa.values.size()) return {};
            const auto& value = ctx.cfa->ssa.values[valueId];
            if (value.isPhi) {
                std::string result;
                for (const auto& incoming : value.incoming) {
                    const auto candidate = stringForValue(incoming.value, depth + 1);
                    if (candidate.empty()) return {};
                    if (result.empty()) result = candidate;
                    else if (result != candidate) return {};
                }
                return result;
            }
            if (value.isLiveIn || value.definitionInstruction >= ctx.irFn->instructions.size())
                return {};
            const auto index = value.definitionInstruction;
            const auto& def = ctx.irFn->instructions[index];
            std::uint32_t constantIndex = ir::kNoSsaValue;
            if (def.opcode == ir::Opcode::LoadK && def.d >= 0)
                constantIndex = static_cast<std::uint32_t>(def.d);
            else if (def.opcode == ir::Opcode::LoadKx)
                constantIndex = def.aux;
            else if (def.opcode == ir::Opcode::Move)
                return stringForValue(useValue(index, def.b), depth + 1);
            if (constantIndex >= ctx.proto->constants.size()) return {};
            return constantString(*ctx.chunk, ctx.proto->constants[constantIndex]);
        };

        std::function<std::string(std::uint32_t, unsigned)> nameForValue;
        nameForValue = [&](std::uint32_t valueId, unsigned depth) -> std::string {
            if (depth > 12 || valueId >= ctx.cfa->ssa.values.size()) return {};
            const auto& value = ctx.cfa->ssa.values[valueId];
            if (value.isPhi) {
                std::string result;
                for (const auto& incoming : value.incoming) {
                    const auto candidate = nameForValue(incoming.value, depth + 1);
                    if (candidate.empty()) return {};
                    if (result.empty()) result = candidate;
                    else if (result != candidate) return {};
                }
                return result;
            }
            if (value.isLiveIn || value.definitionInstruction >= ctx.irFn->instructions.size())
                return {};
            const auto index = value.definitionInstruction;
            const auto& def = ctx.irFn->instructions[index];
            if (def.opcode == ir::Opcode::GetGlobal && def.aux < ctx.proto->constants.size())
                return lastComponent(constantString(*ctx.chunk, ctx.proto->constants[def.aux]));
            if (def.opcode == ir::Opcode::GetImport) {
                std::string path;
                if (decodeImportPath(*ctx.proto, *ctx.chunk, def.d, def.aux, path))
                    return lastComponent(path);
            }
            if (def.opcode == ir::Opcode::GetTableKs && def.aux < ctx.proto->constants.size())
                return constantString(*ctx.chunk, ctx.proto->constants[def.aux]);
            if (def.opcode == ir::Opcode::GetTable)
                return stringForValue(useValue(index, def.c), depth + 1);
            if (def.opcode == ir::Opcode::Move)
                return nameForValue(useValue(index, def.b), depth + 1);
            if (def.opcode == ir::Opcode::NameCall && def.aux < ctx.proto->constants.size()) {
                std::string method = constantString(*ctx.chunk, ctx.proto->constants[def.aux]);
                for (const char* prefix : {"Find", "WaitFor", "Get"}) {
                    const std::string p(prefix);
                    if (method.compare(0, p.size(), p) == 0 && method.size() > p.size()) {
                        method.erase(0, p.size());
                        break;
                    }
                }
                return method;
            }
            return {};
        };

        for (const auto& value : ctx.cfa->ssa.values) {
            const auto name = nameForValue(value.id, 0);
            if (!name.empty())
                offer(value.reg, name, value.isPhi ? 88 : 82);
        }
    }

    for (unsigned pass = 0; pass < 4; ++pass) {
        for (const auto& insn : ctx.irFn->instructions) {
            if (insn.opcode != ir::Opcode::Move) continue;
            const auto source = candidates.find(insn.b);
            if (source == candidates.end() || source->second.score < 50) continue;
            offer(insn.a, source->second.name, source->second.score - 5);
        }
    }

    std::vector<std::pair<std::uint32_t, Candidate>> ordered;
    ordered.reserve(candidates.size());
    for (const auto& entry : candidates) ordered.push_back(entry);
    std::sort(ordered.begin(), ordered.end(), [](const auto& left, const auto& right) {
        if (left.second.score != right.second.score)
            return left.second.score > right.second.score;
        return left.first < right.first;
    });
    for (const auto& entry : ordered) {
        if (!entry.second.ambiguous && ctx.naming.registerName(entry.first).empty())
            ctx.naming.suggestForRegister(entry.first, entry.second.name);
    }
}

// Emit the straight-line expression/statement stream for one function.
// Control-flow reconstruction runs on top of the result in
// ControlFlowReconstruction.cpp.
static bool buildStraightLine(FunctionContext& ctx,
                              ast::Block& out,
                              RegisterState& regs,
                              std::size_t firstInstruction = 0,
                              std::size_t endInstruction = static_cast<std::size_t>(-1)) {
    const auto& fn = *ctx.irFn;
    const std::size_t end = std::min(endInstruction, fn.instructions.size());

    for (std::size_t i = firstInstruction; i < end; ++i) {
        const auto& insn = fn.instructions[i];

        switch (insn.opcode) {
        case ir::Opcode::Nop:
        case ir::Opcode::Break:
        case ir::Opcode::Coverage:
            break;

        case ir::Opcode::LoadNil:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::NilExpr>());
            break;

        case ir::Opcode::LoadB:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BoolExpr>(insn.b != 0));
            break;

        case ir::Opcode::LoadN:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::NumberExpr>(insn.d));
            break;

        case ir::Opcode::LoadK: {
            const auto& proto = *ctx.proto;
            const std::uint32_t k = static_cast<std::uint32_t>(insn.d);
            if (k >= proto.constants.size()) break;
            const auto& c = proto.constants[k];
            switch (c.tag) {
            case bytecode::ConstantTag::Nil:
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::NilExpr>()); break;
            case bytecode::ConstantTag::Boolean:
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BoolExpr>(c.boolValue)); break;
            case bytecode::ConstantTag::Number:
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::NumberExpr>(c.numberValue)); break;
            case bytecode::ConstantTag::IntegerDeprecated:
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::IntegerExpr>(c.integerValue)); break;
            case bytecode::ConstantTag::String:
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::StringExpr>(
                    constantString(*ctx.chunk, c))); break;
            default: break;
            }
            break;
        }

        case ir::Opcode::Move:
            setRegisterValue(ctx, out, regs, insn, insn.a, regs.getRead(insn.b, out));
            break;

        case ir::Opcode::GetUpval:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::UpvalueExpr>(
                ctx.naming.suggestForUpvalue(insn.b)));
            break;

        case ir::Opcode::SetUpval: {
            auto st = std::make_shared<ast::AssignStmt>();
            st->targets.push_back(std::make_shared<ast::UpvalueExpr>(
                ctx.naming.suggestForUpvalue(insn.b)));
            st->values.push_back(regs.getRead(insn.a, out));
            out.push_back(st);
            break;
        }

        case ir::Opcode::GetGlobal: {
            const auto& proto = *ctx.proto;
            const std::uint32_t k = insn.aux;
            if (k < proto.constants.size()) {
                const auto& c = proto.constants[k];
                const std::string name = constantString(*ctx.chunk, c);
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::GlobalExpr>(name));
                if (!name.empty() && ctx.options && ctx.options->semanticNaming)
                    ctx.naming.suggestForRegister(insn.a, lastComponent(name));
            }
            break;
        }

        case ir::Opcode::SetGlobal: {
            const auto& proto = *ctx.proto;
            const std::uint32_t k = insn.aux;
            if (k < proto.constants.size()) {
                const auto& c = proto.constants[k];
                auto st = std::make_shared<ast::AssignStmt>();
                st->targets.push_back(std::make_shared<ast::GlobalExpr>(
                    constantString(*ctx.chunk, c)));
                st->values.push_back(regs.getRead(insn.a, out));
                out.push_back(st);
            }
            break;
        }

        case ir::Opcode::GetImport: {
            std::string path;
            if (decodeImportPath(*ctx.proto, *ctx.chunk, insn.d,
                                 insn.aux, path)) {
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::GlobalExpr>(path));
                if (ctx.options && ctx.options->semanticNaming)
                    ctx.naming.suggestForRegister(insn.a, lastComponent(path));
            } else {
                if (ctx.diagnostics) {
                    ctx.diagnostics->warning(
                        "IL5010",
                        "Unable to resolve GETIMPORT constant in function #" +
                            std::to_string(ctx.fnIndex) + " at word " +
                            std::to_string(insn.pc));
                }
                regs.set(insn.a, std::make_shared<ast::LocalExpr>(
                    ctx.naming.suggestForRegister(insn.a, "importedValue")));
            }
            break;
        }

        case ir::Opcode::GetTableKs: {
            const auto& proto = *ctx.proto;
            const std::uint32_t k = insn.aux;
            if (k < proto.constants.size()) {
                const auto& c = proto.constants[k];
                const std::string key = constantString(*ctx.chunk, c);
                auto table = regs.getRead(insn.b, out);
                auto kexpr = std::make_shared<ast::StringExpr>(key);
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::IndexExpr>(
                    std::move(table), std::move(kexpr)));
                if (ctx.options && ctx.options->semanticNaming)
                    ctx.naming.suggestForRegister(insn.a, key);
            }
            break;
        }

        case ir::Opcode::SetTableKs: {
            const auto& proto = *ctx.proto;
            const std::uint32_t k = insn.aux;
            if (k < proto.constants.size()) {
                const auto& c = proto.constants[k];
                // SETTABLEKS encodes the source value in A and the table in B.
                auto table = regs.get(insn.b);
                auto key = std::make_shared<ast::StringExpr>(constantString(*ctx.chunk, c));
                auto value = regs.getRead(insn.a, out);
                if (table && table->kind == ast::ExprKind::Table &&
                    std::static_pointer_cast<ast::TableExpr>(table)->foldable) {
                    auto literal = std::static_pointer_cast<ast::TableExpr>(table);
                    literal->fields.push_back({std::move(key), std::move(value), false});
                } else {
                    auto st = std::make_shared<ast::AssignStmt>();
                    st->targets.push_back(std::make_shared<ast::IndexExpr>(
                        std::move(table), std::move(key)));
                    st->values.push_back(std::move(value));
                    out.push_back(st);
                }
            }
            break;
        }

        case ir::Opcode::GetTable: {
            auto table = regs.getRead(insn.b, out);
            auto key = regs.getRead(insn.c, out);
            setRegisterValue(ctx, out, regs, insn, insn.a,
                             std::make_shared<ast::IndexExpr>(
                                 std::move(table), std::move(key)));
            break;
        }

        case ir::Opcode::SetTable: {
            // SETTABLE A B C: R[B][R[C]] = R[A].
            auto table = regs.get(insn.b);
            auto value = regs.getRead(insn.a, out);
            auto key = regs.getRead(insn.c, out);
            if (table && table->kind == ast::ExprKind::Table &&
                    std::static_pointer_cast<ast::TableExpr>(table)->foldable) {
                auto literal = std::static_pointer_cast<ast::TableExpr>(table);
                literal->fields.push_back({std::move(key), std::move(value), false});
            } else {
                auto st = std::make_shared<ast::AssignStmt>();
                st->targets.push_back(std::make_shared<ast::IndexExpr>(
                    std::move(table), std::move(key)));
                st->values.push_back(std::move(value));
                out.push_back(st);
            }
            break;
        }

        case ir::Opcode::GetTableN:
            // Luau's numeric table opcodes store an index-minus-one in C.
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::IndexExpr>(
                regs.getRead(insn.b, out), std::make_shared<ast::NumberExpr>(insn.c + 1)));
            break;

        case ir::Opcode::SetTableN: {
            // SETTABLEN A B C: R[B][C + 1] = R[A].
            auto table = regs.get(insn.b);
            auto value = regs.getRead(insn.a, out);
            auto key = std::make_shared<ast::NumberExpr>(insn.c + 1);
            if (table && table->kind == ast::ExprKind::Table &&
                    std::static_pointer_cast<ast::TableExpr>(table)->foldable) {
                auto literal = std::static_pointer_cast<ast::TableExpr>(table);
                const auto arrayCount = static_cast<std::uint32_t>(std::count_if(
                    literal->fields.begin(), literal->fields.end(),
                    [](const ast::TableExpr::Field& field) { return field.arrayLike; }));
                const auto numericIndex = static_cast<std::uint32_t>(insn.c) + 1;
                literal->fields.push_back({std::move(key), std::move(value),
                                           numericIndex == arrayCount + 1});
            } else {
                auto st = std::make_shared<ast::AssignStmt>();
                st->targets.push_back(std::make_shared<ast::IndexExpr>(
                    std::move(table), std::move(key)));
                st->values.push_back(std::move(value));
                out.push_back(st);
            }
            break;
        }

        case ir::Opcode::Add:
        case ir::Opcode::Sub:
        case ir::Opcode::Mul:
        case ir::Opcode::Div:
        case ir::Opcode::Mod:
        case ir::Opcode::Pow:
        case ir::Opcode::IDiv: {
            ast::BinOp op = ast::BinOp::Add;
            if (insn.opcode == ir::Opcode::Sub)  op = ast::BinOp::Sub;
            if (insn.opcode == ir::Opcode::Mul)  op = ast::BinOp::Mul;
            if (insn.opcode == ir::Opcode::Div)  op = ast::BinOp::Div;
            if (insn.opcode == ir::Opcode::Mod)  op = ast::BinOp::Mod;
            if (insn.opcode == ir::Opcode::Pow)  op = ast::BinOp::Pow;
            if (insn.opcode == ir::Opcode::IDiv) op = ast::BinOp::IDiv;
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BinaryExpr>(
                op, regs.getRead(insn.b, out), regs.getRead(insn.c, out)));
            break;
        }

        case ir::Opcode::AddK:
        case ir::Opcode::SubK:
        case ir::Opcode::MulK:
        case ir::Opcode::DivK:
        case ir::Opcode::ModK:
        case ir::Opcode::PowK:
        case ir::Opcode::AndK:
        case ir::Opcode::OrK:
        case ir::Opcode::IDivK: {
            const auto& proto = *ctx.proto;
            if (insn.c >= proto.constants.size()) break;
            const auto& constant = proto.constants[insn.c];
            ast::ExprPtr rhs;
            switch (constant.tag) {
            case bytecode::ConstantTag::Nil:
                rhs = std::make_shared<ast::NilExpr>(); break;
            case bytecode::ConstantTag::Boolean:
                rhs = std::make_shared<ast::BoolExpr>(constant.boolValue); break;
            case bytecode::ConstantTag::Number:
                rhs = std::make_shared<ast::NumberExpr>(constant.numberValue); break;
            case bytecode::ConstantTag::String:
                rhs = std::make_shared<ast::StringExpr>(constantString(*ctx.chunk, constant)); break;
            default:
                break;
            }
            if (!rhs) break;
            ast::BinOp op = ast::BinOp::Add;
            switch (insn.opcode) {
            case ir::Opcode::SubK: op = ast::BinOp::Sub; break;
            case ir::Opcode::MulK: op = ast::BinOp::Mul; break;
            case ir::Opcode::DivK: op = ast::BinOp::Div; break;
            case ir::Opcode::ModK: op = ast::BinOp::Mod; break;
            case ir::Opcode::PowK: op = ast::BinOp::Pow; break;
            case ir::Opcode::AndK: op = ast::BinOp::And; break;
            case ir::Opcode::OrK: op = ast::BinOp::Or; break;
            case ir::Opcode::IDivK: op = ast::BinOp::IDiv; break;
            default: break;
            }
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BinaryExpr>(op, regs.getRead(insn.b, out), rhs));
            break;
        }

        case ir::Opcode::And:
        case ir::Opcode::Or:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BinaryExpr>(
                insn.opcode == ir::Opcode::And ? ast::BinOp::And : ast::BinOp::Or,
                regs.getRead(insn.b, out), regs.getRead(insn.c, out)));
            break;

        case ir::Opcode::SubRk:
        case ir::Opcode::DivRk: {
            const auto& proto = *ctx.proto;
            if (insn.b >= proto.constants.size()) break;
            const auto& constant = proto.constants[insn.b];
            ast::ExprPtr lhs;
            switch (constant.tag) {
            case bytecode::ConstantTag::Nil: lhs = std::make_shared<ast::NilExpr>(); break;
            case bytecode::ConstantTag::Boolean: lhs = std::make_shared<ast::BoolExpr>(constant.boolValue); break;
            case bytecode::ConstantTag::Number: lhs = std::make_shared<ast::NumberExpr>(constant.numberValue); break;
            case bytecode::ConstantTag::String: lhs = std::make_shared<ast::StringExpr>(constantString(*ctx.chunk, constant)); break;
            default: break;
            }
            if (lhs) {
                const auto op = insn.opcode == ir::Opcode::SubRk ? ast::BinOp::Sub : ast::BinOp::Div;
                setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BinaryExpr>(op, lhs, regs.getRead(insn.c, out)));
            }
            break;
        }

        case ir::Opcode::Concat: {
            ast::ExprPtr value = regs.getRead(insn.b, out);
            for (std::uint32_t r = static_cast<std::uint32_t>(insn.b) + 1; r <= insn.c; ++r) {
                value = std::make_shared<ast::BinaryExpr>(
                    ast::BinOp::Concat, std::move(value), regs.getRead(r, out));
            }
            setRegisterValue(ctx, out, regs, insn, insn.a, std::move(value));
            break;
        }

        case ir::Opcode::Not:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::UnaryExpr>(
                ast::UnOp::Not, regs.getRead(insn.b, out)));
            break;
        case ir::Opcode::Minus:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::UnaryExpr>(
                ast::UnOp::Neg, regs.getRead(insn.b, out)));
            break;
        case ir::Opcode::Length:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::UnaryExpr>(
                ast::UnOp::Len, regs.getRead(insn.b, out)));
            break;

        case ir::Opcode::NameCall: {
            if (i + 1 < fn.instructions.size() &&
                fn.instructions[i + 1].opcode == ir::Opcode::Call) {
                const auto& callInsn = fn.instructions[i + 1];
                const auto& proto = *ctx.proto;
                std::string method;
                if (insn.aux < proto.constants.size())
                    method = constantString(*ctx.chunk, proto.constants[insn.aux]);

                // A method receiver is evaluated before its explicit arguments.
                auto receiver = regs.getRead(insn.b, out);
                std::vector<ast::ExprPtr> args;
                if (callInsn.b != 0) {
                    // B counts the function, implicit self, and explicit args.
                    for (std::uint32_t a = 0; a + 2 < callInsn.b; ++a)
                        args.push_back(regs.getRead(static_cast<std::uint32_t>(insn.a) + 2 + a, out));
                } else {
                    // Open argument list: the final argument may be a multret call.
                    args = collectOpenArguments(
                        regs, out, static_cast<std::uint32_t>(insn.a) + 2);
                    regs.clearOpenResult();
                }
                auto methodCall = std::make_shared<ast::MethodCallExpr>(
                    std::move(receiver), method, std::move(args), callInsn.c == 0);
                // NAMECALL.B is the receiver register, not the destination
                // of the call result. Renaming it to the method name corrupts
                // every later use of the receiver.
                if (callInsn.c == 1) {
                    auto st = std::make_shared<ast::CallStmt>();
                    st->call = std::move(methodCall);
                    out.push_back(st);
                    regs.invalidate(insn.a);
                    regs.clearOpenResult();
                } else if (callInsn.c == 0) {
                    setRegisterValue(ctx, out, regs, callInsn, insn.a,
                                     std::move(methodCall));
                    regs.setOpenResult(insn.a);
                } else {
                    setMultipleRegisterValues(
                        ctx, out, regs, callInsn, insn.a,
                        static_cast<std::uint32_t>(callInsn.c - 1),
                        std::move(methodCall));
                    regs.clearOpenResult();
                }
                ++i;
            }
            break;
        }

        case ir::Opcode::Call: {
            // Evaluate/materialize the callee before its argument list.
            auto callee = regs.getRead(insn.a, out);
            std::vector<ast::ExprPtr> args;
            if (insn.b != 0) {
                for (std::uint32_t a = 0; a + 1 < insn.b; ++a)
                    args.push_back(regs.getRead(static_cast<std::uint32_t>(insn.a) + 1 + a, out));
            } else {
                args = collectOpenArguments(
                    regs, out, static_cast<std::uint32_t>(insn.a) + 1);
                regs.clearOpenResult();
            }
            const bool multret = (insn.c == 0);
            auto call = std::make_shared<ast::CallExpr>(
                std::move(callee), std::move(args), multret);
            if (insn.c == 1) {
                auto st = std::make_shared<ast::CallStmt>();
                st->call = std::move(call);
                out.push_back(st);
                regs.invalidate(insn.a);
                regs.clearOpenResult();
            } else if (multret) {
                setRegisterValue(ctx, out, regs, insn, insn.a, std::move(call));
                regs.setOpenResult(insn.a);
            } else {
                setMultipleRegisterValues(
                    ctx, out, regs, insn, insn.a,
                    static_cast<std::uint32_t>(insn.c - 1),
                    std::move(call));
                regs.clearOpenResult();
            }
            break;
        }

        case ir::Opcode::Return: {
            // The compiler appends an empty terminal RETURN to every function.
            // It is equivalent to falling off the end and should not be emitted.
            if (insn.b == 1 && insn.pc + insn.size >= ctx.proto->code.size())
                break;
            auto st = std::make_shared<ast::ReturnStmt>();
            if (insn.b != 0) {
                for (std::uint32_t a = 0; a + 1 < insn.b; ++a)
                    st->values.push_back(regs.get(static_cast<std::uint32_t>(insn.a) + a));
            } else {
                st->values = collectOpenArguments(regs, out, insn.a, false);
                regs.clearOpenResult();
            }
            out.push_back(st);
            break;
        }

        case ir::Opcode::LoadKx: {
            const auto& proto = *ctx.proto;
            if (insn.aux < proto.constants.size()) {
                const auto& c = proto.constants[insn.aux];
                switch (c.tag) {
                case bytecode::ConstantTag::Nil:
                    setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::NilExpr>()); break;
                case bytecode::ConstantTag::Boolean:
                    setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::BoolExpr>(c.boolValue)); break;
                case bytecode::ConstantTag::Number:
                    setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::NumberExpr>(c.numberValue)); break;
                case bytecode::ConstantTag::IntegerDeprecated:
                    setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::IntegerExpr>(c.integerValue)); break;
                case bytecode::ConstantTag::String:
                    setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::StringExpr>(constantString(*ctx.chunk, c))); break;
                default: break;
                }
            }
            break;
        }

        case ir::Opcode::NewTable:
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::TableExpr>());
            break;

        case ir::Opcode::DupTable: {
            auto table = std::make_shared<ast::TableExpr>();
            if (insn.d >= 0 && static_cast<std::size_t>(insn.d) < ctx.proto->constants.size()) {
                const auto& tableConstant = ctx.proto->constants[static_cast<std::size_t>(insn.d)];
                if (tableConstant.tag == bytecode::ConstantTag::TableWithConstants) {
                    const auto makeConstantExpression = [&](std::uint32_t constantIndex) -> ast::ExprPtr {
                        if (constantIndex >= ctx.proto->constants.size()) return {};
                        const auto& constant = ctx.proto->constants[constantIndex];
                        switch (constant.tag) {
                        case bytecode::ConstantTag::Nil:
                            return std::make_shared<ast::NilExpr>();
                        case bytecode::ConstantTag::Boolean:
                            return std::make_shared<ast::BoolExpr>(constant.boolValue);
                        case bytecode::ConstantTag::Number:
                            return std::make_shared<ast::NumberExpr>(constant.numberValue);
                        case bytecode::ConstantTag::IntegerDeprecated:
                            return std::make_shared<ast::IntegerExpr>(constant.integerValue);
                        case bytecode::ConstantTag::String:
                            if (constant.stringIndex < ctx.chunk->strings.size())
                                return std::make_shared<ast::StringExpr>(
                                    ctx.chunk->strings[constant.stringIndex]);
                            return {};
                        default:
                            return {};
                        }
                    };
                    const std::size_t count = std::min(
                        tableConstant.tableKeys.size(), tableConstant.tableValues.size());
                    table->fields.reserve(count);
                    for (std::size_t field = 0; field < count; ++field) {
                        auto key = makeConstantExpression(tableConstant.tableKeys[field]);
                        auto value = makeConstantExpression(tableConstant.tableValues[field]);
                        if (key && value)
                            table->fields.push_back({std::move(key), std::move(value), false});
                        else if (ctx.diagnostics)
                            ctx.diagnostics->warning("IL5011",
                                "A DUPTABLE constant field could not be represented as a source literal");
                    }
                }
            }
            setRegisterValue(ctx, out, regs, insn, insn.a, std::move(table));
            break;
        }

        case ir::Opcode::SetList: {
            // SETLIST A B C AUX: table R[A], values start at R[B],
            // count is C - 1, and AUX is the zero-based starting array index.
            auto table = regs.get(insn.a);
            if (table && table->kind == ast::ExprKind::Table &&
                std::static_pointer_cast<ast::TableExpr>(table)->foldable && insn.c > 1) {
                auto literal = std::static_pointer_cast<ast::TableExpr>(table);
                const std::uint32_t count = static_cast<std::uint32_t>(insn.c - 1);
                for (std::uint32_t item = 0; item < count; ++item) {
                    const auto sourceReg = static_cast<std::uint32_t>(insn.b) + item;
                    const auto numericIndex = static_cast<std::uint32_t>(insn.aux) + item + 1;
                    const auto arrayCount = static_cast<std::uint32_t>(std::count_if(
                        literal->fields.begin(), literal->fields.end(),
                        [](const ast::TableExpr::Field& field) { return field.arrayLike; }));
                    literal->fields.push_back({
                        std::make_shared<ast::NumberExpr>(numericIndex),
                        regs.getRead(sourceReg, out), numericIndex == arrayCount + 1});
                }
            } else if (insn.c == 0) {
                // Open SETLIST consumes the complete result tuple produced by
                // the immediately preceding CALL/GETVARARGS. In a still-
                // foldable table constructor, Lua's final-field expansion
                // exactly represents that tuple without guessing its arity.
                if (regs.hasOpenResult() && regs.openResultReg() == insn.b &&
                    table && table->kind == ast::ExprKind::Table &&
                    std::static_pointer_cast<ast::TableExpr>(table)->foldable) {
                    auto literal = std::static_pointer_cast<ast::TableExpr>(table);
                    auto tail = regs.getRead(insn.b, out);
                    const bool expands = tail && (
                        (tail->kind == ast::ExprKind::Call &&
                         std::static_pointer_cast<ast::CallExpr>(tail)->multret) ||
                        (tail->kind == ast::ExprKind::MethodCall &&
                         std::static_pointer_cast<ast::MethodCallExpr>(tail)->multret) ||
                        tail->kind == ast::ExprKind::Vararg);
                    if (expands) {
                        const auto numericIndex = static_cast<std::uint32_t>(insn.aux) + 1;
                        const auto arrayCount = static_cast<std::uint32_t>(std::count_if(
                            literal->fields.begin(), literal->fields.end(),
                            [](const ast::TableExpr::Field& field) { return field.arrayLike; }));
                        literal->fields.push_back({
                            std::make_shared<ast::NumberExpr>(numericIndex),
                            std::move(tail), numericIndex == arrayCount + 1});
                    } else if (ctx.diagnostics) {
                        ctx.diagnostics->warning("IL5013",
                            "Open SETLIST result was not a multret expression; table mutation was not folded");
                    }
                } else if (ctx.diagnostics) {
                    ctx.diagnostics->warning("IL5014",
                        "Open SETLIST targets a non-foldable table or has no matching open-result producer; mutation could not be represented exactly");
                }
                regs.clearOpenResult();
            }
            break;
        }

        case ir::Opcode::NewClosure: {
            if (insn.d < 0)
                break;
            if (auto function = functionForChild(
                    ctx, static_cast<std::uint32_t>(insn.d))) {
                setRegisterValue(ctx, out, regs, insn, insn.a, function);
            }
            break;
        }

        case ir::Opcode::DupClosure: {
            if (insn.d < 0 ||
                static_cast<std::size_t>(insn.d) >= ctx.proto->constants.size())
                break;
            const auto& constant = ctx.proto->constants[static_cast<std::size_t>(insn.d)];
            if (constant.tag != bytecode::ConstantTag::Closure)
                break;
            if (auto function = functionForProto(ctx, constant.protoIndex))
                setRegisterValue(ctx, out, regs, insn, insn.a, function);
            break;
        }

        case ir::Opcode::Capture:
        case ir::Opcode::PrepVarArgs:
        case ir::Opcode::CloseUpvals:
        case ir::Opcode::FastCall:
        case ir::Opcode::FastCall1:
        case ir::Opcode::FastCall2:
        case ir::Opcode::FastCall2K:
        case ir::Opcode::FastCall3:
        case ir::Opcode::NativeCall:
        case ir::Opcode::ForNPrep:
        case ir::Opcode::ForNLoop:
        case ir::Opcode::ForGPrep:
        case ir::Opcode::ForGPrepInext:
        case ir::Opcode::ForGPrepNext:
        case ir::Opcode::ForGLoop:
            break;

        case ir::Opcode::GetVarArgs: {
            auto values = std::make_shared<ast::VarargExpr>();
            if (insn.b == 0) {
                setRegisterValue(ctx, out, regs, insn, insn.a, std::move(values));
                regs.setOpenResult(insn.a);
            } else if (insn.b == 2) {
                setRegisterValue(ctx, out, regs, insn, insn.a, std::move(values));
                regs.clearOpenResult();
            } else if (insn.b > 2) {
                setMultipleRegisterValues(
                    ctx, out, regs, insn, insn.a,
                    static_cast<std::uint32_t>(insn.b - 1),
                    std::move(values));
                regs.clearOpenResult();
            } else {
                // B == 1 requests zero results.
                regs.clearOpenResult();
            }
            break;
        }

        default:
            break;
        }
    }

    return true;
}

bool reconstructModule(const ir::Module& module,
                       const ir::ModuleAnalysis& analysis,
                       const bytecode::Chunk& chunk,
                       const Options& options,
                       Diagnostics& diagnostics,
                       ast::Block& outMain,
                       std::vector<std::shared_ptr<ast::FunctionExpr>>& outFunctions);

ast::Block buildFunctionStraightLine(FunctionContext& ctx) {
    inferSemanticRegisterNames(ctx);
    ast::Block out;
    out.reserve(ctx.irFn->instructions.size());
    RegisterState regs(ctx.naming, ctx.irFn->maxStackSize);
    buildStraightLine(ctx, out, regs);
    return out;
}

std::vector<ast::Block> buildFunctionBlockBodies(FunctionContext& ctx) {
    const auto& cfg = ctx.cfa->cfg;
    std::vector<ast::Block> bodies(cfg.blocks.size());
    ctx.branchRegisterValues.assign(cfg.blocks.size(), {});
    RegisterState regs(ctx.naming, ctx.irFn->maxStackSize);

    // Instructions in each block are contiguous in the decoded instruction
    // vector. Reusing one register state keeps names and expression values
    // stable while the blocks are visited in bytecode order.
    for (const auto& block : cfg.blocks) {
        if (block.instructionIndices.empty()) continue;
        const std::size_t first = block.instructionIndices.front();
        const std::size_t end = static_cast<std::size_t>(block.instructionIndices.back()) + 1;
        std::size_t bodyStart = first;

        // At a structured loop header, the VM registers contain iteration
        // state from the previous setup pass. Replace those values with the
        // source-level loop variables before reconstructing body expressions.
        // This prevents the initial numeric bound from leaking into the body.
        for (const auto& loop : ctx.cfa->loops) {
            if (loop.header != block.id)
                continue;

            const ir::Instruction* loopTail = nullptr;
            const auto findTail = [&](std::uint32_t blockId) -> const ir::Instruction* {
                if (blockId >= cfg.blocks.size() ||
                    cfg.blocks[blockId].instructionIndices.empty())
                    return nullptr;
                const auto tailIndex = cfg.blocks[blockId].instructionIndices.back();
                return tailIndex < ctx.irFn->instructions.size()
                    ? &ctx.irFn->instructions[tailIndex] : nullptr;
            };

            loopTail = findTail(loop.header);
            if (!loopTail ||
                (loopTail->opcode != ir::Opcode::ForNLoop &&
                 loopTail->opcode != ir::Opcode::ForGLoop)) {
                loopTail = nullptr;
                for (const auto latch : loop.latches) {
                    const auto* candidate = findTail(latch);
                    if (candidate &&
                        (candidate->opcode == ir::Opcode::ForNLoop ||
                         candidate->opcode == ir::Opcode::ForGLoop)) {
                        loopTail = candidate;
                        break;
                    }
                }
            }
            if (!loopTail)
                continue;

            const std::uint32_t base = loopTail->a;
            if (loopTail->opcode == ir::Opcode::ForNLoop) {
                std::uint32_t variableReg = base + 2;
                const auto& firstInstruction = ctx.irFn->instructions[first];
                if (firstInstruction.opcode == ir::Opcode::Move &&
                    firstInstruction.b == base + 2 &&
                    firstInstruction.a != base + 2) {
                    variableReg = firstInstruction.a;
                    ++bodyStart; // omit the compiler-generated index copy
                }

                const std::string& known = ctx.naming.registerName(variableReg);
                const std::string variableName = known.empty()
                    ? ctx.naming.suggestForRegister(variableReg)
                    : known;
                regs.set(variableReg,
                         std::make_shared<ast::LocalExpr>(variableName));
            } else {
                std::uint32_t variableCount = loopTail->aux & 0xffu;
                if (variableCount == 0)
                    variableCount = 1;

                for (std::uint32_t variable = 0; variable < variableCount; ++variable) {
                    const std::uint32_t reg = base + 3 + variable;
                    const std::string fallback = variable == 0 ? "key" :
                        (variable == 1 ? "value" : "value" + std::to_string(variable));
                    const std::string& known = ctx.naming.registerName(reg);
                    const std::string variableName = known.empty()
                        ? ctx.naming.suggestForRegister(reg, fallback)
                        : known;
                    regs.set(reg,
                             std::make_shared<ast::LocalExpr>(variableName));
                }
            }
        }

        if (bodyStart < end)
            buildStraightLine(ctx, bodies[block.id], regs, bodyStart, end);
        ctx.branchRegisterValues[block.id] = regs.snapshot();
    }
    return bodies;
}

} // namespace reconstruction
} // namespace insaneluau
