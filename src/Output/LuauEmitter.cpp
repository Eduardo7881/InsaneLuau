#include "InsaneLuau/AST.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <system_error>

namespace insaneluau {
namespace output {

namespace {

int precedence(const ast::BinaryExpr& b) {
    switch (b.op) {
    case ast::BinOp::Or:     return 1;
    case ast::BinOp::And:    return 2;
    case ast::BinOp::Eq:
    case ast::BinOp::Ne:
    case ast::BinOp::Lt:
    case ast::BinOp::Le:
    case ast::BinOp::Gt:
    case ast::BinOp::Ge:     return 3;
    case ast::BinOp::Concat: return 4;
    case ast::BinOp::Add:
    case ast::BinOp::Sub:    return 5;
    case ast::BinOp::Mul:
    case ast::BinOp::Div:
    case ast::BinOp::Mod:
    case ast::BinOp::IDiv:   return 6;
    case ast::BinOp::Pow:    return 8;
    }
    return 9;
}

const char* binOpString(ast::BinOp op) {
    switch (op) {
    case ast::BinOp::Add: return "+";
    case ast::BinOp::Sub: return "-";
    case ast::BinOp::Mul: return "*";
    case ast::BinOp::Div: return "/";
    case ast::BinOp::Mod: return "%";
    case ast::BinOp::Pow: return "^";
    case ast::BinOp::IDiv: return "//";
    case ast::BinOp::Concat: return "..";
    case ast::BinOp::Eq: return "==";
    case ast::BinOp::Ne: return "~=";
    case ast::BinOp::Lt: return "<";
    case ast::BinOp::Le: return "<=";
    case ast::BinOp::Gt: return ">";
    case ast::BinOp::Ge: return ">=";
    case ast::BinOp::And: return "and";
    case ast::BinOp::Or: return "or";
    }
    return "?";
}

std::string escapeString(const std::string& s) {
    std::ostringstream os;
    os << '"';
    for (unsigned char c : s) {
        switch (c) {
        case '\\': os << "\\\\"; break;
        case '"':  os << "\\\""; break;
        case '\n': os << "\\n"; break;
        case '\r': os << "\\r"; break;
        case '\t': os << "\\t"; break;
        case '\a': os << "\\a"; break;
        case '\b': os << "\\b"; break;
        case '\f': os << "\\f"; break;
        case '\v': os << "\\v"; break;
        default:
            if (c < 32 || c == 127) {
                os << '\\' << std::setw(3) << std::setfill('0')
                   << static_cast<unsigned int>(c) << std::setfill(' ');
            } else {
                os << static_cast<char>(c);
            }
        }
    }
    os << '"';
    return os.str();
}

bool isIdentifier(const std::string& value) {
    if (value.empty() || !(std::isalpha(static_cast<unsigned char>(value[0])) || value[0] == '_'))
        return false;
    for (char c : value) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    }
    static const char* reserved[] = {
        "and", "break", "do", "else", "elseif", "end", "false", "for",
        "function", "if", "in", "local", "nil", "not", "or", "repeat",
        "return", "then", "true", "until", "while", "continue"
    };
    for (const char* word : reserved) if (value == word) return false;
    return true;
}

std::string formatNumber(double v) {
    if (std::isnan(v))       return "0/0";
    if (std::isinf(v))       return v < 0 ? "-math.huge" : "math.huge";
    if (v == 0.0)            return std::signbit(v) ? "-0" : "0";

    // Keep integer literals compact, but check the range before converting
    // to avoid an out-of-range floating-point-to-integer conversion.
    if (std::trunc(v) == v && std::fabs(v) <= 9.0e15) {
        return std::to_string(static_cast<long long>(v));
    }

    // The no-precision overload emits the shortest decimal that round-trips
    // to the same double. This avoids artifacts such as 3.1400000000000001.
    std::array<char, 128> buffer{};
    const auto result = std::to_chars(
        buffer.data(), buffer.data() + buffer.size(), v,
        std::chars_format::general);
    if (result.ec == std::errc{})
        return std::string(buffer.data(), result.ptr);

    // Defensive fallback for standard libraries without floating to_chars.
    std::ostringstream os;
    os << std::setprecision(std::numeric_limits<double>::max_digits10) << v;
    return os.str();
}

void emitExpr(std::ostringstream& os, const ast::ExprPtr& e,
              int parentPrec = 0, int indent = 0);

void emitBlock(std::ostringstream& os, const ast::Block& block, int indent) {
    for (const auto& st : block) {
        const std::string pad(static_cast<std::size_t>(indent) * 4, ' ');
        if (st->kind == ast::StmtKind::Label) {
            const auto& l = static_cast<const ast::LabelStmt&>(*st);
            os << pad << l.text << "\n";
            continue;
        }
        switch (st->kind) {
        case ast::StmtKind::LocalAssign: {
            const auto& la = static_cast<const ast::LocalAssignStmt&>(*st);
            os << pad << "local ";
            for (std::size_t i = 0; i < la.names.size(); ++i) {
                if (i) os << ", ";
                os << la.names[i];
            }
            if (!la.values.empty()) {
                os << " = ";
                for (std::size_t i = 0; i < la.values.size(); ++i) {
                    if (i) os << ", ";
                    emitExpr(os, la.values[i], 0, indent);
                }
            }
            os << "\n";
            break;
        }
        case ast::StmtKind::Assign: {
            const auto& a = static_cast<const ast::AssignStmt&>(*st);
            for (std::size_t i = 0; i < a.targets.size(); ++i) {
                if (i) os << ", ";
                emitExpr(os, a.targets[i], 0, indent);
            }
            os << " = ";
            for (std::size_t i = 0; i < a.values.size(); ++i) {
                if (i) os << ", ";
                emitExpr(os, a.values[i], 0, indent);
            }
            os << "\n";
            break;
        }
        case ast::StmtKind::CallStmt: {
            const auto& c = static_cast<const ast::CallStmt&>(*st);
            os << pad;
            emitExpr(os, c.call, 0, indent);
            os << "\n";
            break;
        }
        case ast::StmtKind::Return: {
            const auto& r = static_cast<const ast::ReturnStmt&>(*st);
            os << pad << "return";
            if (!r.values.empty()) {
                os << " ";
                for (std::size_t i = 0; i < r.values.size(); ++i) {
                    if (i) os << ", ";
                    emitExpr(os, r.values[i], 0, indent);
                }
            }
            os << "\n";
            break;
        }
        case ast::StmtKind::Break:
            os << pad << "break\n";
            break;
        case ast::StmtKind::Continue:
            os << pad << "continue\n";
            break;
        case ast::StmtKind::Do: {
            const auto& d = static_cast<const ast::DoStmt&>(*st);
            os << pad << "do\n";
            emitBlock(os, d.body, indent + 1);
            os << pad << "end\n";
            break;
        }
        case ast::StmtKind::While: {
            const auto& w = static_cast<const ast::WhileStmt&>(*st);
            os << pad << "while ";
            emitExpr(os, w.condition, 0, indent);
            os << " do\n";
            emitBlock(os, w.body, indent + 1);
            os << pad << "end\n";
            break;
        }
        case ast::StmtKind::Repeat: {
            const auto& r = static_cast<const ast::RepeatStmt&>(*st);
            os << pad << "repeat\n";
            emitBlock(os, r.body, indent + 1);
            os << pad << "until ";
            emitExpr(os, r.condition, 0, indent);
            os << "\n";
            break;
        }
        case ast::StmtKind::NumericFor: {
            const auto& f = static_cast<const ast::NumericForStmt&>(*st);
            os << pad << "for " << f.var << " = ";
            emitExpr(os, f.init, 0, indent);
            os << ", ";
            emitExpr(os, f.limit, 0, indent);
            if (f.step && !(f.step->kind == ast::ExprKind::Number &&
                            static_cast<const ast::NumberExpr&>(*f.step).value == 1.0)) {
                os << ", ";
                emitExpr(os, f.step, 0, indent);
            }
            os << " do\n";
            emitBlock(os, f.body, indent + 1);
            os << pad << "end\n";
            break;
        }
        case ast::StmtKind::GenericFor: {
            const auto& f = static_cast<const ast::GenericForStmt&>(*st);
            os << pad << "for ";
            for (std::size_t i = 0; i < f.vars.size(); ++i) {
                if (i) os << ", ";
                os << f.vars[i];
            }
            os << " in ";
            for (std::size_t i = 0; i < f.exprs.size(); ++i) {
                if (i) os << ", ";
                emitExpr(os, f.exprs[i], 0, indent);
            }
            os << " do\n";
            emitBlock(os, f.body, indent + 1);
            os << pad << "end\n";
            break;
        }
        case ast::StmtKind::If: {
            const auto& f = static_cast<const ast::IfStmt&>(*st);
            bool first = true;
            for (const auto& br : f.branches) {
                os << pad << (first ? "if " : "elseif ");
                emitExpr(os, br.first, 0, indent);
                os << " then\n";
                emitBlock(os, br.second, indent + 1);
                first = false;
            }
            if (f.hasElse) {
                os << pad << "else\n";
                emitBlock(os, f.elseBody, indent + 1);
            }
            os << pad << "end\n";
            break;
        }
        case ast::StmtKind::FunctionDecl: {
            const auto& f = static_cast<const ast::FunctionDeclStmt&>(*st);
            os << pad;
            if (f.isLocal) os << "local ";
            os << "function ";
            if (!f.name.empty()) os << f.name;
            os << "(";
            if (f.fn) {
                for (std::size_t i = 0; i < f.fn->params.size(); ++i) {
                    if (i) os << ", ";
                    os << f.fn->params[i];
                }
                if (f.fn->vararg) {
                    if (!f.fn->params.empty()) os << ", ";
                    os << "...";
                }
            }
            os << ")\n";
            if (f.fn) emitBlock(os, f.fn->body, indent + 1);
            os << pad << "end\n";
            break;
        }
        default:
            break;
        }
    }
}

void emitExpr(std::ostringstream& os, const ast::ExprPtr& e,
              int parentPrec, int indent) {
    if (!e) { os << "nil"; return; }
    switch (e->kind) {
    case ast::ExprKind::Nil:    os << "nil"; break;
    case ast::ExprKind::Bool:   os << (static_cast<const ast::BoolExpr&>(*e).value ? "true" : "false"); break;
    case ast::ExprKind::Number: os << formatNumber(static_cast<const ast::NumberExpr&>(*e).value); break;
    case ast::ExprKind::String: os << escapeString(static_cast<const ast::StringExpr&>(*e).value); break;
    case ast::ExprKind::Vararg: os << "..."; break;
    case ast::ExprKind::Local:  os << static_cast<const ast::LocalExpr&>(*e).name; break;
    case ast::ExprKind::Upvalue:os << static_cast<const ast::UpvalueExpr&>(*e).name; break;
    case ast::ExprKind::Global: os << static_cast<const ast::GlobalExpr&>(*e).name; break;
    case ast::ExprKind::Index: {
        const auto& i = static_cast<const ast::IndexExpr&>(*e);
        emitExpr(os, i.table, 9, indent);
        if (i.key && i.key->kind == ast::ExprKind::String) {
            const auto& name = static_cast<const ast::StringExpr&>(*i.key).value;
            if (isIdentifier(name)) {
                os << '.' << name;
                break;
            }
        }
        os << '[';
        emitExpr(os, i.key, 0, indent);
        os << ']';
        break;
    }
    case ast::ExprKind::Call: {
        const auto& c = static_cast<const ast::CallExpr&>(*e);
        emitExpr(os, c.callee, 9, indent);
        os << '(';
        for (std::size_t i = 0; i < c.args.size(); ++i) {
            if (i) os << ", ";
            emitExpr(os, c.args[i], 0, indent);
        }
        os << ')';
        break;
    }
    case ast::ExprKind::MethodCall: {
        const auto& m = static_cast<const ast::MethodCallExpr&>(*e);
        emitExpr(os, m.self, 9, indent);
        os << ':' << m.method << '(';
        for (std::size_t i = 0; i < m.args.size(); ++i) {
            if (i) os << ", ";
            emitExpr(os, m.args[i], 0, indent);
        }
        os << ')';
        break;
    }
    case ast::ExprKind::Binary: {
        const auto& b = static_cast<const ast::BinaryExpr&>(*e);
        const int prec = precedence(b);
        const bool paren = prec < parentPrec;
        if (paren) os << '(';
        emitExpr(os, b.lhs, prec, indent);
        os << ' ' << binOpString(b.op) << ' ';
        emitExpr(os, b.rhs, prec + 1, indent);
        if (paren) os << ')';
        break;
    }
    case ast::ExprKind::Unary: {
        const auto& u = static_cast<const ast::UnaryExpr&>(*e);
        if (u.op == ast::UnOp::Not) os << "not ";
        else if (u.op == ast::UnOp::Neg) os << '-';
        else if (u.op == ast::UnOp::Len) os << '#';
        emitExpr(os, u.operand, 9, indent);
        break;
    }
    case ast::ExprKind::Table: {
        const auto& t = static_cast<const ast::TableExpr&>(*e);
        os << '{';
        for (std::size_t i = 0; i < t.fields.size(); ++i) {
            if (i) os << ", ";
            const auto& field = t.fields[i];
            if (!field.arrayLike && field.key) {
                if (field.key->kind == ast::ExprKind::String &&
                    isIdentifier(static_cast<const ast::StringExpr&>(*field.key).value)) {
                    os << static_cast<const ast::StringExpr&>(*field.key).value << " = ";
                } else {
                    os << '[';
                    emitExpr(os, field.key, 0, indent);
                    os << "] = ";
                }
            }
            emitExpr(os, field.value, 0, indent);
        }
        os << '}';
        break;
    }
    case ast::ExprKind::Function: {
        const auto& f = static_cast<const ast::FunctionExpr&>(*e);
        const bool needsParens = parentPrec >= 9;
        const std::string pad(static_cast<std::size_t>(indent) * 4, ' ');
        if (needsParens) os << '(';
        os << "function(";
        for (std::size_t i = 0; i < f.params.size(); ++i) {
            if (i) os << ", ";
            os << f.params[i];
        }
        if (f.vararg) { if (!f.params.empty()) os << ", "; os << "..."; }
        os << ")\n";
        emitBlock(os, f.body, indent + 1);
        os << pad << "end";
        if (needsParens) os << ')';
        break;
    }
    }
}

} // namespace

std::string emitLuau(const ast::Block& main) {
    std::ostringstream os;
    emitBlock(os, main, 0);
    return os.str();
}

} // namespace output
} // namespace insaneluau
