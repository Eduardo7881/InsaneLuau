#include "InsaneLuau/AST.hpp"
#include "InsaneLuau/Naming.hpp"

#include <iostream>
#include <sstream>
#include <string>

namespace insaneluau { namespace output { std::string emitLuau(const ast::Block&); } }

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << "\n"; ++failures; } } while (0)

void testEscapeString() {
    auto e = std::make_shared<insaneluau::ast::StringExpr>("a\nb\t\"c\"");
    insaneluau::ast::Block b;
    auto st = std::make_shared<insaneluau::ast::CallStmt>();
    std::vector<insaneluau::ast::ExprPtr> args{e};
    st->call = std::make_shared<insaneluau::ast::CallExpr>(
        std::make_shared<insaneluau::ast::GlobalExpr>("print"), std::move(args));
    b.push_back(st);
    const std::string out = insaneluau::output::emitLuau(b);
    CHECK(out.find("print(\"a\\nb\\t\\\"c\\\"\")") != std::string::npos);
}

void testIfElseIfElse() {
    auto st = std::make_shared<insaneluau::ast::IfStmt>();
    st->branches.push_back({std::make_shared<insaneluau::ast::BoolExpr>(true), {}});
    st->branches.push_back({std::make_shared<insaneluau::ast::BoolExpr>(false), {}});
    st->hasElse = true;
    insaneluau::ast::Block b{st};
    const std::string out = insaneluau::output::emitLuau(b);
    CHECK(out.find("if true then") != std::string::npos);
    CHECK(out.find("elseif false then") != std::string::npos);
    CHECK(out.find("else") != std::string::npos);
}

void testWhileLoop() {
    auto w = std::make_shared<insaneluau::ast::WhileStmt>();
    w->condition = std::make_shared<insaneluau::ast::BoolExpr>(true);
    insaneluau::ast::Block b{w};
    const std::string out = insaneluau::output::emitLuau(b);
    CHECK(out.find("while true do") != std::string::npos);
    CHECK(out.find("end") != std::string::npos);
}

void testNumericForStepOmitted() {
    auto f = std::make_shared<insaneluau::ast::NumericForStmt>();
    f->var = "i";
    f->init = std::make_shared<insaneluau::ast::NumberExpr>(1);
    f->limit = std::make_shared<insaneluau::ast::NumberExpr>(10);
    f->step = std::make_shared<insaneluau::ast::NumberExpr>(1);
    insaneluau::ast::Block b{f};
    const std::string out = insaneluau::output::emitLuau(b);
    CHECK(out.find("for i = 1, 10 do") != std::string::npos);
}

void testPrecedence() {
    // (1 + 2) * 3 must keep parentheses.
    auto add = std::make_shared<insaneluau::ast::BinaryExpr>(
        insaneluau::ast::BinOp::Add,
        std::make_shared<insaneluau::ast::NumberExpr>(1),
        std::make_shared<insaneluau::ast::NumberExpr>(2));
    auto mul = std::make_shared<insaneluau::ast::BinaryExpr>(
        insaneluau::ast::BinOp::Mul, add, std::make_shared<insaneluau::ast::NumberExpr>(3));
    auto st = std::make_shared<insaneluau::ast::CallStmt>();
    st->call = std::make_shared<insaneluau::ast::CallExpr>(
        std::make_shared<insaneluau::ast::GlobalExpr>("print"),
        std::vector<insaneluau::ast::ExprPtr>{mul});
    insaneluau::ast::Block b{st};
    const std::string out = insaneluau::output::emitLuau(b);
    CHECK(out.find("(1 + 2) * 3") != std::string::npos);
}

void testMethodCall() {
    auto mc = std::make_shared<insaneluau::ast::MethodCallExpr>(
        std::make_shared<insaneluau::ast::LocalExpr>("player"),
        "GetService",
        std::vector<insaneluau::ast::ExprPtr>{std::make_shared<insaneluau::ast::StringExpr>("Players")});
    auto st = std::make_shared<insaneluau::ast::CallStmt>();
    st->call = mc;
    insaneluau::ast::Block b{st};
    const std::string out = insaneluau::output::emitLuau(b);
    CHECK(out.find("player:GetService(\"Players\")") != std::string::npos);
}

void testDecimalEscapesAreUnambiguous() {
    const std::string value("\1" "2", 2);
    auto call = std::make_shared<insaneluau::ast::CallStmt>();
    call->call = std::make_shared<insaneluau::ast::CallExpr>(
        std::make_shared<insaneluau::ast::GlobalExpr>("print"),
        std::vector<insaneluau::ast::ExprPtr>{
            std::make_shared<insaneluau::ast::StringExpr>(value)});
    const std::string out = insaneluau::output::emitLuau({call});
    CHECK(out.find("print(\"\\0012\")") != std::string::npos);
}
void testShortestFloatFormatting() {
    auto call = std::make_shared<insaneluau::ast::CallStmt>();
    call->call = std::make_shared<insaneluau::ast::CallExpr>(
        std::make_shared<insaneluau::ast::GlobalExpr>("print"),
        std::vector<insaneluau::ast::ExprPtr>{
            std::make_shared<insaneluau::ast::NumberExpr>(3.14)});
    const std::string out = insaneluau::output::emitLuau({call});
    CHECK(out.find("print(\"\\0012\")") != std::string::npos);
    CHECK(out.find("3.1400000000000001") == std::string::npos);
}

void testNestedFunctionExpressionFormatting() {
    auto inner = std::make_shared<insaneluau::ast::FunctionExpr>();
    inner->params.push_back("dt");

    auto print = std::make_shared<insaneluau::ast::CallStmt>();
    print->call = std::make_shared<insaneluau::ast::CallExpr>(
        std::make_shared<insaneluau::ast::GlobalExpr>("print"),
        std::vector<insaneluau::ast::ExprPtr>{
            std::make_shared<insaneluau::ast::LocalExpr>("dt")});
    inner->body.push_back(print);

    auto localCallback = std::make_shared<insaneluau::ast::LocalAssignStmt>();
    localCallback->names.push_back("callback");
    localCallback->values.push_back(inner);

    auto outer = std::make_shared<insaneluau::ast::FunctionExpr>();
    outer->body.push_back(localCallback);

    auto declaration = std::make_shared<insaneluau::ast::FunctionDeclStmt>();
    declaration->name = "outer";
    declaration->fn = outer;

    const std::string out = insaneluau::output::emitLuau({declaration});
    CHECK(out.find("local function outer()") != std::string::npos);
    CHECK(out.find("    local callback = function(dt)") != std::string::npos);
    CHECK(out.find("        print(dt)") != std::string::npos);
    CHECK(out.find("    end\nend") != std::string::npos);
}

void testNamingSanitize() {
    using namespace insaneluau::naming;
    CHECK(isValidIdentifier("hello"));
    CHECK(!isValidIdentifier("1x"));
    CHECK(!isValidIdentifier("end"));
    CHECK(sanitizeIdentifier("hello world") == "hello_world");
    CHECK(toCamelCase("LocalPlayer") == "localPlayer");
    CHECK(toCamelCase("GetService") == "getService");
}

} // namespace

int main() {
    testEscapeString();
    testIfElseIfElse();
    testWhileLoop();
    testNumericForStepOmitted();
    testPrecedence();
    testMethodCall();
    testDecimalEscapesAreUnambiguous();
    testShortestFloatFormatting();
    testNestedFunctionExpressionFormatting();
    testNamingSanitize();
    if (failures) { std::cerr << failures << " failures\n"; return 1; }
    std::cout << "All emitter tests passed\n";
    return 0;
}
