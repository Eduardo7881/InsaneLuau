#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace insaneluau {
namespace ast {

struct Expr;
struct Stmt;
using ExprPtr = std::shared_ptr<Expr>;
using StmtPtr = std::shared_ptr<Stmt>;
using Block   = std::vector<StmtPtr>;

enum class ExprKind {
    Nil, Bool, Number, Integer, String, Vararg, Local, Upvalue, Global,
    Index, Call, MethodCall, Binary, Unary, Table, Function
};

enum class StmtKind {
    LocalAssign, Assign, CallStmt, If, While, Repeat,
    NumericFor, GenericFor, Return, Break, Continue, Do,
    FunctionDecl, Label   // Label = irreducible fallback marker
};

enum class BinOp {
    Add, Sub, Mul, Div, Mod, Pow, IDiv, Concat,
    Eq, Ne, Lt, Le, Gt, Ge, And, Or
};

enum class UnOp { Neg, Not, Len };

struct Expr {
    ExprKind kind;
    explicit Expr(ExprKind k) : kind(k) {}
    virtual ~Expr() = default;
};

struct NilExpr    : Expr { NilExpr()    : Expr(ExprKind::Nil) {} };
struct BoolExpr   : Expr { bool value;  BoolExpr(bool v)   : Expr(ExprKind::Bool),   value(v) {} };
struct NumberExpr : Expr { double value; NumberExpr(double v) : Expr(ExprKind::Number), value(v) {} };
struct IntegerExpr : Expr { std::int64_t value; IntegerExpr(std::int64_t v) : Expr(ExprKind::Integer), value(v) {} };
struct StringExpr : Expr { std::string value; StringExpr(std::string v) : Expr(ExprKind::String), value(std::move(v)) {} };
struct VarargExpr : Expr { VarargExpr() : Expr(ExprKind::Vararg) {} };
struct LocalExpr  : Expr { std::string name; LocalExpr(std::string n) : Expr(ExprKind::Local), name(std::move(n)) {} };
struct UpvalueExpr: Expr { std::string name; UpvalueExpr(std::string n) : Expr(ExprKind::Upvalue), name(std::move(n)) {} };
struct GlobalExpr : Expr { std::string name; GlobalExpr(std::string n) : Expr(ExprKind::Global), name(std::move(n)) {} };

struct IndexExpr : Expr {
    ExprPtr table, key;
    IndexExpr(ExprPtr t, ExprPtr k) : Expr(ExprKind::Index), table(std::move(t)), key(std::move(k)) {}
};

struct CallExpr : Expr {
    ExprPtr callee;
    std::vector<ExprPtr> args;
    bool multret = false;
    CallExpr(ExprPtr c, std::vector<ExprPtr> a, bool mr = false)
        : Expr(ExprKind::Call), callee(std::move(c)), args(std::move(a)), multret(mr) {}
};

struct MethodCallExpr : Expr {
    ExprPtr self;
    std::string method;
    std::vector<ExprPtr> args;
    bool multret = false;
    MethodCallExpr(ExprPtr s, std::string m, std::vector<ExprPtr> a,
                   bool mr = false)
        : Expr(ExprKind::MethodCall), self(std::move(s)),
          method(std::move(m)), args(std::move(a)), multret(mr) {}
};

struct BinaryExpr : Expr {
    BinOp op;
    ExprPtr lhs, rhs;
    BinaryExpr(BinOp o, ExprPtr l, ExprPtr r)
        : Expr(ExprKind::Binary), op(o), lhs(std::move(l)), rhs(std::move(r)) {}
};

struct UnaryExpr : Expr {
    UnOp op;
    ExprPtr operand;
    UnaryExpr(UnOp o, ExprPtr e) : Expr(ExprKind::Unary), op(o), operand(std::move(e)) {}
};

struct TableExpr : Expr {
    struct Field { ExprPtr key; ExprPtr value; bool arrayLike = false; };
    std::vector<Field> fields;
    // False after the table value is read, aliased, or passed elsewhere.
    // Mutations after that point must remain explicit statements to preserve
    // evaluation order and observable side effects.
    bool foldable = true;
    TableExpr() : Expr(ExprKind::Table) {}
};

struct FunctionExpr : Expr {
    std::string debugName;
    std::vector<std::string> params;
    bool vararg = false;
    Block body;
    FunctionExpr() : Expr(ExprKind::Function) {}
};

struct Stmt {
    StmtKind kind;
    explicit Stmt(StmtKind k) : kind(k) {}
    virtual ~Stmt() = default;
};

struct LocalAssignStmt : Stmt {
    std::vector<std::string> names;
    std::vector<ExprPtr>     values;
    LocalAssignStmt() : Stmt(StmtKind::LocalAssign) {}
};

struct AssignStmt : Stmt {
    std::vector<ExprPtr> targets;
    std::vector<ExprPtr> values;
    AssignStmt() : Stmt(StmtKind::Assign) {}
};

struct CallStmt : Stmt {
    ExprPtr call;
    CallStmt() : Stmt(StmtKind::CallStmt) {}
};

struct IfStmt : Stmt {
    std::vector<std::pair<ExprPtr, Block>> branches;
    Block elseBody;
    bool hasElse = false;
    IfStmt() : Stmt(StmtKind::If) {}
};

struct WhileStmt : Stmt {
    ExprPtr condition;
    Block   body;
    WhileStmt() : Stmt(StmtKind::While) {}
};

struct RepeatStmt : Stmt {
    Block   body;
    ExprPtr condition;
    RepeatStmt() : Stmt(StmtKind::Repeat) {}
};

struct NumericForStmt : Stmt {
    std::string var;
    ExprPtr init, limit, step;
    Block   body;
    NumericForStmt() : Stmt(StmtKind::NumericFor) {}
};

struct GenericForStmt : Stmt {
    std::vector<std::string> vars;
    std::vector<ExprPtr>     exprs;
    Block                    body;
    GenericForStmt() : Stmt(StmtKind::GenericFor) {}
};

struct ReturnStmt : Stmt {
    std::vector<ExprPtr> values;
    ReturnStmt() : Stmt(StmtKind::Return) {}
};

struct BreakStmt    : Stmt { BreakStmt()    : Stmt(StmtKind::Break) {} };
struct ContinueStmt : Stmt { ContinueStmt() : Stmt(StmtKind::Continue) {} };

struct DoStmt : Stmt {
    Block body;
    DoStmt() : Stmt(StmtKind::Do) {}
};

struct FunctionDeclStmt : Stmt {
    std::string name;             // may be empty for anonymous
    bool        isLocal = true;
    std::shared_ptr<FunctionExpr> fn;
    FunctionDeclStmt() : Stmt(StmtKind::FunctionDecl) {}
};

struct LabelStmt : Stmt {
    std::string text;             // e.g. "-- irreducible block B3"
    LabelStmt() : Stmt(StmtKind::Label) {}
};

} // namespace ast
} // namespace insaneluau
