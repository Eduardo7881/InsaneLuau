#include "InsaneLuau/Reconstruction.hpp"
#include "InsaneLuau/Validation.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " : " #condition "\n"; \
    ++failures; } } while (0)

insaneluau::ir::Instruction instruction(insaneluau::ir::Opcode opcode,
                                         std::uint32_t pc,
                                         std::uint8_t a = 0,
                                         std::uint8_t b = 0,
                                         std::uint8_t c = 0,
                                         std::int32_t d = 0,
                                         std::uint32_t aux = 0) {
    insaneluau::ir::Instruction result;
    result.opcode = opcode;
    result.pc = pc;
    result.size = 1;
    result.a = a;
    result.b = b;
    result.c = c;
    result.d = d;
    result.aux = aux;
    return result;
}

void testSemanticNamesPropagateAcrossMoves() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"Workspace"};
    bytecode::Prototype proto;
    bytecode::Constant global;
    global.tag = bytecode::ConstantTag::String;
    global.stringIndex = 0;
    proto.constants.push_back(global);

    ir::Function function;
    function.maxStackSize = 3;
    function.instructions = {
        instruction(ir::Opcode::GetGlobal, 0, 0, 0, 0, 0, 0),
        instruction(ir::Opcode::Move, 1, 1, 0),
        instruction(ir::Opcode::Move, 2, 2, 1),
        instruction(ir::Opcode::Return, 3, 2, 2),
    };
    Options options;
    Diagnostics diagnostics;
    ir::ControlFlowAnalysis analysis;
    reconstruction::FunctionContext context;
    context.irFn = &function;
    context.cfa = &analysis;
    context.proto = &proto;
    context.chunk = &chunk;
    context.options = &options;
    context.diagnostics = &diagnostics;

    const auto body = reconstruction::buildFunctionStraightLine(context);
    CHECK(context.naming.registerName(0) == "workspace");
    CHECK(context.naming.registerName(1) == "workspace1");
    CHECK(context.naming.registerName(2) == "workspace2");
    CHECK(!body.empty());
}


void testNamesInferDynamicStringPropertyAccess() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"CurrentCamera", "Workspace"};
    bytecode::Prototype proto;
    proto.constants.resize(2);
    proto.constants[0].tag = bytecode::ConstantTag::String;
    proto.constants[0].stringIndex = 0;
    proto.constants[1].tag = bytecode::ConstantTag::String;
    proto.constants[1].stringIndex = 1;

    ir::Function function;
    function.maxStackSize = 4;
    function.instructions = {
        instruction(ir::Opcode::LoadK, 0, 1, 0, 0, 0),
        instruction(ir::Opcode::GetGlobal, 1, 0, 0, 0, 0, 1),
        instruction(ir::Opcode::GetTable, 2, 2, 0, 1),
        instruction(ir::Opcode::Move, 3, 3, 2),
        instruction(ir::Opcode::Return, 4, 3, 2),
    };
    Options options;
    Diagnostics diagnostics;
    ir::ControlFlowAnalysis analysis;
    reconstruction::FunctionContext context;
    context.irFn = &function;
    context.cfa = &analysis;
    context.proto = &proto;
    context.chunk = &chunk;
    context.options = &options;
    context.diagnostics = &diagnostics;

    const auto body = reconstruction::buildFunctionStraightLine(context);
    CHECK(context.naming.registerName(2) == "currentCamera");
    CHECK(context.naming.registerName(3) == "currentCamera1");
    CHECK(!body.empty());
}

void testConstantArithmeticIsFolded() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    bytecode::Prototype proto;
    ir::Function function;
    function.maxStackSize = 3;
    function.instructions = {
        instruction(ir::Opcode::LoadN, 0, 0, 0, 0, 2),
        instruction(ir::Opcode::LoadN, 1, 1, 0, 0, 3),
        instruction(ir::Opcode::Add, 2, 2, 0, 1),
        instruction(ir::Opcode::Return, 3, 2, 2),
    };
    Options options;
    Diagnostics diagnostics;
    ir::ControlFlowAnalysis analysis;
    reconstruction::FunctionContext context;
    context.irFn = &function;
    context.cfa = &analysis;
    context.proto = &proto;
    context.chunk = &chunk;
    context.options = &options;
    context.diagnostics = &diagnostics;

    const auto body = reconstruction::buildFunctionStraightLine(context);
    CHECK(body.size() == 1);
    CHECK(body.front()->kind == ast::StmtKind::Return);
    const auto& returned = static_cast<const ast::ReturnStmt&>(*body.front());
    CHECK(returned.values.size() == 1);
    CHECK(returned.values.front()->kind == ast::ExprKind::Number);
    if (!returned.values.empty() && returned.values.front()->kind == ast::ExprKind::Number)
        CHECK(static_cast<const ast::NumberExpr&>(*returned.values.front()).value == 5.0);
}

void testCaptureNamesFlowIntoChildUpvalues() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"counter"};
    chunk.prototypes.resize(2);
    chunk.prototypes[0] = std::make_unique<bytecode::Prototype>();
    chunk.prototypes[1] = std::make_unique<bytecode::Prototype>();
    auto& parentProto = *chunk.prototypes[0];
    auto& childProto = *chunk.prototypes[1];
    parentProto.childIndices = {1};
    parentProto.numUpvalues = 1;
    parentProto.debug.upvalues.push_back({0});
    childProto.numUpvalues = 1;

    ir::Module module;
    module.mainFunctionIndex = 0;
    module.functions.resize(2);
    auto& parent = module.functions[0];
    parent.maxStackSize = 1;
    parent.numUpvalues = 1;
    parent.childFunctionIndices = {1};
    parent.instructions = {
        instruction(ir::Opcode::NewClosure, 0, 0, 0, 0, 0),
        instruction(ir::Opcode::Capture, 1, 2, 0), // LCT_UPVAL from parent upvalue 0
        instruction(ir::Opcode::Return, 2, 0, 2),
    };

    auto& child = module.functions[1];
    child.maxStackSize = 1;
    child.numUpvalues = 1;
    child.instructions = {
        instruction(ir::Opcode::GetUpval, 0, 0, 0),
        instruction(ir::Opcode::Return, 1, 0, 2),
    };

    ir::ModuleAnalysis analysis;
    analysis.functions.resize(2);
    Options options;
    Diagnostics diagnostics;
    ast::Block mainBody;
    std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
    CHECK(reconstruction::reconstructModule(
        module, analysis, chunk, options, diagnostics, mainBody, functions));
    CHECK(functions.size() == 2);
    CHECK(!functions[1]->body.empty());
    if (!functions[1]->body.empty() &&
        functions[1]->body.front()->kind == ast::StmtKind::Return) {
        const auto& returned = static_cast<const ast::ReturnStmt&>(*functions[1]->body.front());
        CHECK(returned.values.size() == 1);
        if (!returned.values.empty() && returned.values.front()->kind == ast::ExprKind::Upvalue)
            CHECK(static_cast<const ast::UpvalueExpr&>(*returned.values.front()).name == "counter");
        else CHECK(false);
    } else CHECK(false);
}



void testUpvalueNamesPropagateThroughNestedClosures() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"counter"};
    chunk.prototypes.resize(3);
    for (auto& prototype : chunk.prototypes)
        prototype = std::make_unique<bytecode::Prototype>();
    auto& rootProto = *chunk.prototypes[0];
    auto& middleProto = *chunk.prototypes[1];
    auto& leafProto = *chunk.prototypes[2];
    rootProto.childIndices = {1};
    rootProto.constants.resize(1);
    rootProto.constants[0].tag = bytecode::ConstantTag::String;
    rootProto.constants[0].stringIndex = 0;
    middleProto.childIndices = {2};
    middleProto.numUpvalues = 1;
    leafProto.numUpvalues = 1;

    ir::Module module;
    module.mainFunctionIndex = 0;
    module.functions.resize(3);
    auto& root = module.functions[0];
    root.maxStackSize = 2;
    root.childFunctionIndices = {1};
    root.instructions = {
        instruction(ir::Opcode::GetGlobal, 0, 0, 0, 0, 0, 0),
        instruction(ir::Opcode::NewClosure, 1, 1, 0, 0, 0),
        instruction(ir::Opcode::Capture, 2, 0, 0), // capture R0 by value
        instruction(ir::Opcode::Return, 3, 1, 2),
    };

    auto& middle = module.functions[1];
    middle.maxStackSize = 2;
    middle.numUpvalues = 1;
    middle.childFunctionIndices = {2};
    middle.instructions = {
        instruction(ir::Opcode::GetUpval, 0, 1, 0), // load inferred outer upvalue into R1
        instruction(ir::Opcode::NewClosure, 1, 0, 0, 0, 0),
        instruction(ir::Opcode::Capture, 2, 1, 1), // capture R1 by reference
        instruction(ir::Opcode::Return, 3, 0, 2),
    };

    auto& leaf = module.functions[2];
    leaf.maxStackSize = 1;
    leaf.numUpvalues = 1;
    leaf.instructions = {
        instruction(ir::Opcode::GetUpval, 0, 0, 0),
        instruction(ir::Opcode::Return, 1, 0, 2),
    };

    ir::ModuleAnalysis analysis;
    Diagnostics diagnostics;
    CHECK(ir::analyzeModule(module, analysis, diagnostics));
    Options options;
    ast::Block mainBody;
    std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
    CHECK(reconstruction::reconstructModule(
        module, analysis, chunk, options, diagnostics, mainBody, functions));
    CHECK(functions.size() == 3);
    if (functions.size() == 3 && !functions[2]->body.empty() &&
        functions[2]->body.front()->kind == ast::StmtKind::Return) {
        const auto& returned = static_cast<const ast::ReturnStmt&>(*functions[2]->body.front());
        CHECK(returned.values.size() == 1);
        if (returned.values.size() == 1 && returned.values.front()->kind == ast::ExprKind::Upvalue)
            CHECK(static_cast<const ast::UpvalueExpr&>(*returned.values.front()).name == "counter");
        else CHECK(false);
    } else CHECK(false);
}


void testSsaConsensusInfersCapturedNameAcrossBranchJoin() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"Health"};
    chunk.prototypes.resize(2);
    for (auto& prototype : chunk.prototypes)
        prototype = std::make_unique<bytecode::Prototype>();
    auto& parentProto = *chunk.prototypes[0];
    auto& childProto = *chunk.prototypes[1];
    parentProto.childIndices = {1};
    parentProto.constants.resize(1);
    parentProto.constants[0].tag = bytecode::ConstantTag::String;
    parentProto.constants[0].stringIndex = 0;
    childProto.numUpvalues = 1;

    ir::Module module;
    module.mainFunctionIndex = 0;
    module.functions.resize(2);
    auto& parent = module.functions[0];
    parent.maxStackSize = 3;
    parent.numParams = 1;
    parent.childFunctionIndices = {1};
    parent.instructions = {
        instruction(ir::Opcode::JumpIfNot, 0, 0, 0, 0, 2),
        instruction(ir::Opcode::GetTableKs, 1, 1, 0, 0, 0, 0),
        instruction(ir::Opcode::Jump, 2, 0, 0, 0, 1),
        instruction(ir::Opcode::GetTableKs, 3, 1, 0, 0, 0, 0),
        instruction(ir::Opcode::NewClosure, 4, 2, 0, 0, 0),
        instruction(ir::Opcode::Capture, 5, 1, 1), // capture the merged R1 by reference
        instruction(ir::Opcode::Return, 6, 2, 2),
    };

    auto& child = module.functions[1];
    child.maxStackSize = 1;
    child.numUpvalues = 1;
    child.instructions = {
        instruction(ir::Opcode::GetUpval, 0, 0, 0),
        instruction(ir::Opcode::Return, 1, 0, 2),
    };

    Diagnostics diagnostics;
    ir::ModuleAnalysis analysis;
    CHECK(ir::analyzeModule(module, analysis, diagnostics));
    CHECK(analysis.functions.size() == 2);
    if (!analysis.functions.empty()) CHECK(analysis.functions[0].ssa.phiCount >= 1);

    Options options;
    ast::Block mainBody;
    std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
    CHECK(reconstruction::reconstructModule(
        module, analysis, chunk, options, diagnostics, mainBody, functions));
    CHECK(functions.size() == 2);
    if (functions.size() > 1 && !functions[1]->body.empty() &&
        functions[1]->body.front()->kind == ast::StmtKind::Return) {
        const auto& returned = static_cast<const ast::ReturnStmt&>(*functions[1]->body.front());
        CHECK(returned.values.size() == 1);
        if (!returned.values.empty() && returned.values.front()->kind == ast::ExprKind::Upvalue)
            CHECK(static_cast<const ast::UpvalueExpr&>(*returned.values.front()).name == "health");
        else CHECK(false);
    } else CHECK(false);
}

void testLargeIntegerExpressionsAreNotLossilyFolded() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    bytecode::Prototype proto;
    proto.constants.resize(2);
    proto.constants[0].tag = bytecode::ConstantTag::IntegerDeprecated;
    proto.constants[0].integerValue = INT64_C(9007199254740992);
    proto.constants[1].tag = bytecode::ConstantTag::IntegerDeprecated;
    proto.constants[1].integerValue = 1;

    ir::Function function;
    function.maxStackSize = 3;
    function.instructions = {
        instruction(ir::Opcode::LoadK, 0, 0, 0, 0, 0),
        instruction(ir::Opcode::LoadK, 1, 1, 0, 0, 1),
        instruction(ir::Opcode::Add, 2, 2, 0, 1),
        instruction(ir::Opcode::Return, 3, 2, 2),
    };
    Options options;
    Diagnostics diagnostics;
    ir::ControlFlowAnalysis analysis;
    reconstruction::FunctionContext context;
    context.irFn = &function;
    context.cfa = &analysis;
    context.proto = &proto;
    context.chunk = &chunk;
    context.options = &options;
    context.diagnostics = &diagnostics;

    const auto body = reconstruction::buildFunctionStraightLine(context);
    CHECK(body.size() == 1);
    if (body.size() == 1 && body.front()->kind == ast::StmtKind::Return) {
        const auto& returned = static_cast<const ast::ReturnStmt&>(*body.front());
        CHECK(returned.values.size() == 1);
        if (returned.values.size() == 1) {
            CHECK(returned.values.front()->kind == ast::ExprKind::Binary);
            const auto& sum = static_cast<const ast::BinaryExpr&>(*returned.values.front());
            CHECK(sum.lhs && sum.lhs->kind == ast::ExprKind::Integer);
            CHECK(sum.rhs && sum.rhs->kind == ast::ExprKind::Integer);
            if (sum.lhs && sum.lhs->kind == ast::ExprKind::Integer)
                CHECK(static_cast<const ast::IntegerExpr&>(*sum.lhs).value == INT64_C(9007199254740992));
            if (sum.rhs && sum.rhs->kind == ast::ExprKind::Integer)
                CHECK(static_cast<const ast::IntegerExpr&>(*sum.rhs).value == 1);
        }
    } else CHECK(false);
}

void testWhileHeaderSideEffectsArePreserved() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"tick"};
    chunk.prototypes.push_back(std::make_unique<bytecode::Prototype>());
    auto& proto = *chunk.prototypes.front();
    proto.constants.resize(1);
    proto.constants[0].tag = bytecode::ConstantTag::String;
    proto.constants[0].stringIndex = 0;

    ir::Module module;
    module.mainFunctionIndex = 0;
    module.functions.resize(1);
    auto& function = module.functions.front();
    function.maxStackSize = 3;
    function.instructions = {
        instruction(ir::Opcode::Nop, 0),
        instruction(ir::Opcode::Nop, 1),
        instruction(ir::Opcode::GetGlobal, 2, 1, 0, 0, 0, 0),
        instruction(ir::Opcode::Call, 3, 1, 1, 1), // tick(), no results
        instruction(ir::Opcode::LoadB, 4, 0, 1),
        instruction(ir::Opcode::JumpIfNot, 5, 0, 0, 0, 3), // exit at word 9
        instruction(ir::Opcode::LoadN, 6, 2, 0, 0, 7),
        instruction(ir::Opcode::JumpBack, 7, 0, 0, 0, -6), // header at word 2
        instruction(ir::Opcode::Nop, 8),
        instruction(ir::Opcode::Return, 9, 0, 1),
    };

    ir::ModuleAnalysis analysis;
    Diagnostics diagnostics;
    CHECK(ir::analyzeModule(module, analysis, diagnostics));
    CHECK(analysis.functions.size() == 1);
    CHECK(!analysis.functions.empty() && !analysis.functions[0].loops.empty());

    Options options;
    ast::Block mainBody;
    std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
    CHECK(reconstruction::reconstructModule(
        module, analysis, chunk, options, diagnostics, mainBody, functions));
    CHECK(mainBody.size() == 1);
    if (mainBody.size() == 1 && mainBody.front()->kind == ast::StmtKind::While) {
        const auto& loop = static_cast<const ast::WhileStmt&>(*mainBody.front());
        CHECK(loop.body.size() >= 2);
        CHECK(!loop.body.empty() && loop.body.front()->kind == ast::StmtKind::CallStmt);
        if (!loop.body.empty() && loop.body.front()->kind == ast::StmtKind::CallStmt) {
            const auto& call = static_cast<const ast::CallStmt&>(*loop.body.front());
            CHECK(call.call && call.call->kind == ast::ExprKind::Call);
        }
        if (loop.body.size() >= 2 && loop.body[1]->kind == ast::StmtKind::If) {
            const auto& guard = static_cast<const ast::IfStmt&>(*loop.body[1]);
            CHECK(!guard.branches.empty());
            if (!guard.branches.empty()) {
                CHECK(guard.branches[0].first->kind == ast::ExprKind::Bool);
                if (guard.branches[0].first->kind == ast::ExprKind::Bool)
                    CHECK(!static_cast<const ast::BoolExpr&>(*guard.branches[0].first).value);
            }
        } else CHECK(false);
        Diagnostics validation;
        CHECK(output::validateAst(mainBody, validation));
    } else CHECK(false);
}


void testNestedWhileLoopsAreReconstructedAsNestedLoops() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.prototypes.push_back(std::make_unique<bytecode::Prototype>());
    ir::Module module;
    module.mainFunctionIndex = 0;
    module.functions.resize(1);
    auto& function = module.functions.front();
    function.maxStackSize = 4;
    function.instructions = {
        instruction(ir::Opcode::LoadB, 0, 0, 1),
        instruction(ir::Opcode::JumpIfNot, 1, 0, 0, 0, 8), // outer exit at 10
        instruction(ir::Opcode::LoadB, 2, 1, 1),
        instruction(ir::Opcode::JumpIfNot, 3, 1, 0, 0, 3), // inner exit at 7
        instruction(ir::Opcode::LoadN, 4, 2, 0, 0, 1),
        instruction(ir::Opcode::JumpBack, 5, 0, 0, 0, -4), // inner header at 2
        instruction(ir::Opcode::Nop, 6),
        instruction(ir::Opcode::LoadN, 7, 3, 0, 0, 2),
        instruction(ir::Opcode::JumpBack, 8, 0, 0, 0, -9), // outer header at 0
        instruction(ir::Opcode::Nop, 9),
        instruction(ir::Opcode::Return, 10, 0, 1),
    };

    ir::ModuleAnalysis analysis;
    Diagnostics diagnostics;
    CHECK(ir::analyzeModule(module, analysis, diagnostics));
    CHECK(!analysis.functions.empty());
    CHECK(!analysis.functions.empty() && analysis.functions[0].loops.size() == 2);

    Options options;
    ast::Block mainBody;
    std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
    CHECK(reconstruction::reconstructModule(
        module, analysis, chunk, options, diagnostics, mainBody, functions));
    CHECK(mainBody.size() == 1);
    if (mainBody.size() == 1 && mainBody.front()->kind == ast::StmtKind::While) {
        const auto& outer = static_cast<const ast::WhileStmt&>(*mainBody.front());
        bool foundNestedWhile = false;
        for (const auto& statement : outer.body)
            if (statement && statement->kind == ast::StmtKind::While)
                foundNestedWhile = true;
        CHECK(foundNestedWhile);
    } else CHECK(false);
}


void testOpenSetListExpandsMultretTail() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.strings = {"makeValues"};
    bytecode::Prototype proto;
    proto.constants.resize(1);
    proto.constants[0].tag = bytecode::ConstantTag::String;
    proto.constants[0].stringIndex = 0;

    ir::Function function;
    function.maxStackSize = 2;
    function.instructions = {
        instruction(ir::Opcode::GetGlobal, 0, 0, 0, 0, 0, 0),
        instruction(ir::Opcode::NewTable, 1, 1),
        instruction(ir::Opcode::Call, 2, 0, 1, 0), // R0 = makeValues()... 
        instruction(ir::Opcode::SetList, 3, 1, 0, 0, 0, 0),
        instruction(ir::Opcode::Return, 4, 1, 2),
    };
    Options options;
    Diagnostics diagnostics;
    ir::ControlFlowAnalysis analysis;
    reconstruction::FunctionContext context;
    context.irFn = &function;
    context.cfa = &analysis;
    context.proto = &proto;
    context.chunk = &chunk;
    context.options = &options;
    context.diagnostics = &diagnostics;

    const auto body = reconstruction::buildFunctionStraightLine(context);
    CHECK(body.size() == 1);
    CHECK(body.front() && body.front()->kind == ast::StmtKind::Return);
    if (body.size() == 1 && body.front() && body.front()->kind == ast::StmtKind::Return) {
        const auto& returned = static_cast<const ast::ReturnStmt&>(*body.front());
        CHECK(returned.values.size() == 1);
        if (returned.values.size() == 1 && returned.values.front()->kind == ast::ExprKind::Table) {
            const auto& table = static_cast<const ast::TableExpr&>(*returned.values.front());
            CHECK(table.fields.size() == 1);
            if (table.fields.size() == 1) {
                CHECK(table.fields.front().arrayLike);
                CHECK(table.fields.front().value->kind == ast::ExprKind::Call);
                if (table.fields.front().value->kind == ast::ExprKind::Call)
                    CHECK(static_cast<const ast::CallExpr&>(*table.fields.front().value).multret);
            }
        } else CHECK(false);
    }
}

void testExactIntegerComparisonAndNotEqualitySimplification() {
    using namespace insaneluau;
    auto comparison = std::make_shared<ast::BinaryExpr>(ast::BinOp::Gt,
        std::make_shared<ast::IntegerExpr>(9007199254740993ll),
        std::make_shared<ast::IntegerExpr>(9007199254740992ll));
    auto folded = reconstruction::simplifyExpression(comparison);
    CHECK(folded && folded->kind == ast::ExprKind::Bool);
    if (folded && folded->kind == ast::ExprKind::Bool)
        CHECK(static_cast<const ast::BoolExpr&>(*folded).value);

    auto negated = std::make_shared<ast::UnaryExpr>(ast::UnOp::Not,
        std::make_shared<ast::BinaryExpr>(ast::BinOp::Eq,
            std::make_shared<ast::LocalExpr>("a"),
            std::make_shared<ast::LocalExpr>("b")));
    auto simplified = reconstruction::simplifyExpression(negated);
    CHECK(simplified && simplified->kind == ast::ExprKind::Binary);
    if (simplified && simplified->kind == ast::ExprKind::Binary)
        CHECK(static_cast<const ast::BinaryExpr&>(*simplified).op == ast::BinOp::Ne);
}

void testSemanticScopeValidatorReportsMissingLocalAsWarning() {
    using namespace insaneluau;
    auto returned = std::make_shared<ast::ReturnStmt>();
    returned->values.push_back(std::make_shared<ast::LocalExpr>("notDeclared"));
    Diagnostics diagnostics;
    output::validateAstSemantics({returned}, diagnostics);
    bool found = false;
    for (const auto& diagnostic : diagnostics.items())
        if (diagnostic.code == "IL6010") found = true;
    CHECK(found);
    CHECK(!diagnostics.hasErrors());
}

void testAstValidatorChecksLoopAndVarargScope() {
    using namespace insaneluau;
    Diagnostics diagnostics;
    ast::Block invalid;
    invalid.push_back(std::make_shared<ast::BreakStmt>());
    auto returnStatement = std::make_shared<ast::ReturnStmt>();
    returnStatement->values.push_back(std::make_shared<ast::VarargExpr>());
    invalid.push_back(returnStatement);
    CHECK(!output::validateAst(invalid, diagnostics));
    CHECK(diagnostics.hasErrors());

    Diagnostics variadicDiagnostics;
    ast::Block variadicBody;
    auto variadicReturn = std::make_shared<ast::ReturnStmt>();
    variadicReturn->values.push_back(std::make_shared<ast::VarargExpr>());
    variadicBody.push_back(variadicReturn);
    CHECK(output::validateAst(variadicBody, variadicDiagnostics, true));
    CHECK(!variadicDiagnostics.hasErrors());
    bool foundLoopError = false;
    bool foundVarargError = false;
    for (const auto& diagnostic : diagnostics.items()) {
        if (diagnostic.message.find("break appears outside a loop") != std::string::npos)
            foundLoopError = true;
        if (diagnostic.message.find("outside a variadic function") != std::string::npos)
            foundVarargError = true;
    }
    CHECK(foundLoopError);
    CHECK(foundVarargError);

    Diagnostics validDiagnostics;
    auto loop = std::make_shared<ast::WhileStmt>();
    loop->condition = std::make_shared<ast::BoolExpr>(true);
    loop->body.push_back(std::make_shared<ast::BreakStmt>());
    CHECK(output::validateAst({loop}, validDiagnostics));
    CHECK(!validDiagnostics.hasErrors());
}

} // namespace


void testIrreducibleControlFlowUsesGuardedDispatcher() {
    using namespace insaneluau;
    bytecode::Chunk chunk;
    chunk.prototypes.push_back(std::make_unique<bytecode::Prototype>());
    chunk.prototypes[0]->numUpvalues = 0;

    ir::Module module;
    module.mainFunctionIndex = 0;
    module.functions.resize(1);
    auto& function = module.functions[0];
    function.id = 0;
    function.maxStackSize = 2;
    function.numParams = 2;
    // Entry has two independent edges into the SCC {pc1, pc3}, making the
    // graph irreducible. It has no register definitions or phi-dependent
    // values, so the guarded dispatcher can preserve its transitions.
    function.instructions = {
        instruction(ir::Opcode::JumpIf, 0, 0, 0, 0, 2),
        instruction(ir::Opcode::Jump, 1, 0, 0, 0, 1),
        instruction(ir::Opcode::JumpIf, 3, 1, 0, 0, -3),
        instruction(ir::Opcode::Return, 4, 0, 1),
    };

    Diagnostics diagnostics;
    ir::ModuleAnalysis analysis;
    CHECK(ir::analyzeModule(module, analysis, diagnostics));
    CHECK(analysis.functions.size() == 1);
    CHECK(!analysis.functions.empty() && !analysis.functions[0].cfg.reducible);
    CHECK(!analysis.functions.empty() && analysis.functions[0].ssa.phiCount == 0);

    Options options;
    ast::Block mainBody;
    std::vector<std::shared_ptr<ast::FunctionExpr>> functions;
    CHECK(reconstruction::reconstructModule(
        module, analysis, chunk, options, diagnostics, mainBody, functions));
    CHECK(mainBody.size() == 2);
    CHECK(mainBody.size() >= 2 && mainBody[0]->kind == ast::StmtKind::LocalAssign);
    CHECK(mainBody.size() >= 2 && mainBody[1]->kind == ast::StmtKind::While);
    if (mainBody.size() >= 2 && mainBody[1]->kind == ast::StmtKind::While) {
        const auto& loop = static_cast<const ast::WhileStmt&>(*mainBody[1]);
        CHECK(loop.body.size() == 1);
        CHECK(!loop.body.empty() && loop.body.front()->kind == ast::StmtKind::If);
    }
}


void testClosureCaptureMetadataTracksKindsAndSsaValues() {
    using namespace insaneluau;
    ir::Module module;
    module.functions.resize(2);
    auto& parent = module.functions[0];
    parent.id = 0;
    parent.maxStackSize = 2;
    parent.numUpvalues = 1;
    parent.childFunctionIndices = {1};
    parent.instructions = {
        instruction(ir::Opcode::NewClosure, 0, 0, 0, 0, 0),
        instruction(ir::Opcode::Capture, 1, 0, 0), // VAL R0
        instruction(ir::Opcode::Capture, 2, 1, 1), // REF R1
        instruction(ir::Opcode::Capture, 3, 2, 0), // UPVAL 0
        instruction(ir::Opcode::Return, 4, 0, 1),
    };
    module.functions[1].id = 1;
    module.functions[1].numUpvalues = 3;
    module.functions[1].instructions = {instruction(ir::Opcode::Return, 0, 0, 1)};

    Diagnostics diagnostics;
    ir::ModuleAnalysis analysis;
    CHECK(ir::analyzeModule(module, analysis, diagnostics));
    CHECK(analysis.functions.size() == 2);
    if (analysis.functions.size() == 2) {
        const auto& closures = analysis.functions[0].closures;
        CHECK(closures.size() == 1);
        if (!closures.empty()) {
            const auto& site = closures.front();
            CHECK(site.childFunctionIndex == 1);
            CHECK(site.expectedCaptureCount == 3);
            CHECK(site.complete);
            CHECK(site.captures.size() == 3);
            if (site.captures.size() == 3) {
                CHECK(site.captures[0].kind == ir::CaptureKind::Value);
                CHECK(site.captures[1].kind == ir::CaptureKind::Reference);
                CHECK(site.captures[2].kind == ir::CaptureKind::Upvalue);
                CHECK(site.captures[0].reachingSsaValue != ir::kNoSsaValue);
                CHECK(site.captures[1].reachingSsaValue != ir::kNoSsaValue);
            }
        }
    }
}

void testBooleanSimplifierPreservesDoubleNotAndUsesDeMorgan() {
    using namespace insaneluau;
    auto input = std::make_shared<ast::UnaryExpr>(ast::UnOp::Not,
        std::make_shared<ast::UnaryExpr>(ast::UnOp::Not,
            std::make_shared<ast::LocalExpr>("value")));
    const auto doubleNot = reconstruction::simplifyExpression(std::move(input));
    CHECK(doubleNot->kind == ast::ExprKind::Unary);
    if (doubleNot->kind == ast::ExprKind::Unary) {
        const auto& outer = static_cast<const ast::UnaryExpr&>(*doubleNot);
        CHECK(outer.op == ast::UnOp::Not);
        CHECK(outer.operand->kind == ast::ExprKind::Unary);
    }

    auto deMorganInput = std::make_shared<ast::UnaryExpr>(ast::UnOp::Not,
        std::make_shared<ast::BinaryExpr>(ast::BinOp::And,
            std::make_shared<ast::LocalExpr>("left"),
            std::make_shared<ast::LocalExpr>("right")));
    const auto deMorgan = reconstruction::simplifyExpression(std::move(deMorganInput));
    CHECK(deMorgan->kind == ast::ExprKind::Binary);
    if (deMorgan->kind == ast::ExprKind::Binary) {
        const auto& binary = static_cast<const ast::BinaryExpr&>(*deMorgan);
        CHECK(binary.op == ast::BinOp::Or);
        CHECK(binary.lhs->kind == ast::ExprKind::Unary);
        CHECK(binary.rhs->kind == ast::ExprKind::Unary);
    }
}


void testAstValidatorRejectsNonFinalMultipleReturnExpressions() {
    using namespace insaneluau;
    auto assignment = std::make_shared<ast::LocalAssignStmt>();
    assignment->names = {"first", "second"};
    assignment->values.push_back(std::make_shared<ast::CallExpr>(
        std::make_shared<ast::GlobalExpr>("makePair"),
        std::vector<ast::ExprPtr>{}, true));
    assignment->values.push_back(std::make_shared<ast::NumberExpr>(9.0));
    ast::Block body{assignment};
    Diagnostics diagnostics;
    CHECK(!output::validateAst(body, diagnostics));
    CHECK(diagnostics.hasErrors());

    auto valid = std::make_shared<ast::LocalAssignStmt>();
    valid->names = {"left", "right"};
    valid->values.push_back(std::make_shared<ast::NumberExpr>(1.0));
    valid->values.push_back(std::make_shared<ast::CallExpr>(
        std::make_shared<ast::GlobalExpr>("makePair"),
        std::vector<ast::ExprPtr>{}, true));
    Diagnostics validDiagnostics;
    CHECK(output::validateAst(ast::Block{valid}, validDiagnostics));
}

int main() {
    testSemanticNamesPropagateAcrossMoves();
    testNamesInferDynamicStringPropertyAccess();
    testConstantArithmeticIsFolded();
    testCaptureNamesFlowIntoChildUpvalues();
    testUpvalueNamesPropagateThroughNestedClosures();
    testSsaConsensusInfersCapturedNameAcrossBranchJoin();
    testLargeIntegerExpressionsAreNotLossilyFolded();
    testWhileHeaderSideEffectsArePreserved();
    testNestedWhileLoopsAreReconstructedAsNestedLoops();
    testOpenSetListExpandsMultretTail();
    testExactIntegerComparisonAndNotEqualitySimplification();
    testSemanticScopeValidatorReportsMissingLocalAsWarning();
    testAstValidatorChecksLoopAndVarargScope();
    testIrreducibleControlFlowUsesGuardedDispatcher();
    testClosureCaptureMetadataTracksKindsAndSsaValues();
    testBooleanSimplifierPreservesDoubleNotAndUsesDeMorgan();
    testAstValidatorRejectsNonFinalMultipleReturnExpressions();
    if (failures) {
        std::cerr << failures << " advanced reconstruction test(s) failed\n";
        return 1;
    }
    std::cout << "All advanced reconstruction tests passed\n";
    return 0;
}
