#include "InsaneLuau/Reconstruction.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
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
        ast::Block body;
        auto stmt = std::make_shared<ast::WhileStmt>();
        Branch branch;
        const bool hasCondition = decodeBranch(loop.header, branch);

        if (hasCondition) {
            const auto contains = [&](std::uint32_t id) {
                return std::find(loop.blocks.begin(), loop.blocks.end(), id) != loop.blocks.end();
            };
            const bool thenInside = contains(branch.thenBlock);
            const bool elseInside = contains(branch.elseBlock);
            if (thenInside && !elseInside) {
                stmt->condition = branch.condition;
            } else if (elseInside && !thenInside) {
                stmt->condition = negate(branch.condition);
            } else {
                // If the branch shape is ambiguous, retain an explicit true
                // loop rather than inventing a potentially inverted condition.
                stmt->condition = std::make_shared<ast::BoolExpr>(true);
            }
        } else {
            // Loops whose test is in an external preheader or whose bytecode
            // is unconditional are represented as `while true`.
            stmt->condition = std::make_shared<ast::BoolExpr>(true);
        }

        for (auto blockId : loop.blocks) {
            if (hasCondition && blockId == loop.header) continue;
            if (std::find(loop.latches.begin(), loop.latches.end(), blockId) != loop.latches.end())
                continue;
            ast::Block part;
            emitStraightLine(blockId, part);
            for (const auto& statement : part) stmt->body.push_back(statement);
        }

        body.push_back(stmt);
        return body;
    }

    ast::Block structureRepeat(const ir::NaturalLoop& loop, std::uint32_t latch) {
        ast::Block body;
        Branch br;
        if (!decodeBranch(latch, br)) return body;

        auto stmt = std::make_shared<ast::RepeatStmt>();
        // For repeat/until, the latch jumps to the header when true; the
        // loop repeats while the condition is false, so `until condition`
        // means "stop when true".
        stmt->condition = br.invert ? br.condition : negate(br.condition);

        for (auto b : loop.blocks) {
            if (b == latch) continue;
            ast::Block part;
            emitStraightLine(b, part);
            for (auto& s : part) stmt->body.push_back(s);
        }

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
        const auto* variableCopy =
            numericForVariableCopy(fn, cfg, loop, base);
        const auto entryBlock = numericForEntryBlock(cfg, loop);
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

        for (const auto blockId : loop.blocks) {
            if (variableCopy && blockId == entryBlock) {
                // This MOVE is compiler scaffolding, not a source assignment:
                // the for statement already binds the source variable.
                if (!consumed.insert(blockId).second)
                    continue;
                if (blockId < blockBodies.size()) {
                    const auto& statements = blockBodies[blockId];
                    for (std::size_t index = 1; index < statements.size(); ++index)
                        statement->body.push_back(statements[index]);
                }
                continue;
            }

            ast::Block part;
            emitStraightLine(blockId, part);
            for (const auto& item : part) statement->body.push_back(item);
        }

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

        for (const auto blockId : loop.blocks) {
            ast::Block part;
            emitStraightLine(blockId, part);
            for (const auto& item : part) statement->body.push_back(item);
        }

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
        ast::ExprPtr cond = br.invert ? negate(br.condition) : br.condition;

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
                    auto doStmt = std::make_shared<ast::DoStmt>();
                    emitStraightLine(cur, doStmt->body);
                    b.push_back(doStmt);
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
        if (options.reconstructControlFlow && cfa.cfg.reducible && !cfa.cfg.blocks.empty()) {
            Structurer structurer(ctx);
            structured = structurer.structureRegion(cfa.cfg.entryBlock, kNoBlock);
        }
        // If structuring produced nothing usable, fall back to straight-line.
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
