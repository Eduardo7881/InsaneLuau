#include "InsaneLuau/Analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " : " #condition "\n"; \
    ++failures; } } while (0)

insaneluau::ir::Instruction insn(insaneluau::ir::Opcode opcode,
                                 std::uint32_t pc, std::uint8_t a = 0,
                                 std::uint8_t b = 0, std::uint8_t c = 0,
                                 std::int32_t d = 0, std::uint32_t aux = 0) {
    insaneluau::ir::Instruction result;
    result.opcode = opcode;
    result.pc = pc;
    result.a = a;
    result.b = b;
    result.c = c;
    result.d = d;
    result.aux = aux;
    return result;
}

void testDiamondInsertsPhiAndRenamesDefinitions() {
    using namespace insaneluau;
    ir::Function function;
    function.id = 1;
    function.maxStackSize = 2;
    function.instructions = {
        insn(ir::Opcode::JumpIfNot, 0, 0, 0, 0, 2),
        insn(ir::Opcode::LoadN, 1, 1, 0, 0, 10),
        insn(ir::Opcode::Jump, 2, 0, 0, 0, 1),
        insn(ir::Opcode::LoadN, 3, 1, 0, 0, 20),
        insn(ir::Opcode::Return, 4, 1, 2),
    };

    Diagnostics diagnostics;
    ir::ControlFlowGraph cfg;
    ir::DominatorInfo dominators;
    ir::SsaAnalysis ssa;
    CHECK(ir::buildControlFlowGraph(function, cfg, diagnostics));
    ir::computeDominators(cfg, dominators);
    CHECK(ir::buildSsa(function, cfg, dominators, ssa, diagnostics));


    CHECK(ssa.phiCount >= 1);
    const auto join = cfg.blockOfWord[4];
    CHECK(join < ssa.blockPhiValues.size());
    bool foundRegisterOnePhi = false;
    std::uint32_t phiId = ir::kNoSsaValue;
    for (const auto id : ssa.blockPhiValues[join]) {
        if (id < ssa.values.size() && ssa.values[id].reg == 1) {
            foundRegisterOnePhi = true;
            phiId = id;
        }
    }
    CHECK(foundRegisterOnePhi);
    if (phiId != ir::kNoSsaValue) {
        CHECK(ssa.values[phiId].isPhi);
        CHECK(ssa.values[phiId].incoming.size() == 2);
        CHECK(ssa.instructions[4].uses.size() >= 1);
        const auto use = std::find_if(ssa.instructions[4].uses.begin(),
            ssa.instructions[4].uses.end(), [](const ir::SsaValueRef& ref) {
                return ref.reg == 1;
            });
        CHECK(use != ssa.instructions[4].uses.end());
        if (use != ssa.instructions[4].uses.end()) CHECK(use->value == phiId);
    }
}

void testPhiIncomingLiveInDoesNotInvalidateStorage() {
    using namespace insaneluau;
    ir::Function function;
    function.id = 3;
    function.maxStackSize = 2;
    // R1 is defined on only one side of the branch. The join requires a phi;
    // the other incoming edge must materialize a live-in value while phi
    // metadata is being populated. This also guards against vector relocation
    // invalidating a reference to the phi node.
    function.instructions = {
        insn(ir::Opcode::JumpIfNot, 0, 0, 0, 0, 2),
        insn(ir::Opcode::LoadN, 1, 1, 0, 0, 17),
        insn(ir::Opcode::Jump, 2, 0, 0, 0, 1),
        insn(ir::Opcode::Nop, 3),
        insn(ir::Opcode::Return, 4, 1, 2),
    };

    Diagnostics diagnostics;
    ir::ControlFlowGraph cfg;
    ir::DominatorInfo dominators;
    ir::SsaAnalysis ssa;
    CHECK(ir::buildControlFlowGraph(function, cfg, diagnostics));
    ir::computeDominators(cfg, dominators);
    CHECK(ir::buildSsa(function, cfg, dominators, ssa, diagnostics));

    const auto join = cfg.blockOfWord[4];
    bool foundPhi = false;
    bool foundLiveInEdge = false;
    for (const auto phiId : ssa.blockPhiValues[join]) {
        if (phiId >= ssa.values.size() || ssa.values[phiId].reg != 1) continue;
        foundPhi = true;
        CHECK(ssa.values[phiId].incoming.size() == 2);
        for (const auto& incoming : ssa.values[phiId].incoming) {
            if (incoming.value < ssa.values.size() &&
                ssa.values[incoming.value].isLiveIn)
                foundLiveInEdge = true;
        }
    }
    CHECK(foundPhi);
    CHECK(foundLiveInEdge);
}

void testLoopHeaderPhiReceivesPreheaderAndBackedgeValues() {
    using namespace insaneluau;
    ir::Function function;
    function.id = 2;
    function.maxStackSize = 2;
    function.instructions = {
        insn(ir::Opcode::LoadN, 0, 1, 0, 0, 0),
        insn(ir::Opcode::JumpIfNot, 1, 0, 0, 0, 2),
        insn(ir::Opcode::Add, 2, 1, 1, 1),
        insn(ir::Opcode::JumpBack, 3, 0, 0, 0, -3),
        insn(ir::Opcode::Return, 4, 1, 2),
    };

    Diagnostics diagnostics;
    ir::ControlFlowGraph cfg;
    ir::DominatorInfo dominators;
    ir::SsaAnalysis ssa;
    CHECK(ir::buildControlFlowGraph(function, cfg, diagnostics));
    ir::computeDominators(cfg, dominators);
    CHECK(ir::buildSsa(function, cfg, dominators, ssa, diagnostics));

    const auto header = cfg.blockOfWord[1];
    bool found = false;
    for (const auto id : ssa.blockPhiValues[header]) {
        if (id >= ssa.values.size() || ssa.values[id].reg != 1) continue;
        found = true;
        const auto& phi = ssa.values[id];
        CHECK(phi.incoming.size() == 2);
        bool hasPreheader = false;
        bool hasLatch = false;
        for (const auto& incoming : phi.incoming) {
            if (incoming.predecessor == cfg.blockOfWord[0]) hasPreheader = true;
            if (incoming.predecessor == cfg.blockOfWord[3]) hasLatch = true;
        }
        CHECK(hasPreheader);
        CHECK(hasLatch);
    }
    CHECK(found);
}

void testLiveInAndCaptureUseAreTracked() {
    using namespace insaneluau;
    ir::Function function;
    function.maxStackSize = 2;
    function.instructions = {
        insn(ir::Opcode::Capture, 0, 1, 0), // by-reference capture of R0
        insn(ir::Opcode::Return, 1, 0, 2),
    };

    Diagnostics diagnostics;
    ir::ControlFlowGraph cfg;
    ir::DominatorInfo dominators;
    ir::SsaAnalysis ssa;
    CHECK(ir::buildControlFlowGraph(function, cfg, diagnostics));
    ir::computeDominators(cfg, dominators);
    CHECK(ir::buildSsa(function, cfg, dominators, ssa, diagnostics));
    CHECK(ssa.instructions[0].uses.size() == 1);
    if (!ssa.instructions[0].uses.empty()) {
        const auto value = ssa.instructions[0].uses.front().value;
        CHECK(value < ssa.values.size());
        if (value < ssa.values.size()) CHECK(ssa.values[value].isLiveIn);
    }
}


void testFixedMultipleReturnCallDefinesEveryResultRegister() {
    using namespace insaneluau;
    ir::Function function;
    function.maxStackSize = 3;
    // CALL R0 B=1 C=3 writes two fixed results to R0 and R1.
    function.instructions = {
        insn(ir::Opcode::Call, 0, 0, 1, 3),
        insn(ir::Opcode::Return, 1, 0, 3),
    };

    Diagnostics diagnostics;
    ir::ControlFlowAnalysis analysis;
    CHECK(ir::analyzeControlFlow(function, analysis, diagnostics));
    CHECK(analysis.ssa.instructions.size() == 2);
    if (analysis.ssa.instructions.size() == 2) {
        const auto& definitions = analysis.ssa.instructions[0].definitions;
        CHECK(definitions.size() == 2);
        CHECK(std::any_of(definitions.begin(), definitions.end(),
            [](const ir::SsaValueRef& value) { return value.reg == 0; }));
        CHECK(std::any_of(definitions.begin(), definitions.end(),
            [](const ir::SsaValueRef& value) { return value.reg == 1; }));
        const auto& uses = analysis.ssa.instructions[1].uses;
        CHECK(uses.size() == 2);
        for (const auto reg : {0u, 1u}) {
            const auto use = std::find_if(uses.begin(), uses.end(),
                [reg](const ir::SsaValueRef& value) { return value.reg == reg; });
            CHECK(use != uses.end());
            if (use != uses.end()) CHECK(use->value < analysis.ssa.values.size());
        }
    }
}

} // namespace

int main() {
    testDiamondInsertsPhiAndRenamesDefinitions();
    testPhiIncomingLiveInDoesNotInvalidateStorage();
    testLoopHeaderPhiReceivesPreheaderAndBackedgeValues();
    testLiveInAndCaptureUseAreTracked();
    testFixedMultipleReturnCallDefinesEveryResultRegister();
    if (failures) {
        std::cerr << failures << " SSA test(s) failed\n";
        return 1;
    }
    std::cout << "SSA tests passed\n";
    return 0;
}
