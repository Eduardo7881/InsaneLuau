#include "InsaneLuau/Reconstruction.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace insaneluau {
namespace reconstruction {

namespace {

constexpr std::uint32_t kNoBlock = 0xFFFFFFFFu;
constexpr std::uint32_t kNoLoop  = 0xFFFFFFFFu;

// AST helpers ---------------------------------------------------------------

ast::ExprPtr negate(ast::ExprPtr e) {
    // Fold obvious double-negation.
    if (e && e->kind == ast::ExprKind::Unary) {
        const auto& u = static_cast<const ast::UnaryExpr&>(*e);
        if (u.op == ast::UnOp::Not) return u.operand;
    }
    return std::make_shared<ast::UnaryExpr>(ast::UnOp::Not, std::move(e));
}

ast::ExprPtr makeComparison(ast::BinOp op, ast::ExprPtr lhs, ast::ExprPtr rhs) {
    return std::make_shared<ast::BinaryExpr>(op, std::move(lhs), std::move(rhs));
}

// The numeric-for VM layout is [limit, step, index, variable]. The source
// variable normally aliases the index register, but the compiler copies it
// into a separate register when its lifetime/capture requires one.
std::uint32_t numericForEntryBlock(const ir::ControlFlowGraph& cfg,
                                   const ir::NaturalLoop& loop) {
    std::uint32_t entry = kNoBlock;
    std::uint32_t earliestPc = 0xFFFFFFFFu;
    for (const auto blockId : loop.blocks) {
        if (blockId >= cfg.blocks.size()) continue;
        if (cfg.blocks[blockId].startPc < earliestPc) {
            earliestPc = cfg.blocks[blockId].startPc;
            entry = blockId;
        }
    }
    return entry;
}

const ir::Instruction* numericForVariableCopy(
    const ir::Function& fn, const ir::ControlFlowGraph& cfg,
    const ir::NaturalLoop& loop, std::uint32_t base) {
    const auto entry = numericForEntryBlock(cfg, loop);
    if (entry == kNoBlock || entry >= cfg.blocks.size())
        return nullptr;

    const auto& block = cfg.blocks[entry];
    if (block.instructionIndices.empty())
        return nullptr;

    const auto index = block.instructionIndices.front();
    if (index >= fn.instructions.size())
        return nullptr;

    const auto& first = fn.instructions[index];
    if (first.opcode == ir::Opcode::Move &&
        first.b == base + 2 && first.a != base + 2)
        return &first;
    return nullptr;
}

std::uint32_t numericForVariableRegister(
    const ir::Function& fn, const ir::ControlFlowGraph& cfg,
    const ir::NaturalLoop& loop, std::uint32_t base) {
    if (const auto* copy = numericForVariableCopy(fn, cfg, loop, base))
        return copy->a;
    return base + 2;
}

// Structurer ----------------------------------------------------------------

struct Structurer {
    const ir::Function&              fn;
    const ir::ControlFlowGraph&      cfg;
    const ir::DominatorInfo&         dom;
    const std::vector<ir::NaturalLoop>& loops;
    FunctionContext&                 ctx;

    // Structured bodies for blocks that would otherwise be re-entered.
    std::vector<ast::Block> blockBodies;
    // Blocks already consumed by an enclosing construct.
    std::unordered_set<std::uint32_t> consumed;

    Structurer(FunctionContext& c)
        : fn(*c.irFn), cfg(c.cfa->cfg), dom(c.cfa->dominators),
          loops(c.cfa->loops), ctx(c), blockBodies(buildFunctionBlockBodies(c)) {}

    const ir::NaturalLoop* loopForHeader(std::uint32_t blockId) const {
        for (const auto& l : loops)
            if (l.header == blockId) return &l;
        return nullptr;
    }

    const ir::NaturalLoop* loopForTail(std::uint32_t blockId) const {
        for (const auto& loop : loops) {
            if (std::find(loop.latches.begin(), loop.latches.end(), blockId) ==
                loop.latches.end())
                continue;
            if (loopInstruction(loop, ir::Opcode::ForNLoop) ||
                loopInstruction(loop, ir::Opcode::ForGLoop))
                return &loop;
        }
        return nullptr;
    }

    const ir::Instruction* lastInsn(std::uint32_t blockId) const {
        if (blockId == kNoBlock || blockId >= cfg.blocks.size()) return nullptr;
        const auto& b = cfg.blocks[blockId];
        if (b.instructionIndices.empty()) return nullptr;
        return &fn.instructions[b.instructionIndices.back()];
    }

    const ir::Instruction* loopInstruction(const ir::NaturalLoop& loop,
                                           ir::Opcode opcode) const {
        if (const auto* instruction = lastInsn(loop.header)) {
            if (instruction->opcode == opcode) return instruction;
        }
        for (const auto latch : loop.latches) {
            if (const auto* instruction = lastInsn(latch)) {
                if (instruction->opcode == opcode) return instruction;
            }
        }
        return nullptr;
    }

    bool isConditional(std::uint32_t blockId) const {
        const auto* i = lastInsn(blockId);
        return i && ir::classifyBranch(*i) == ir::BranchKind::Conditional;
    }

    bool isReturn(std::uint32_t blockId) const {
        const auto* i = lastInsn(blockId);
        return i && i->opcode == ir::Opcode::Return;
    }

    bool isUnconditionalJump(std::uint32_t blockId) const {
        const auto* i = lastInsn(blockId);
        return i && (i->opcode == ir::Opcode::Jump ||
                     i->opcode == ir::Opcode::JumpBack ||
                     i->opcode == ir::Opcode::JumpX);
    }

    // Build the expression that represents the branch condition of `blockId`.
    // Returns {condition, thenBlock, elseBlock}. The condition, when true,
    // jumps to thenBlock; when false, falls through to elseBlock.
    struct Branch {
        ast::ExprPtr condition;
        std::uint32_t thenBlock = kNoBlock;
        std::uint32_t elseBlock = kNoBlock;
        bool invert = false;    // emit `if not condition`
    };

    bool decodeBranch(std::uint32_t blockId, Branch& out) const {
        const auto* insn = lastInsn(blockId);
        if (!insn) return false;

        // Reconstruct operands. The straight-line pass produced expressions
        // for the registers used by the comparison; we re-derive them here.
        // For the branch instruction, B and C (or D and AUX) carry the operands.
        auto reg = [&](std::uint8_t r) -> ast::ExprPtr {
            if (blockId < ctx.branchRegisterValues.size() &&
                r < ctx.branchRegisterValues[blockId].size() &&
                ctx.branchRegisterValues[blockId][r]) {
                return ctx.branchRegisterValues[blockId][r];
            }
            return std::make_shared<ast::LocalExpr>(ctx.naming.suggestForRegister(r));
        };

        switch (insn->opcode) {
        case ir::Opcode::JumpIf:
            out.condition = reg(insn->a);
            break;
        case ir::Opcode::JumpIfNot:
            out.condition = negate(reg(insn->a));
            break;
        case ir::Opcode::JumpIfEq:
            out.condition = makeComparison(ast::BinOp::Eq, reg(insn->a), reg(static_cast<std::uint8_t>(insn->aux & 0xffu)));
            break;
        case ir::Opcode::JumpIfNotEq:
            out.condition = makeComparison(ast::BinOp::Ne, reg(insn->a), reg(static_cast<std::uint8_t>(insn->aux & 0xffu)));
            break;
        case ir::Opcode::JumpIfLt:
            out.condition = makeComparison(ast::BinOp::Lt, reg(insn->a), reg(static_cast<std::uint8_t>(insn->aux & 0xffu)));
            break;
        case ir::Opcode::JumpIfLe:
            out.condition = makeComparison(ast::BinOp::Le, reg(insn->a), reg(static_cast<std::uint8_t>(insn->aux & 0xffu)));
            break;
        case ir::Opcode::JumpIfNotLt:
            out.condition = negate(makeComparison(ast::BinOp::Lt, reg(insn->a), reg(static_cast<std::uint8_t>(insn->aux & 0xffu))));
            break;
        case ir::Opcode::JumpIfNotLe:
            out.condition = negate(makeComparison(ast::BinOp::Le, reg(insn->a), reg(static_cast<std::uint8_t>(insn->aux & 0xffu))));
            break;
        case ir::Opcode::JumpXEqKNil:
        case ir::Opcode::JumpXEqKB:
        case ir::Opcode::JumpXEqKN:
        case ir::Opcode::JumpXEqKS: {
            ast::ExprPtr constant;
            const std::uint32_t constantIndex = insn->aux & 0x00ffffffu;
            if (insn->opcode == ir::Opcode::JumpXEqKNil) {
                constant = std::make_shared<ast::NilExpr>();
            } else if (insn->opcode == ir::Opcode::JumpXEqKB) {
                constant = std::make_shared<ast::BoolExpr>((insn->aux & 1u) != 0);
            } else if (constantIndex < ctx.proto->constants.size()) {
                const auto& c = ctx.proto->constants[constantIndex];
                switch (c.tag) {
                case bytecode::ConstantTag::Nil:
                    constant = std::make_shared<ast::NilExpr>(); break;
                case bytecode::ConstantTag::Boolean:
                    constant = std::make_shared<ast::BoolExpr>(c.boolValue); break;
                case bytecode::ConstantTag::Number:
                    constant = std::make_shared<ast::NumberExpr>(c.numberValue); break;
                case bytecode::ConstantTag::String:
                    if (c.stringIndex < ctx.chunk->strings.size())
                        constant = std::make_shared<ast::StringExpr>(ctx.chunk->strings[c.stringIndex]);
                    break;
                default:
                    break;
                }
            }
            if (!constant) return false;
            out.condition = makeComparison(ast::BinOp::Eq, reg(insn->a), std::move(constant));
            if ((insn->aux & 0x80000000u) != 0)
                out.condition = negate(std::move(out.condition));
            break;
        }
        default:
            return false;
        }

        const auto& succ = cfg.blocks[blockId].successors;
        if (succ.size() != 2) return false;
        const std::int64_t target = ir::getJumpTarget(*insn);
        const auto targetBlock = (target >= 0 && target < static_cast<std::int64_t>(cfg.codeWordCount))
                                     ? cfg.blockOfWord[static_cast<std::size_t>(target)]
                                     : kNoBlock;
        if (targetBlock == kNoBlock) return false;
        out.condition = simplifyExpression(std::move(out.condition));
        out.thenBlock = targetBlock;
        out.elseBlock = (succ[0] == targetBlock) ? succ[1] : succ[0];
        return true;
    }

    // ---------------------------------------------------------------------
    // Straight-line block emission
    // ---------------------------------------------------------------------
    void emitStraightLine(std::uint32_t blockId, ast::Block& out) {
        if (blockId == kNoBlock || blockId >= cfg.blocks.size()) return;
        if (!consumed.insert(blockId).second) return;

        if (blockId < blockBodies.size()) {
            for (const auto& statement : blockBodies[blockId])
                out.push_back(statement);
        }
    }

    // ---------------------------------------------------------------------
    // Loop structuring
    // ---------------------------------------------------------------------
    void appendLoopBodyBlocks(const ir::NaturalLoop& loop, ast::Block& out,
                              bool skipHeader = false) {
        const auto parentIndex = static_cast<std::uint32_t>(&loop - loops.data());
        std::unordered_set<std::uint32_t> nestedBlocks;
        for (const auto blockId : loop.blocks) {
            if (nestedBlocks.count(blockId)) continue;
            if (skipHeader && blockId == loop.header) continue;

            const ir::NaturalLoop* child = nullptr;
            for (const auto& candidate : loops) {
                if (candidate.parent == parentIndex && candidate.header == blockId) {
                    child = &candidate;
                    break;
                }
            }
            if (child) {
                auto nested = structureLoop(*child);
                out.insert(out.end(), nested.begin(), nested.end());
                nestedBlocks.insert(child->blocks.begin(), child->blocks.end());
                continue;
            }

            ast::Block part;
            emitStraightLine(blockId, part);
            out.insert(out.end(), part.begin(), part.end());
        }
    }

    ast::Block structureLoop(const ir::NaturalLoop& loop) {
        ast::Block body;

        // Find the loop header block and its latch(es).
        const std::uint32_t header = loop.header;

        // Luau places FORNLOOP/FORGLOOP at the loop tail. PREP instructions
        // usually live in the pre-header, outside the natural-loop body.
        if (loopInstruction(loop, ir::Opcode::ForNLoop))
            return structureNumericFor(loop);
        if (loopInstruction(loop, ir::Opcode::ForGLoop))
            return structureGenericFor(loop);

        // Detect repeat/until: latch is conditional and its fall-through is
        // the loop exit; the header is not a conditional block.
        for (auto latch : loop.latches) {
            const auto* lInsn = lastInsn(latch);
            if (lInsn && ir::classifyBranch(*lInsn) == ir::BranchKind::Conditional) {
                // If the conditional's jump target is the header, this is
                // repeat/until. Otherwise it is a while with a bottom test
                // (rare in luau-compile output).
                const auto t = ir::getJumpTarget(*lInsn);
                const auto tBlock = (t >= 0 && t < static_cast<std::int64_t>(cfg.codeWordCount))
                                        ? cfg.blockOfWord[static_cast<std::size_t>(t)]
                                        : kNoBlock;
                if (tBlock == header) {
                    return structureRepeat(loop, latch);
                }
            }
        }

        // Default: while-style. Header is a conditional that jumps out.
        return structureWhile(loop);
    }

    ast::Block structureWhile(const ir::NaturalLoop& loop) {
        ast::Block out;
        auto statement = std::make_shared<ast::WhileStmt>();
        statement->condition = std::make_shared<ast::BoolExpr>(true);

        // A while-condition's basic block can contain real work (including
        // locals and calls) before the branch. Emitting `while condition` can
        // move that work after the first condition check; instead preserve the
        // bytecode order with `while true`, then break on the exit edge.
        Branch branch;
        const bool hasCondition = decodeBranch(loop.header, branch);
        if (hasCondition) {
            const auto contains = [&](std::uint32_t id) {
                return std::find(loop.blocks.begin(), loop.blocks.end(), id) != loop.blocks.end();
            };
            const bool thenInside = contains(branch.thenBlock);
            const bool elseInside = contains(branch.elseBlock);

            ast::Block headerStatements;
            emitStraightLine(loop.header, headerStatements);
            statement->body.insert(statement->body.end(),
                                   headerStatements.begin(), headerStatements.end());

            if (thenInside != elseInside) {
                auto exitCheck = std::make_shared<ast::IfStmt>();
                auto breakStatement = std::make_shared<ast::BreakStmt>();
                // Branch::condition is true on the taken target edge.
                // If the target is inside, false exits; otherwise true exits.
                auto breakCondition = thenInside
                    ? negate(branch.condition)
                    : branch.condition;
                breakCondition = simplifyExpression(std::move(breakCondition));
                exitCheck->branches.emplace_back(
                    std::move(breakCondition), ast::Block{breakStatement});
                statement->body.push_back(exitCheck);
            } else {
                // An ambiguous loop edge cannot safely be converted to a
                // condition. Retain a diagnostic comment rather than invent
                // a condition that changes the loop's behavior.
                auto note = std::make_shared<ast::LabelStmt>();
                note->text = "-- InsaneLuau: loop exit condition could not be structured";
                statement->body.push_back(note);
                if (ctx.diagnostics)
                    ctx.diagnostics->warning("IL5011",
                        "Ambiguous while-loop exit edge in function #" +
                        std::to_string(ctx.fnIndex));
            }
            appendLoopBodyBlocks(loop, statement->body, true);
        } else {
            appendLoopBodyBlocks(loop, statement->body, false);
        }

        out.push_back(statement);
        return out;
    }

    ast::Block structureRepeat(const ir::NaturalLoop& loop, std::uint32_t latch) {
        ast::Block body;
        Branch br;
        if (!decodeBranch(latch, br)) return body;

        auto stmt = std::make_shared<ast::RepeatStmt>();
        // For repeat/until, the latch jumps to the header when true; the
        // loop repeats while the condition is false, so `until condition`
        // means "stop when true".
        stmt->condition = simplifyExpression(
            br.invert ? br.condition : negate(br.condition));

        // The latch may contain assignments/calls before its conditional
        // branch. Straight-line emission drops only the branch opcode itself.
        appendLoopBodyBlocks(loop, stmt->body, false);

        body.push_back(stmt);
        return body;
    }

    std::vector<ast::ExprPtr> loopSetupValues(
        const ir::NaturalLoop& loop, ir::Opcode prepOpcode,
        std::uint32_t base) const {
        for (const auto& block : cfg.blocks) {
            const auto* instruction = lastInsn(block.id);
            if (!instruction || instruction->a != base)
                continue;

            const bool genericPrep = prepOpcode == ir::Opcode::ForGPrep;
            const bool matchesPrep = instruction->opcode == prepOpcode ||
                (genericPrep &&
                 (instruction->opcode == ir::Opcode::ForGPrepInext ||
                  instruction->opcode == ir::Opcode::ForGPrepNext));
            if (!matchesPrep)
                continue;

            const auto fallthrough =
                static_cast<std::int64_t>(instruction->pc) + instruction->size;
            if (fallthrough < 0 ||
                fallthrough >= static_cast<std::int64_t>(cfg.codeWordCount))
                continue;
            const auto bodyBlock =
                cfg.blockOfWord[static_cast<std::size_t>(fallthrough)];
            if (std::find(loop.blocks.begin(), loop.blocks.end(), bodyBlock) ==
                loop.blocks.end())
                continue;

            if (block.id < ctx.branchRegisterValues.size())
                return ctx.branchRegisterValues[block.id];
        }
        return {};
    }

    ast::ExprPtr loopSetupRegister(
        const std::vector<ast::ExprPtr>& values, std::uint32_t reg) const {
        if (reg < values.size() && values[reg])
            return values[reg];
        return std::make_shared<ast::LocalExpr>(
            ctx.naming.suggestForRegister(reg));
    }

    ast::Block structureNumericFor(const ir::NaturalLoop& loop) {
        ast::Block out;
        const auto* instruction = loopInstruction(loop, ir::Opcode::ForNLoop);
        if (!instruction) return out;

        const std::uint32_t base = instruction->a;
        const auto setupValues = loopSetupValues(loop, ir::Opcode::ForNPrep, base);
        const auto variableReg =
            numericForVariableRegister(fn, cfg, loop, base);
        const std::string variable =
            ctx.naming.suggestForRegister(variableReg);
        auto statement = std::make_shared<ast::NumericForStmt>();
        statement->var = variable;
        // FORNPREP initializes [limit, step, index, variable]. Reuse the
        // expressions captured before the prep jump so constants and original
        // parameter expressions survive instead of becoming invented locals.
        statement->init = loopSetupRegister(setupValues, base + 2);
        statement->limit = loopSetupRegister(setupValues, base);
        statement->step = loopSetupRegister(setupValues, base + 1);

        // buildFunctionBlockBodies has already removed the compiler-generated
        // index-to-variable MOVE, so emit the reconstructed source body intact.
        appendLoopBodyBlocks(loop, statement->body, false);

        out.push_back(statement);
        return out;
    }

    ast::Block structureGenericFor(const ir::NaturalLoop& loop) {
        ast::Block out;
        const auto* instruction = loopInstruction(loop, ir::Opcode::ForGLoop);
        if (!instruction) return out;

        const std::uint32_t base = instruction->a;
        const auto setupValues = loopSetupValues(loop, ir::Opcode::ForGPrep, base);
        std::uint32_t variableCount = instruction->aux & 0xffu;
        if (variableCount == 0) variableCount = 1;

        auto statement = std::make_shared<ast::GenericForStmt>();
        for (std::uint32_t index = 0; index < variableCount; ++index) {
            std::string fallback;
            if (index == 0) fallback = "key";
            else if (index == 1) fallback = "value";
            else fallback = "value" + std::to_string(index);
            statement->vars.push_back(
                ctx.naming.suggestForRegister(base + 3 + index, fallback));
        }

        // Luau's generic-for register layout is [generator, state, index,
        // variables...]. The generator call receives the first three values.
        auto generator = loopSetupRegister(setupValues, base);
        // A final multret call already represents the iterator/state/control
        // triple as one source expression (most commonly pairs(table)).
        if (generator && generator->kind == ast::ExprKind::Call &&
            static_cast<const ast::CallExpr&>(*generator).multret) {
            statement->exprs.push_back(std::move(generator));
        } else {
            statement->exprs.push_back(std::move(generator));
            statement->exprs.push_back(loopSetupRegister(setupValues, base + 1));
            statement->exprs.push_back(loopSetupRegister(setupValues, base + 2));
        }

        appendLoopBodyBlocks(loop, statement->body, false);

        out.push_back(statement);
        return out;
    }

    // ---------------------------------------------------------------------
    // If / elseif / else structuring
    // ---------------------------------------------------------------------
    ast::Block structureIf(std::uint32_t blockId, std::uint32_t stopBlock,
                           std::unordered_set<std::uint32_t>& visited) {
        ast::Block out;
        Branch br;
        if (!decodeBranch(blockId, br)) return out;

        const std::uint32_t join = dom.postIdom.empty()
                                       ? kNoBlock
                                       : dom.postIdom[blockId];

        auto stmt = std::make_shared<ast::IfStmt>();
        ast::ExprPtr cond = simplifyExpression(
            br.invert ? negate(br.condition) : br.condition);

        // Determine the then/else bodies based on where the branches go.
        auto structureBranch = [&](std::uint32_t start, std::uint32_t stop) -> ast::Block {
            ast::Block b;
            std::uint32_t cur = start;
            std::unordered_set<std::uint32_t> localVisited;
            while (cur != kNoBlock && cur != stop && !localVisited.count(cur)) {
                localVisited.insert(cur);
                if (isConditional(cur)) {
                    const auto join2 = dom.postIdom.empty() ? kNoBlock : dom.postIdom[cur];
                    if (join2 != kNoBlock && join2 != cur) {
                        auto nested = structureIf(cur, join2, localVisited);
                        for (auto& s : nested) b.push_back(s);
                        cur = join2;
                    } else {
                        auto nested = std::make_shared<ast::DoStmt>();
                        emitStraightLine(cur, nested->body);
                        b.push_back(nested);
                        cur = cfg.blocks[cur].successors.empty()
                                  ? kNoBlock : cfg.blocks[cur].successors[0];
                    }
                } else {
                    emitStraightLine(cur, b);
                    if (isReturn(cur)) break;
                    const auto& succ = cfg.blocks[cur].successors;
                    cur = succ.empty() ? kNoBlock : succ[0];
                }
            }
            return b;
        };

        if (br.thenBlock != kNoBlock && br.thenBlock != join) {
            stmt->branches.emplace_back(cond, structureBranch(br.thenBlock, join));
        }
        if (br.elseBlock != kNoBlock && br.elseBlock != join) {
            // If `else` is itself a conditional, we could convert to
            // elseif. For now, nest it.
            stmt->hasElse = true;
            stmt->elseBody = structureBranch(br.elseBlock, join);
        }

        out.push_back(stmt);
        (void)stopBlock;
        (void)visited;
        return out;
    }

    bool expressionContainsFunction(const ast::ExprPtr& expression) const {
        if (!expression) return false;
        switch (expression->kind) {
        case ast::ExprKind::Function:
            return true;
        case ast::ExprKind::Index: {
            const auto& value = static_cast<const ast::IndexExpr&>(*expression);
            return expressionContainsFunction(value.table) || expressionContainsFunction(value.key);
        }
        case ast::ExprKind::Call: {
            const auto& value = static_cast<const ast::CallExpr&>(*expression);
            if (expressionContainsFunction(value.callee)) return true;
            for (const auto& arg : value.args)
                if (expressionContainsFunction(arg)) return true;
            return false;
        }
        case ast::ExprKind::MethodCall: {
            const auto& value = static_cast<const ast::MethodCallExpr&>(*expression);
            if (expressionContainsFunction(value.self)) return true;
            for (const auto& arg : value.args)
                if (expressionContainsFunction(arg)) return true;
            return false;
        }
        case ast::ExprKind::Binary: {
            const auto& value = static_cast<const ast::BinaryExpr&>(*expression);
            return expressionContainsFunction(value.lhs) || expressionContainsFunction(value.rhs);
        }
        case ast::ExprKind::Unary:
            return expressionContainsFunction(static_cast<const ast::UnaryExpr&>(*expression).operand);
        case ast::ExprKind::Table: {
            const auto& value = static_cast<const ast::TableExpr&>(*expression);
            for (const auto& field : value.fields)
                if (expressionContainsFunction(field.key) || expressionContainsFunction(field.value))
                    return true;
            return false;
        }
        default:
            return false;
        }
    }

    void collectGlobalNames(const ast::ExprPtr& expression,
                            std::unordered_set<std::string>& names) const {
        if (!expression) return;
        switch (expression->kind) {
        case ast::ExprKind::Global:
            names.insert(static_cast<const ast::GlobalExpr&>(*expression).name);
            break;
        case ast::ExprKind::Index: {
            const auto& value = static_cast<const ast::IndexExpr&>(*expression);
            collectGlobalNames(value.table, names); collectGlobalNames(value.key, names);
            break;
        }
        case ast::ExprKind::Call: {
            const auto& value = static_cast<const ast::CallExpr&>(*expression);
            collectGlobalNames(value.callee, names);
            for (const auto& arg : value.args) collectGlobalNames(arg, names);
            break;
        }
        case ast::ExprKind::MethodCall: {
            const auto& value = static_cast<const ast::MethodCallExpr&>(*expression);
            collectGlobalNames(value.self, names);
            for (const auto& arg : value.args) collectGlobalNames(arg, names);
            break;
        }
        case ast::ExprKind::Binary: {
            const auto& value = static_cast<const ast::BinaryExpr&>(*expression);
            collectGlobalNames(value.lhs, names); collectGlobalNames(value.rhs, names);
            break;
        }
        case ast::ExprKind::Unary:
            collectGlobalNames(static_cast<const ast::UnaryExpr&>(*expression).operand, names);
            break;
        case ast::ExprKind::Table: {
            const auto& value = static_cast<const ast::TableExpr&>(*expression);
            for (const auto& field : value.fields) {
                collectGlobalNames(field.key, names); collectGlobalNames(field.value, names);
            }
            break;
        }
        default:
            break;
        }
    }

    bool safeForIrreducibleDispatcher() const {
        if (cfg.blocks.empty() || ctx.cfa->ssa.instructions.size() != fn.instructions.size())
            return false;

        // The block emitter currently carries register expressions in bytecode
        // order. A dispatcher is safe only when every use observes exactly the
        // same last textual definition as SSA, with no path-dependent phi value.
        std::vector<std::uint32_t> lastDefinition(fn.maxStackSize, ir::kNoInstruction);
        for (std::uint32_t index = 0; index < fn.instructions.size(); ++index) {
            const auto& info = ctx.cfa->ssa.instructions[index];
            for (const auto& use : info.uses) {
                if (use.reg >= lastDefinition.size() || use.value >= ctx.cfa->ssa.values.size())
                    return false;
                const auto& value = ctx.cfa->ssa.values[use.value];
                if (value.isPhi) return false;
                if (value.isLiveIn) {
                    if (lastDefinition[use.reg] != ir::kNoInstruction) return false;
                } else if (value.definitionInstruction != lastDefinition[use.reg]) {
                    return false;
                }
            }
            for (const auto& definition : info.definitions) {
                if (definition.reg < lastDefinition.size())
                    lastDefinition[definition.reg] = index;
            }
        }

        // Do not hoist closure/function locals: their lexical capture timing is
        // observable. Also keep the fallback deliberately narrow around VM
        // loop opcodes, whose hidden register state needs dedicated structuring.
        for (const auto& instruction : fn.instructions) {
            switch (instruction.opcode) {
            case ir::Opcode::ForNPrep: case ir::Opcode::ForNLoop:
            case ir::Opcode::ForGPrep: case ir::Opcode::ForGPrepInext:
            case ir::Opcode::ForGPrepNext: case ir::Opcode::ForGLoop:
            // These opcodes can defer an observable operation into an
            // expression. A block dispatcher must not move or repeat that
            // evaluation while register values are represented by expressions.
            case ir::Opcode::Call: case ir::Opcode::NameCall:
            case ir::Opcode::GetTable: case ir::Opcode::GetTableKs:
            case ir::Opcode::GetTableN: case ir::Opcode::SetTable:
            case ir::Opcode::SetTableKs: case ir::Opcode::SetTableN:
            case ir::Opcode::Add: case ir::Opcode::Sub: case ir::Opcode::Mul:
            case ir::Opcode::Div: case ir::Opcode::Mod: case ir::Opcode::Pow:
            case ir::Opcode::IDiv: case ir::Opcode::AddK: case ir::Opcode::SubK:
            case ir::Opcode::MulK: case ir::Opcode::DivK: case ir::Opcode::ModK:
            case ir::Opcode::PowK: case ir::Opcode::IDivK:
            case ir::Opcode::SubRk: case ir::Opcode::DivRk:
            case ir::Opcode::NewClosure: case ir::Opcode::DupClosure:
                return false;
            default:
                break;
            }
        }

        std::unordered_set<std::string> declared;
        std::unordered_set<std::string> globals;
        for (const auto& block : cfg.blocks) {
            if (!block.reachable || block.id >= blockBodies.size()) continue;
            for (const auto& statement : blockBodies[block.id]) {
                if (!statement) continue;
                switch (statement->kind) {
                case ast::StmtKind::LocalAssign: {
                    const auto& assignment = static_cast<const ast::LocalAssignStmt&>(*statement);
                    for (const auto& name : assignment.names)
                        if (name.empty() || !declared.insert(name).second) return false;
                    for (const auto& value : assignment.values) {
                        if (expressionContainsFunction(value)) return false;
                        collectGlobalNames(value, globals);
                    }
                    break;
                }
                case ast::StmtKind::Assign: {
                    const auto& assignment = static_cast<const ast::AssignStmt&>(*statement);
                    for (const auto& value : assignment.values) {
                        if (expressionContainsFunction(value)) return false;
                        collectGlobalNames(value, globals);
                    }
                    for (const auto& target : assignment.targets) {
                        if (expressionContainsFunction(target)) return false;
                        collectGlobalNames(target, globals);
                    }
                    break;
                }
                case ast::StmtKind::CallStmt: {
                    const auto& call = static_cast<const ast::CallStmt&>(*statement);
                    if (expressionContainsFunction(call.call)) return false;
                    collectGlobalNames(call.call, globals);
                    break;
                }
                case ast::StmtKind::Return: {
                    const auto& returned = static_cast<const ast::ReturnStmt&>(*statement);
                    for (const auto& value : returned.values) {
                        if (expressionContainsFunction(value)) return false;
                        collectGlobalNames(value, globals);
                    }
                    break;
                }
                default:
                    // Nested lexical constructs and function declarations are
                    // intentionally left to their dedicated structurers.
                    return false;
                }
            }
        }
        for (const auto& name : declared)
            if (globals.count(name)) return false;
        return true;
    }

    ast::Block structureIrreducibleDispatcher() {
        ast::Block output;
        if (!safeForIrreducibleDispatcher()) return output;

        std::unordered_set<std::string> localNames;
        for (const auto& block : cfg.blocks) {
            if (!block.reachable || block.id >= blockBodies.size()) continue;
            for (const auto& statement : blockBodies[block.id]) {
                if (statement && statement->kind == ast::StmtKind::LocalAssign) {
                    const auto& assignment = static_cast<const ast::LocalAssignStmt&>(*statement);
                    for (const auto& name : assignment.names) localNames.insert(name);
                }
            }
        }

        if (!localNames.empty()) {
            auto declarations = std::make_shared<ast::LocalAssignStmt>();
            for (const auto& name : localNames) declarations->names.push_back(name);
            output.push_back(declarations);
        }

        const std::string stateName = ctx.naming.reserve("__insaneluau_block");
        auto initialState = std::make_shared<ast::LocalAssignStmt>();
        initialState->names.push_back(stateName);
        initialState->values.push_back(std::make_shared<ast::NumberExpr>(cfg.entryBlock));
        output.push_back(initialState);

        auto dispatcher = std::make_shared<ast::IfStmt>();
        for (const auto& block : cfg.blocks) {
            if (!block.reachable) continue;
            ast::Block caseBody;
            for (auto& statement : blockBodies[block.id]) {
                if (!statement) continue;
                if (statement->kind == ast::StmtKind::LocalAssign) {
                    auto& local = static_cast<ast::LocalAssignStmt&>(*statement);
                    if (!local.values.empty()) {
                        auto assignment = std::make_shared<ast::AssignStmt>();
                        for (const auto& name : local.names)
                            assignment->targets.push_back(std::make_shared<ast::LocalExpr>(name));
                        assignment->values = std::move(local.values);
                        caseBody.push_back(assignment);
                    }
                } else {
                    caseBody.push_back(std::move(statement));
                }
            }

            const auto* tail = lastInsn(block.id);
            const auto kind = tail ? ir::classifyBranch(*tail) : ir::BranchKind::None;
            const auto assignState = [&](std::uint32_t target) -> ast::StmtPtr {
                auto assignment = std::make_shared<ast::AssignStmt>();
                assignment->targets.push_back(std::make_shared<ast::LocalExpr>(stateName));
                assignment->values.push_back(std::make_shared<ast::NumberExpr>(target));
                return assignment;
            };

            if (kind == ir::BranchKind::Return) {
                // The ReturnStmt in the block body terminates this path.
            } else if (kind == ir::BranchKind::Conditional) {
                Branch branch;
                if (!decodeBranch(block.id, branch) ||
                    branch.thenBlock == kNoBlock || branch.elseBlock == kNoBlock)
                    return {};
                auto transition = std::make_shared<ast::IfStmt>();
                transition->branches.emplace_back(
                    simplifyExpression(branch.condition),
                    ast::Block{assignState(branch.thenBlock)});
                transition->hasElse = true;
                transition->elseBody.push_back(assignState(branch.elseBlock));
                caseBody.push_back(transition);
            } else if (kind == ir::BranchKind::FastCall) {
                // Execute the source-level fallback path. The alternate edge is
                // only an interpreter optimization and must not be emitted.
                if (block.successors.empty()) return {};
                caseBody.push_back(assignState(block.successors.front()));
            } else if (kind == ir::BranchKind::Unconditional) {
                const auto targetPc = ir::getJumpTarget(*tail);
                if (targetPc < 0 || targetPc >= static_cast<std::int64_t>(cfg.codeWordCount))
                    caseBody.push_back(std::make_shared<ast::BreakStmt>());
                else {
                    const auto target = cfg.blockOfWord[static_cast<std::size_t>(targetPc)];
                    if (target == kNoBlock) return {};
                    caseBody.push_back(assignState(target));
                }
            } else if (block.successors.size() == 1) {
                caseBody.push_back(assignState(block.successors.front()));
            } else if (block.successors.empty()) {
                caseBody.push_back(std::make_shared<ast::BreakStmt>());
            } else {
                return {};
            }

            auto test = std::make_shared<ast::BinaryExpr>(ast::BinOp::Eq,
                std::make_shared<ast::LocalExpr>(stateName),
                std::make_shared<ast::NumberExpr>(block.id));
            dispatcher->branches.emplace_back(std::move(test), std::move(caseBody));
        }
        dispatcher->hasElse = true;
        dispatcher->elseBody.push_back(std::make_shared<ast::BreakStmt>());

        auto loop = std::make_shared<ast::WhileStmt>();
        loop->condition = std::make_shared<ast::BoolExpr>(true);
        loop->body.push_back(dispatcher);
        output.push_back(loop);

        if (ctx.diagnostics)
            ctx.diagnostics->warning("IL4007",
                "Irreducible control flow was reconstructed with a guarded block dispatcher; review variable lifetimes and output semantics");
        return output;
    }

    // ---------------------------------------------------------------------
    // Region walker
    // ---------------------------------------------------------------------
    ast::Block structureRegion(std::uint32_t start, std::uint32_t stop) {
        ast::Block out;
        std::uint32_t cur = start;
        std::unordered_set<std::uint32_t> visited;

        while (cur != stop && cur != kNoBlock && cur < cfg.blocks.size()) {
            if (!visited.insert(cur).second) break;

            const ir::Instruction* blockLast = lastInsn(cur);
            if (blockLast &&
                (blockLast->opcode == ir::Opcode::ForNPrep ||
                 blockLast->opcode == ir::Opcode::ForGPrep ||
                 blockLast->opcode == ir::Opcode::ForGPrepInext ||
                 blockLast->opcode == ir::Opcode::ForGPrepNext)) {
                // FOR*PREP is a conditional jump to the loop exit. Its
                // fallthrough edge enters the first iteration. Preserve any
                // source statements in the preheader, then continue at that
                // fallthrough block so the natural loop can be structured.
                emitStraightLine(cur, out);
                const auto fallthrough =
                    static_cast<std::int64_t>(blockLast->pc) + blockLast->size;
                cur = (fallthrough >= 0 &&
                       fallthrough < static_cast<std::int64_t>(cfg.codeWordCount))
                    ? cfg.blockOfWord[static_cast<std::size_t>(fallthrough)]
                    : kNoBlock;
                continue;
            }

            const ir::NaturalLoop* activeLoop = loopForHeader(cur);
            if (!activeLoop)
                activeLoop = loopForTail(cur);
            if (activeLoop) {
                auto body = structureLoop(*activeLoop);
                for (auto& s : body) out.push_back(s);
                // Advance past the loop. The exit is the loop's single exit
                // block (the common case in luau-compile output).
                if (!activeLoop->exits.empty()) cur = activeLoop->exits.front();
                else break;
                continue;
            }

            if (isConditional(cur)) {
                const auto join = dom.postIdom.empty() ? kNoBlock : dom.postIdom[cur];
                if (join != kNoBlock && join != cur) {
                    auto nested = structureIf(cur, join, visited);
                    for (auto& s : nested) out.push_back(s);
                    cur = join;
                } else {
                    emitStraightLine(cur, out);
                    cur = cfg.blocks[cur].successors.empty()
                              ? kNoBlock : cfg.blocks[cur].successors[0];
                }
                continue;
            }

            // Ordinary blocks belong to the surrounding function scope.
            // Wrapping each one in "do ... end" hides reconstructed locals.
            emitStraightLine(cur, out);

            if (isReturn(cur)) break;

            const auto& succ = cfg.blocks[cur].successors;
            cur = succ.empty() ? kNoBlock : succ[0];
        }

        return out;
    }
};


std::string captureStringConstant(const bytecode::Chunk& chunk,
                                  const bytecode::Prototype& proto,
                                  std::uint32_t constantIndex) {
    if (constantIndex >= proto.constants.size()) return {};
    const auto& constant = proto.constants[constantIndex];
    if (constant.tag != bytecode::ConstantTag::String ||
        constant.stringIndex >= chunk.strings.size()) return {};
    return chunk.strings[constant.stringIndex];
}

std::string activeDebugLocalName(const bytecode::Prototype& proto,
                                 const bytecode::Chunk& chunk,
                                 std::uint32_t reg, std::uint32_t pc) {
    const bytecode::LocalVar* best = nullptr;
    for (const auto& local : proto.debug.locals) {
        if (local.reg != reg || local.nameIndex >= chunk.strings.size() ||
            local.startpc > pc || pc >= local.endpc) continue;
        if (!best || local.endpc - local.startpc < best->endpc - best->startpc)
            best = &local;
    }
    return best ? chunk.strings[best->nameIndex] : std::string{};
}

std::string inferCapturedRegisterName(const ir::Function& function,
                                      const bytecode::Prototype& proto,
                                      const bytecode::Chunk& chunk,
                                      std::uint32_t reg,
                                      std::uint32_t beforePc,
                                      const std::vector<std::string>* upvalueHints = nullptr,
                                      unsigned depth = 0) {
    if (depth > 8) return {};
    const auto debugName = activeDebugLocalName(proto, chunk, reg, beforePc);
    if (!debugName.empty() && naming::isValidIdentifier(debugName))
        return debugName;

    // Search the reaching definition before the closure creation. This is a
    // deliberately conservative, local def-use heuristic; it never guesses
    // from a later write or from an unrelated capture site.
    for (auto it = function.instructions.rbegin();
         it != function.instructions.rend(); ++it) {
        const auto& insn = *it;
        if (insn.pc >= beforePc) continue;
        // A branch between a definition and the closure can make the apparent
        // last textual write non-reaching. Without a full reaching-definitions
        // solution, abandon the name hint instead of guessing across paths.
        if (ir::classifyBranch(insn) != ir::BranchKind::None) return {};
        if (insn.a != reg) continue;
        if (insn.opcode == ir::Opcode::GetGlobal) {
            const auto name = captureStringConstant(chunk, proto, insn.aux);
            if (!name.empty()) return name.substr(name.find_last_of('.') == std::string::npos
                ? 0 : name.find_last_of('.') + 1);
        }
        if (insn.opcode == ir::Opcode::GetTableKs) {
            const auto name = captureStringConstant(chunk, proto, insn.aux);
            if (!name.empty()) return name;
        }
        if (insn.opcode == ir::Opcode::GetImport && insn.d >= 0 &&
            static_cast<std::size_t>(insn.d) < proto.constants.size()) {
            const auto& import = proto.constants[static_cast<std::size_t>(insn.d)];
            if (import.tag == bytecode::ConstantTag::Import) {
                const std::uint32_t count = import.importId >> 30;
                std::string path;
                bool valid = count >= 1 && count <= 3;
                for (std::uint32_t part = 0; valid && part < count; ++part) {
                    const auto index = (import.importId >> (20 - 10 * part)) & 1023u;
                    const auto component = captureStringConstant(chunk, proto, index);
                    if (component.empty()) { valid = false; break; }
                    if (!path.empty()) path.push_back('.');
                    path += component;
                }
                if (valid && !path.empty()) {
                    const auto dot = path.find_last_of('.');
                    return dot == std::string::npos ? path : path.substr(dot + 1);
                }
            }
        }
        if (insn.opcode == ir::Opcode::Move)
            return inferCapturedRegisterName(function, proto, chunk, insn.b,
                                             insn.pc, upvalueHints, depth + 1);
        if (insn.opcode == ir::Opcode::GetUpval) {
            if (insn.b < proto.debug.upvalues.size()) {
                const auto nameIndex = proto.debug.upvalues[insn.b].nameIndex;
                if (nameIndex < chunk.strings.size()) return chunk.strings[nameIndex];
            }
            if (upvalueHints && insn.b < upvalueHints->size())
                return (*upvalueHints)[insn.b];
            return {};
        }
        // Stop at the first recognized register definition, even if it does
        // not yield a useful name. Looking through it would cross a lifetime.
        switch (insn.opcode) {
        case ir::Opcode::LoadNil: case ir::Opcode::LoadB: case ir::Opcode::LoadN:
        case ir::Opcode::LoadK: case ir::Opcode::LoadKx: case ir::Opcode::GetImport:
        case ir::Opcode::GetTable: case ir::Opcode::GetTableN: case ir::Opcode::NameCall:
        case ir::Opcode::NewClosure: case ir::Opcode::DupClosure: case ir::Opcode::NewTable:
        case ir::Opcode::DupTable: case ir::Opcode::Call: case ir::Opcode::GetVarArgs:
        case ir::Opcode::Add: case ir::Opcode::Sub: case ir::Opcode::Mul:
        case ir::Opcode::Div: case ir::Opcode::Mod: case ir::Opcode::Pow:
        case ir::Opcode::AddK: case ir::Opcode::SubK: case ir::Opcode::MulK:
        case ir::Opcode::DivK: case ir::Opcode::ModK: case ir::Opcode::PowK:
        case ir::Opcode::And: case ir::Opcode::Or: case ir::Opcode::Concat:
        case ir::Opcode::Not: case ir::Opcode::Minus: case ir::Opcode::Length:
        case ir::Opcode::SubRk: case ir::Opcode::DivRk: case ir::Opcode::IDiv:
        case ir::Opcode::IDivK:
            return {};
        default:
            break;
        }
    }
    return {};
}


std::uint32_t ssaValueForRegister(const ir::SsaInstructionInfo& info,
                                  std::uint32_t reg) {
    for (const auto& use : info.uses)
        if (use.reg == reg) return use.value;
    return ir::kNoSsaValue;
}

std::string inferSsaStringConstant(
    const ir::Function& function, const bytecode::Prototype& proto,
    const bytecode::Chunk& chunk, const ir::SsaAnalysis& ssa,
    std::uint32_t valueId, unsigned depth = 0) {
    if (depth > 12 || valueId >= ssa.values.size()) return {};
    const auto& value = ssa.values[valueId];
    if (value.isPhi) {
        std::string consensus;
        for (const auto& incoming : value.incoming) {
            const auto candidate = inferSsaStringConstant(
                function, proto, chunk, ssa, incoming.value, depth + 1);
            if (candidate.empty()) return {};
            if (consensus.empty()) consensus = candidate;
            else if (consensus != candidate) return {};
        }
        return consensus;
    }
    if (value.isLiveIn || value.definitionInstruction >= function.instructions.size())
        return {};
    const auto& definition = function.instructions[value.definitionInstruction];
    std::uint32_t constantIndex = ir::kNoSsaValue;
    if (definition.opcode == ir::Opcode::LoadK && definition.d >= 0)
        constantIndex = static_cast<std::uint32_t>(definition.d);
    else if (definition.opcode == ir::Opcode::LoadKx)
        constantIndex = definition.aux;
    else if (definition.opcode == ir::Opcode::Move &&
             value.definitionInstruction < ssa.instructions.size()) {
        const auto source = ssaValueForRegister(
            ssa.instructions[value.definitionInstruction], definition.b);
        return inferSsaStringConstant(function, proto, chunk, ssa, source, depth + 1);
    }
    if (constantIndex >= proto.constants.size()) return {};
    return captureStringConstant(chunk, proto, constantIndex);
}

std::string inferSsaValueName(
    const ir::Function& function, const bytecode::Prototype& proto,
    const bytecode::Chunk& chunk, const ir::SsaAnalysis& ssa,
    std::uint32_t valueId, const std::vector<std::string>* upvalueHints,
    unsigned depth = 0) {
    if (depth > 12 || valueId >= ssa.values.size()) return {};
    const auto& value = ssa.values[valueId];
    if (value.isPhi) {
        std::string consensus;
        for (const auto& incoming : value.incoming) {
            const auto candidate = inferSsaValueName(function, proto, chunk, ssa,
                incoming.value, upvalueHints, depth + 1);
            if (candidate.empty()) return {};
            if (consensus.empty()) consensus = candidate;
            else if (consensus != candidate) return {};
        }
        return consensus;
    }
    if (value.isLiveIn || value.definitionInstruction >= function.instructions.size())
        return {};

    const auto instructionIndex = value.definitionInstruction;
    const auto& definition = function.instructions[instructionIndex];
    const auto debugName = activeDebugLocalName(proto, chunk, value.reg, definition.pc);
    if (!debugName.empty() && naming::isValidIdentifier(debugName)) return debugName;

    if (definition.opcode == ir::Opcode::GetGlobal) {
        const auto raw = captureStringConstant(chunk, proto, definition.aux);
        if (!raw.empty()) {
            const auto dot = raw.find_last_of('.');
            return raw.substr(dot == std::string::npos ? 0 : dot + 1);
        }
    }
    if (definition.opcode == ir::Opcode::GetTableKs) {
        const auto raw = captureStringConstant(chunk, proto, definition.aux);
        if (!raw.empty()) return raw;
    }
    if (definition.opcode == ir::Opcode::GetTable &&
        instructionIndex < ssa.instructions.size()) {
        const auto keyValue = ssaValueForRegister(ssa.instructions[instructionIndex],
                                                  definition.c);
        const auto key = inferSsaStringConstant(function, proto, chunk, ssa, keyValue);
        if (!key.empty()) return key;
    }
    if (definition.opcode == ir::Opcode::GetImport && definition.d >= 0 &&
        static_cast<std::size_t>(definition.d) < proto.constants.size()) {
        const auto& import = proto.constants[static_cast<std::size_t>(definition.d)];
        if (import.tag == bytecode::ConstantTag::Import) {
            const std::uint32_t count = import.importId >> 30;
            std::string path;
            bool valid = count >= 1 && count <= 3;
            for (std::uint32_t part = 0; valid && part < count; ++part) {
                const auto index = (import.importId >> (20 - 10 * part)) & 1023u;
                const auto component = captureStringConstant(chunk, proto, index);
                if (component.empty()) { valid = false; break; }
                if (!path.empty()) path.push_back('.');
                path += component;
            }
            if (valid && !path.empty()) {
                const auto dot = path.find_last_of('.');
                return dot == std::string::npos ? path : path.substr(dot + 1);
            }
        }
    }
    if (definition.opcode == ir::Opcode::GetUpval) {
        if (definition.b < proto.debug.upvalues.size()) {
            const auto nameIndex = proto.debug.upvalues[definition.b].nameIndex;
            if (nameIndex < chunk.strings.size()) return chunk.strings[nameIndex];
        }
        if (upvalueHints && definition.b < upvalueHints->size())
            return (*upvalueHints)[definition.b];
    }
    if (definition.opcode == ir::Opcode::Move && instructionIndex < ssa.instructions.size()) {
        const auto source = ssaValueForRegister(ssa.instructions[instructionIndex], definition.b);
        return inferSsaValueName(function, proto, chunk, ssa, source,
                                 upvalueHints, depth + 1);
    }
    return {};
}

std::vector<std::vector<std::string>> inferClosureUpvalueNames(
    const ir::Module& module, const bytecode::Chunk& chunk,
    const ir::ModuleAnalysis& analysis) {
    std::vector<std::vector<std::string>> hints(chunk.prototypes.size());
    std::vector<std::vector<std::uint8_t>> conflicts(chunk.prototypes.size());
    for (std::size_t i = 0; i < chunk.prototypes.size(); ++i) {
        const auto count = chunk.prototypes[i]->numUpvalues;
        hints[i].resize(count);
        conflicts[i].assign(count, 0);
    }

    // Repeat until stable so names can flow through nested closure chains:
    // child captures parent upvalue, which itself was inferred from a grandparent.
    const std::size_t maxPasses = std::max<std::size_t>(1, module.functions.size());
    for (std::size_t pass = 0; pass < maxPasses; ++pass) {
        bool changed = false;
        for (std::size_t parentIndex = 0;
             parentIndex < module.functions.size() && parentIndex < chunk.prototypes.size();
             ++parentIndex) {
            const auto& parentFunction = module.functions[parentIndex];
            const auto& parentProto = *chunk.prototypes[parentIndex];
            for (std::size_t i = 0; i < parentFunction.instructions.size(); ++i) {
                const auto& closure = parentFunction.instructions[i];
                if (closure.opcode != ir::Opcode::NewClosure || closure.d < 0)
                    continue;
                const auto childOrdinal = static_cast<std::uint32_t>(closure.d);
                if (childOrdinal >= parentProto.childIndices.size()) continue;
                const auto childIndex = parentProto.childIndices[childOrdinal];
                if (childIndex >= chunk.prototypes.size()) continue;
                const auto captureCount = chunk.prototypes[childIndex]->numUpvalues;
                for (std::uint32_t upvalue = 0; upvalue < captureCount; ++upvalue) {
                    const auto captureIndex = i + 1 + upvalue;
                    if (captureIndex >= parentFunction.instructions.size()) break;
                    const auto& capture = parentFunction.instructions[captureIndex];
                    if (capture.opcode != ir::Opcode::Capture) break;
                    if (conflicts[childIndex][upvalue]) continue;

                    std::string candidate;
                    if (capture.a == 2) { // LCT_UPVAL
                        if (capture.b < parentProto.debug.upvalues.size()) {
                            const auto nameIndex = parentProto.debug.upvalues[capture.b].nameIndex;
                            if (nameIndex < chunk.strings.size())
                                candidate = chunk.strings[nameIndex];
                        }
                        if (candidate.empty() && parentIndex < hints.size() &&
                            capture.b < hints[parentIndex].size())
                            candidate = hints[parentIndex][capture.b];
                    } else if (capture.a == 0 || capture.a == 1) { // VAL / REF
                        if (parentIndex < analysis.functions.size() &&
                            captureIndex < analysis.functions[parentIndex].ssa.instructions.size()) {
                            const auto valueId = ssaValueForRegister(
                                analysis.functions[parentIndex].ssa.instructions[captureIndex],
                                capture.b);
                            candidate = inferSsaValueName(
                                parentFunction, parentProto, chunk,
                                analysis.functions[parentIndex].ssa, valueId,
                                parentIndex < hints.size() ? &hints[parentIndex] : nullptr);
                        }
                        if (candidate.empty()) {
                            candidate = inferCapturedRegisterName(
                                parentFunction, parentProto, chunk, capture.b, closure.pc,
                                parentIndex < hints.size() ? &hints[parentIndex] : nullptr);
                        }
                    }
                    if (candidate.empty() ||
                        !naming::isValidIdentifier(naming::sanitizeIdentifier(candidate)))
                        continue;

                    auto& slot = hints[childIndex][upvalue];
                    if (slot.empty()) {
                        slot = candidate;
                        changed = true;
                    } else if (slot != candidate) {
                        conflicts[childIndex][upvalue] = 1;
                        slot.clear();
                        changed = true;
                    }
                }
            }
        }
        if (!changed) break;
    }

    for (std::size_t proto = 0; proto < hints.size(); ++proto)
        for (std::size_t upvalue = 0; upvalue < hints[proto].size(); ++upvalue)
            if (conflicts[proto][upvalue]) hints[proto][upvalue].clear();
    return hints;
}

} // namespace

bool reconstructModule(const ir::Module& module,
                       const ir::ModuleAnalysis& analysis,
                       const bytecode::Chunk& chunk,
                       const Options& options,
                       Diagnostics& diagnostics,
                       ast::Block& outMain,
                       std::vector<std::shared_ptr<ast::FunctionExpr>>& outFunctions) {
    if (module.functions.size() != analysis.functions.size()) {
        diagnostics.error("IL5001", "IR module / analysis size mismatch");
        return false;
    }
    if (chunk.prototypes.size() != module.functions.size()) {
        diagnostics.error("IL5002", "Chunk / IR prototype count mismatch");
        return false;
    }

    const auto closureUpvalueHints = inferClosureUpvalueNames(module, chunk, analysis);

    outFunctions.clear();
    outFunctions.resize(module.functions.size());

    // Allocate every function expression before reconstructing any body.
    // A prototype may reference a child whose index is not greater than its
    // own, so construction order must not determine closure availability.
    for (auto& function : outFunctions)
        function = std::make_shared<ast::FunctionExpr>();

    for (std::size_t idx = module.functions.size(); idx-- > 0;) {
        const auto& fn  = module.functions[idx];
        const auto& cfa = analysis.functions[idx];
        const auto& proto = *chunk.prototypes[idx];

        auto fnExpr = outFunctions[idx];
        fnExpr->vararg = (fn.isVararg != 0);

        FunctionContext ctx;
        ctx.irFn      = &fn;
        ctx.cfa       = &cfa;
        ctx.proto     = &proto;
        ctx.chunk     = &chunk;
        ctx.options   = &options;
        ctx.diagnostics = &diagnostics;
        ctx.fnIndex   = static_cast<std::uint32_t>(idx);
        ctx.moduleFunctions = &outFunctions;

        if (options.preserveDebugNames)
            ctx.naming.loadDebugNames(proto, chunk);
        if (idx < closureUpvalueHints.size()) {
            for (std::size_t upvalue = 0; upvalue < closureUpvalueHints[idx].size(); ++upvalue) {
                if (!closureUpvalueHints[idx][upvalue].empty())
                    ctx.naming.suggestForUpvalue(
                        static_cast<std::uint32_t>(upvalue), closureUpvalueHints[idx][upvalue]);
            }
        }
        ctx.functionName = inferFunctionName(proto, chunk);
        fnExpr->debugName = ctx.functionName;

        // Give VM loop-variable registers meaningful names before block bodies
        // capture register expressions. This keeps body references aligned
        // with the variable names used in the reconstructed for statement.
        for (const auto& loop : cfa.loops) {
            const ir::Instruction* loopInstruction = nullptr;
            const auto findLast = [&](std::uint32_t blockId) -> const ir::Instruction* {
                if (blockId >= cfa.cfg.blocks.size()) return nullptr;
                const auto& block = cfa.cfg.blocks[blockId];
                if (block.instructionIndices.empty()) return nullptr;
                return &fn.instructions[block.instructionIndices.back()];
            };
            loopInstruction = findLast(loop.header);
            if (!loopInstruction ||
                (loopInstruction->opcode != ir::Opcode::ForNLoop &&
                 loopInstruction->opcode != ir::Opcode::ForGLoop)) {
                loopInstruction = nullptr;
                for (const auto latch : loop.latches) {
                    const auto* candidate = findLast(latch);
                    if (candidate &&
                        (candidate->opcode == ir::Opcode::ForNLoop ||
                         candidate->opcode == ir::Opcode::ForGLoop)) {
                        loopInstruction = candidate;
                        break;
                    }
                }
            }
            if (!loopInstruction) continue;

            const std::uint32_t base = loopInstruction->a;
            if (loopInstruction->opcode == ir::Opcode::ForNLoop) {
                const auto variableReg =
                    numericForVariableRegister(fn, cfa.cfg, loop, base);
                if (ctx.naming.registerName(variableReg).empty()) {
                    const auto loopName = ctx.naming.suggestForLoopIndex();
                    ctx.naming.suggestForRegister(variableReg, loopName);
                }
            } else {
                std::uint32_t variableCount = loopInstruction->aux & 0xffu;
                if (variableCount == 0) variableCount = 1;
                for (std::uint32_t variable = 0; variable < variableCount; ++variable) {
                    const std::uint32_t reg = base + 3 + variable;
                    if (!ctx.naming.registerName(reg).empty()) continue;
                    const std::string name = variable == 0 ? "key" :
                        (variable == 1 ? "value" : "value" + std::to_string(variable));
                    ctx.naming.suggestForRegister(reg, name);
                }
            }
        }

        // Parameters get debug names first, then neutral fallbacks.
        fnExpr->params.resize(fn.numParams);
        for (std::size_t p = 0; p < fnExpr->params.size(); ++p)
            fnExpr->params[p] = ctx.naming.suggestForParameter(
                static_cast<std::uint32_t>(p));

        for (auto childIdx : fn.childFunctionIndices) {
            if (childIdx < outFunctions.size())
                ctx.childFunctions.push_back(outFunctions[childIdx]);
        }

        // Straight-line IR -> expressions and simple statements.
        ast::Block straight = buildFunctionStraightLine(ctx);

        // Structured control flow is optional; straight-line mode is useful
        // for inspecting the decoded instruction stream without CFG regions.
        ast::Block structured;
        if (options.reconstructControlFlow && !cfa.cfg.blocks.empty()) {
            Structurer structurer(ctx);
            if (cfa.cfg.reducible) {
                structured = structurer.structureRegion(cfa.cfg.entryBlock, kNoBlock);
            } else {
                structured = structurer.structureIrreducibleDispatcher();
            }
        }
        // If the guarded irreducible dispatcher cannot prove the register and
        // lexical assumptions it needs, retain the existing conservative
        // straight-line fallback and its IL4006 warning.
        if (structured.empty()) structured = straight;

        fnExpr->body = std::move(structured);
    }

    if (module.mainFunctionIndex < outFunctions.size())
        outMain = outFunctions[module.mainFunctionIndex]->body;
    else
        outMain = outFunctions.empty() ? ast::Block{} : outFunctions[0]->body;

    return !diagnostics.hasErrors();
}

} // namespace reconstruction
} // namespace insaneluau
