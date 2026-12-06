#include "InsaneLuau/Analysis.hpp"
#include "InsaneLuau/Decompiler.hpp"
#include "InsaneLuau/IR.hpp"

#include <cstdint>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int failures = 0;

#define IL_CHECK(cond)                                                         \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::cerr << "CHECK FAILED at " << __FILE__ << ':' << __LINE__     \
                      << " : " #cond "\n";                                     \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

using insaneluau::ir::Instruction;
using insaneluau::ir::Opcode;

Instruction I(Opcode op, std::uint32_t pc, std::uint32_t size,
              int a = 0, int b = 0, int c = 0, int d = 0, int e = 0) {
    Instruction i;
    i.opcode = op;
    i.pc = pc;
    i.size = static_cast<std::uint8_t>(size);
    i.a = static_cast<std::uint8_t>(a);
    i.b = static_cast<std::uint8_t>(b);
    i.c = static_cast<std::uint8_t>(c);
    i.d = d;
    i.e = e;
    return i;
}

insaneluau::ir::Function makeFunction(std::vector<Instruction> insns) {
    insaneluau::ir::Function f;
    f.id = 0;
    f.instructions = std::move(insns);
    return f;
}

// ---------------------------------------------------------------------------
// Hand-crafted tests
// ---------------------------------------------------------------------------

void testDiamond() {
    // pc0: JUMPIF D=2  -> pc3
    // pc1: MOVE        (then)
    // pc2: JUMP  D=1   -> pc4
    // pc3: MOVE        (else)
    // pc4: RETURN
    auto fn = makeFunction({
        I(Opcode::JumpIf, 0, 1, 0, 0, 0, 2),
        I(Opcode::Move,   1, 1),
        I(Opcode::Jump,   2, 1, 0, 0, 0, 1),
        I(Opcode::Move,   3, 1),
        I(Opcode::Return, 4, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    // Leaders: 0, 1, 3, 4 -> four blocks.
    IL_CHECK(cfa.cfg.blocks.size() == 4);
    IL_CHECK(cfa.cfg.entryBlock == 0);
    IL_CHECK(cfa.cfg.blocks[0].successors.size() == 2);
    IL_CHECK(cfa.loops.empty());
    IL_CHECK(cfa.cfg.reducible);

    // idom: every non-entry block is immediately dominated by the entry.
    IL_CHECK(cfa.dominators.idom.size() == 4);
    IL_CHECK(cfa.dominators.idom[0] == 0);
    IL_CHECK(cfa.dominators.idom[1] == 0);
    IL_CHECK(cfa.dominators.idom[2] == 0);
    IL_CHECK(cfa.dominators.idom[3] == 0);
}

void testSimpleLoop() {
    // pc0: JUMPIFNOT D=2 -> pc3
    // pc1: MOVE              (body)
    // pc2: JUMPBACK D=-2 -> pc1
    // pc3: RETURN
    auto fn = makeFunction({
        I(Opcode::JumpIfNot, 0, 1, 0, 0, 0, 2),
        I(Opcode::Move,      1, 1),
        I(Opcode::JumpBack,  2, 1, 0, 0, 0, -2),
        I(Opcode::Return,    3, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    IL_CHECK(cfa.cfg.reducible);
    IL_CHECK(cfa.loops.size() == 1);
    const auto& loop = cfa.loops[0];
    // Header is the block containing pc1 (body), latch is pc2.
    const auto* header = cfa.cfg.blockAtWord(1);
    const auto* latch  = cfa.cfg.blockAtWord(2);
    IL_CHECK(header != nullptr && latch != nullptr);
    IL_CHECK(loop.header == header->id);
    IL_CHECK(loop.latches.size() == 1 && loop.latches[0] == latch->id);
    IL_CHECK(loop.blocks.size() == 1);
    IL_CHECK(loop.parent == insaneluau::ir::kNoLoop);
    IL_CHECK(loop.depth == 0);
}

void testNestedLoop() {
    // pc0: JUMPIFNOT D=5 -> pc6 (outer exit)
    // pc1: MOVE                (outer header = inner header)
    // pc2: JUMPIFNOT D=2 -> pc5 (inner exit -> outer latch)
    // pc3: MOVE                (inner body)
    // pc4: JUMPBACK D=-3 -> pc2 (inner back edge)
    // pc5: JUMPBACK D=-5 -> pc1 (outer back edge)
    // pc6: RETURN
    auto fn = makeFunction({
        I(Opcode::JumpIfNot, 0, 1, 0, 0, 0, 5),
        I(Opcode::Move,      1, 1),
        I(Opcode::JumpIfNot, 2, 1, 0, 0, 0, 2),
        I(Opcode::Move,      3, 1),
        I(Opcode::JumpBack,  4, 1, 0, 0, 0, -3),
        I(Opcode::JumpBack,  5, 1, 0, 0, 0, -5),
        I(Opcode::Return,    6, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    IL_CHECK(cfa.cfg.reducible);
    IL_CHECK(cfa.loops.size() == 2);

    // Identify outer (larger) and inner (smaller) loops.
    const auto& a = cfa.loops[0];
    const auto& b = cfa.loops[1];
    const auto& outer = (a.blocks.size() >= b.blocks.size()) ? a : b;
    const auto& inner = (a.blocks.size() >= b.blocks.size()) ? b : a;

    IL_CHECK(outer.depth == 0);
    IL_CHECK(inner.depth == 1);
    IL_CHECK(inner.parent != insaneluau::ir::kNoLoop);
    IL_CHECK(inner.blocks.size() < outer.blocks.size());

    // Inner loop header must be inside the outer loop.
    IL_CHECK(std::find(outer.blocks.begin(), outer.blocks.end(), inner.header) !=
             outer.blocks.end());
}

void testNumericForPrepHasBodyAndExitEdges() {
    auto fn = makeFunction({
        I(Opcode::ForNPrep, 0, 1, 0, 0, 0, 2), // exit -> pc3, body falls through to pc1
        I(Opcode::Move,     1, 1),
        I(Opcode::ForNLoop, 2, 1, 0, 0, 0, -2), // repeat body at pc1
        I(Opcode::Return,   3, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    const auto* prep = cfa.cfg.blockAtWord(0);
    const auto* body = cfa.cfg.blockAtWord(1);
    const auto* exit = cfa.cfg.blockAtWord(3);
    IL_CHECK(prep != nullptr && body != nullptr && exit != nullptr);
    IL_CHECK(prep->successors.size() == 2);
    IL_CHECK(std::find(prep->successors.begin(), prep->successors.end(), body->id) !=
             prep->successors.end());
    IL_CHECK(std::find(prep->successors.begin(), prep->successors.end(), exit->id) !=
             prep->successors.end());
    IL_CHECK(cfa.cfg.reducible);
    IL_CHECK(cfa.loops.size() == 1);
    IL_CHECK(cfa.loops[0].header == body->id);
}

void testGenericForPrepVariantsHaveBodyAndExitEdges() {
    for (const auto prepOpcode : {Opcode::ForGPrep, Opcode::ForGPrepInext,
                                  Opcode::ForGPrepNext}) {
        auto fn = makeFunction({
            I(prepOpcode, 0, 1, 0, 0, 0, 1), // VM target is the FORGLOOP tail at pc2
            I(Opcode::Move, 1, 1),
            I(Opcode::ForGLoop, 2, 2, 0, 0, 0, -2),
            I(Opcode::Return, 4, 1),
        });

        insaneluau::Diagnostics diag;
        insaneluau::ir::ControlFlowAnalysis cfa;
        IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));
        const auto* prep = cfa.cfg.blockAtWord(0);
        const auto* body = cfa.cfg.blockAtWord(1);
        const auto* exit = cfa.cfg.blockAtWord(4);
        IL_CHECK(prep != nullptr && body != nullptr && exit != nullptr);
        IL_CHECK(prep->successors.size() == 1);
        IL_CHECK(prep->successors[0] == body->id);
        IL_CHECK(cfa.cfg.reducible);
        IL_CHECK(cfa.loops.size() == 1);
        IL_CHECK(cfa.loops[0].header == body->id);
    }
}

void testIrreducible() {
    // pc0: JUMPIF D=2 -> pc3 (B2)
    // pc1: MOVE            (B1)
    // pc2: JUMP  D=1 -> pc4 (B3)
    // pc3: MOVE            (B2)
    // pc4: JUMPBACK D=-4 -> pc1 (B1)  -- back edge that is NOT a dominator edge
    auto fn = makeFunction({
        I(Opcode::JumpIf,   0, 1, 0, 0, 0, 2),
        I(Opcode::Move,     1, 1),
        I(Opcode::Jump,     2, 1, 0, 0, 0, 1),
        I(Opcode::Move,     3, 1),
        I(Opcode::JumpBack, 4, 1, 0, 0, 0, -4),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    IL_CHECK(!cfa.cfg.reducible);
    // No natural loop exists because B1 does not dominate B3.
    IL_CHECK(cfa.loops.empty());
}

void testFastCallDiamond() {
    // pc0: FASTCALL C=1  (slow -> pc1, merge -> pc3)
    // pc1: CALL          (fallback at pc + 1 + 1)
    // pc2: MOVE          (merge? no -- merge is pc3)
    // pc3: RETURN
    auto fn = makeFunction({
        I(Opcode::FastCall, 0, 1, 0, 0, 1),  // a=0 b=0 c=1
        I(Opcode::Call,     1, 1),
        I(Opcode::Move,     2, 1),
        I(Opcode::Return,   3, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    const auto* fast = cfa.cfg.blockAtWord(0);
    IL_CHECK(fast != nullptr);
    IL_CHECK(fast->successors.size() == 2);
    // Successors: slow path block (pc1) and merge (pc3).
    const auto* slow  = cfa.cfg.blockAtWord(1);
    const auto* merge = cfa.cfg.blockAtWord(3);
    IL_CHECK(slow != nullptr && merge != nullptr);
    IL_CHECK(std::find(fast->successors.begin(), fast->successors.end(),
                       slow->id) != fast->successors.end());
    IL_CHECK(std::find(fast->successors.begin(), fast->successors.end(),
                       merge->id) != fast->successors.end());
    // The fallback CALL block falls through to the merge.
    IL_CHECK(std::find(slow->successors.begin(), slow->successors.end(),
                       merge->id) != slow->successors.end());
    IL_CHECK(cfa.fastCalls.size() == 1);
    if (!cfa.fastCalls.empty()) {
        IL_CHECK(cfa.fastCalls.front().instructionIndex == 0);
        IL_CHECK(cfa.fastCalls.front().slowPathBlock == slow->id);
        IL_CHECK(cfa.fastCalls.front().mergeBlock == merge->id);
        IL_CHECK(cfa.fastCalls.front().hasFallbackCall);
        IL_CHECK(cfa.fastCalls.front().fallbackCallInstruction == 1);
    }
}

void testFastCallWithAuxUsesInstructionSizeForSlowPath() {
    // FASTCALL2 occupies two words (header + AUX), so its slow path starts
    // at pc2 rather than at the auxiliary word at pc1. C=1 merges at pc3.
    auto fn = makeFunction({
        I(Opcode::FastCall2, 0, 2, 0, 0, 1),
        I(Opcode::Call,      2, 1),
        I(Opcode::Move,      3, 1),
        I(Opcode::Return,    4, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    const auto* fast = cfa.cfg.blockAtWord(0);
    const auto* auxSlowPath = cfa.cfg.blockAtWord(2);
    const auto* merge = cfa.cfg.blockAtWord(3);
    IL_CHECK(fast != nullptr && auxSlowPath != nullptr && merge != nullptr);
    if (fast && auxSlowPath && merge) {
        IL_CHECK(fast->successors.size() == 2);
        IL_CHECK(std::find(fast->successors.begin(), fast->successors.end(),
                           auxSlowPath->id) != fast->successors.end());
        IL_CHECK(std::find(fast->successors.begin(), fast->successors.end(),
                           merge->id) != fast->successors.end());
    }
    IL_CHECK(cfa.fastCalls.size() == 1);
    if (!cfa.fastCalls.empty()) {
        IL_CHECK(cfa.fastCalls.front().slowPathBlock == auxSlowPath->id);
        IL_CHECK(cfa.fastCalls.front().fallbackCallInstruction == 1);
        IL_CHECK(cfa.fastCalls.front().hasFallbackCall);
        IL_CHECK(cfa.fastCalls.front().builtinFunction == 0);
        IL_CHECK(cfa.fastCalls.front().fallbackSetupInstructions.empty());
    }
}

void testFastCallRecordsFallbackSetupSequence() {
    auto fn = makeFunction({
        I(Opcode::FastCall2, 0, 2, 7, 0, 2),
        I(Opcode::Move,      2, 1, 2, 1),
        I(Opcode::Call,      3, 1, 0, 3, 2),
        I(Opcode::Return,    4, 1, 0, 1),
    });
    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));
    IL_CHECK(cfa.fastCalls.size() == 1);
    if (!cfa.fastCalls.empty()) {
        const auto& site = cfa.fastCalls.front();
        IL_CHECK(site.builtinFunction == 7);
        IL_CHECK(site.hasFallbackCall);
        IL_CHECK(site.fallbackCallInstruction == 2);
        IL_CHECK(site.fallbackSetupInstructions.size() == 1);
        if (!site.fallbackSetupInstructions.empty())
            IL_CHECK(site.fallbackSetupInstructions.front() == 1);
    }
}

void testLoadBSkipIsNotABranch() {
    // pc0: LOADB C=1   -> skips to pc2
    // pc1: MOVE        (dead)
    // pc2: RETURN
    auto fn = makeFunction({
        I(Opcode::LoadB,  0, 1, 0, 0, 1),
        I(Opcode::Move,   1, 1),
        I(Opcode::Return, 2, 1),
    });

    insaneluau::Diagnostics diag;
    insaneluau::ir::ControlFlowAnalysis cfa;
    IL_CHECK(insaneluau::ir::analyzeControlFlow(fn, cfa, diag));

    const auto* lb = cfa.cfg.blockAtWord(0);
    IL_CHECK(lb != nullptr);
    // LOADB is straight-line: exactly one successor (the skip destination).
    IL_CHECK(lb->successors.size() == 1);
    const auto* ret = cfa.cfg.blockAtWord(2);
    IL_CHECK(ret != nullptr && lb->successors[0] == ret->id);
    // The skipped instruction (pc1) is unreachable.
    IL_CHECK(!cfa.unreachableBlocks.empty());
}

// ---------------------------------------------------------------------------
// Fixture-based tests (only when fixtures are generated)
// ---------------------------------------------------------------------------

#ifdef INSANELUAU_FIXTURE_DIR

std::vector<std::uint8_t> readFixture(const std::string& name) {
    const std::string path = std::string(INSANELUAU_FIXTURE_DIR) + "/" + name + ".luac";
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
}

void testControlFlowFixtureHasNoLoops() {
    const auto bytes = readFixture("control_flow");
    if (bytes.empty()) { IL_CHECK(false && "missing fixture control_flow"); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.analysis != nullptr);
    for (const auto& fa : r.analysis->functions)
        IL_CHECK(fa.loops.empty());
}

void testLoopsFixtureHasNumericLoop() {
    const auto bytes = readFixture("loops");
    if (bytes.empty()) { IL_CHECK(false && "missing fixture loops"); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.analysis != nullptr);
    IL_CHECK(r.irModule != nullptr);
    IL_CHECK(r.irModule->functions.size() == r.analysis->functions.size());

    int numericLoopFunctions = 0;
    for (std::size_t i = 0; i < r.irModule->functions.size(); ++i) {
        bool hasForNPrep = false;
        for (const auto& insn : r.irModule->functions[i].instructions) {
            if (insn.opcode == Opcode::ForNPrep) { hasForNPrep = true; break; }
        }
        if (hasForNPrep) {
            ++numericLoopFunctions;
            IL_CHECK(r.analysis->functions[i].loops.size() == 1);
        }
    }
    IL_CHECK(numericLoopFunctions == 1);
}

void testWhileLoopFixtureHasLoop() {
    const auto bytes = readFixture("while_loop");
    if (bytes.empty()) { IL_CHECK(false && "missing fixture while_loop"); return; }

    insaneluau::Decompiler d;
    auto r = d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));

    IL_CHECK(r.analysis != nullptr);
    std::size_t totalLoops = 0;
    for (const auto& fa : r.analysis->functions)
        totalLoops += fa.loops.size();
    IL_CHECK(totalLoops >= 1);
}

#endif // INSANELUAU_FIXTURE_DIR

} // namespace

int main() {
    testDiamond();
    testSimpleLoop();
    testNestedLoop();
    testNumericForPrepHasBodyAndExitEdges();
    testGenericForPrepVariantsHaveBodyAndExitEdges();
    testIrreducible();
    testFastCallDiamond();
    testFastCallWithAuxUsesInstructionSizeForSlowPath();
    testLoadBSkipIsNotABranch();
    testFastCallRecordsFallbackSetupSequence();

#ifdef INSANELUAU_FIXTURE_DIR
    testControlFlowFixtureHasNoLoops();
    testLoopsFixtureHasNumericLoop();
    testWhileLoopFixtureHasLoop();
#endif

    if (failures != 0) {
        std::cerr << failures << " control-flow check(s) failed\n";
        return 1;
    }
    std::cout << "All control-flow tests passed\n";
    return 0;
}
