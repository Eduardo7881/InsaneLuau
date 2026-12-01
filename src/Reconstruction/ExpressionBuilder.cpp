#include "InsaneLuau/Reconstruction.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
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

std::string inferFunctionName(const bytecode::Prototype& proto,
                              const bytecode::Chunk& chunk) {
    if (proto.debug.debugNameIndex < chunk.strings.size()) {
        const std::string& n = chunk.strings[proto.debug.debugNameIndex];
        if (!n.empty()) return n;
    }
    return {};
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

        case ir::Opcode::DupTable:
            // The compact table-template constant layout varies by bytecode
            // version. Preserve the table value without inventing key/value
            // pairs when the reader has not decoded a portable representation.
            setRegisterValue(ctx, out, regs, insn, insn.a, std::make_shared<ast::TableExpr>());
            break;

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
            }
            // C == 0 denotes an open-ended/multi-return range. Its exact
            // runtime arity cannot be recovered from this instruction alone.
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
