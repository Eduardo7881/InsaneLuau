#include "InsaneLuau/Naming.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_set>

namespace insaneluau {
namespace naming {

namespace {

const std::unordered_set<std::string>& keywords() {
    static const std::unordered_set<std::string> k{
        "and","break","do","else","elseif","end","false","for","function",
        "if","in","local","nil","not","or","repeat","return","then","true",
        "until","while","continue","type","export","typeof"
    };
    return k;
}

const std::vector<std::string>& neutralPool() {
    static const std::vector<std::string> k{
        "value","result","object","argument","callback","index","count",
        "name","item","data","source","target","input","output","params",
        "options","handle","entry","element","node","container","root",
        "current","previous","next","first","last","parent","child"
    };
    return k;
}


} // namespace

bool isValidIdentifier(const std::string& s) {
    if (s.empty()) return false;
    if (std::isdigit(static_cast<unsigned char>(s[0]))) return false;
    for (char c : s) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    }
    return keywords().count(s) == 0;
}

std::string sanitizeIdentifier(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
            out.push_back(c);
        else if (out.empty() || out.back() != '_')
            out.push_back('_');
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0])))
        out = "v_" + out;
    while (!out.empty() && out.back() == '_') out.pop_back();
    // A string made entirely of punctuation (or only underscores) can be
    // reduced to an empty identifier by the trailing-underscore cleanup.
    if (out.empty()) out = "value";
    if (keywords().count(out)) out += "_";
    return out;
}

std::string toCamelCase(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool upper = false;
    bool first = true;
    for (char c : s) {
        if (c == '_' || c == '-' || c == ' ' || c == '.') {
            upper = !first;
            continue;
        }
        if (first) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            first = false;
        } else if (upper) {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            upper = false;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

void NamingContext::loadDebugNames(const bytecode::Prototype& proto,
                                   const bytecode::Chunk&    chunk) {
    if (!proto.debug.present) return;

    // Preserve the first lifetime for each register. A register may be reused
    // for several locals in bytecode, but this compact naming map intentionally
    // selects the earliest debug name instead of letting later entries win.
    for (const auto& lv : proto.debug.locals) {
        if (lv.nameIndex >= chunk.strings.size()) continue;
        const std::string& n = chunk.strings[lv.nameIndex];
        if (!isValidIdentifier(n)) continue;

        std::string assigned = n;
        if (usedNames_.count(assigned)) assigned = uniquify(assigned);
        else usedNames_.insert(assigned);

        const std::uint64_t key =
            (static_cast<std::uint64_t>(lv.reg) << 32) | lv.startpc;
        localLifetimeNames_[key] = assigned;
        if (!regToName_.count(lv.reg))
            regToName_[lv.reg] = assigned;
    }

    for (std::size_t i = 0; i < proto.debug.upvalues.size(); ++i) {
        const auto& uv = proto.debug.upvalues[i];
        if (uv.nameIndex >= chunk.strings.size()) continue;
        const std::string& n = chunk.strings[uv.nameIndex];
        if (!isValidIdentifier(n)) continue;
        upvalueNames_[static_cast<std::uint32_t>(i)] = n;
        usedNames_.insert(n);
    }
}

std::string NamingContext::uniquify(const std::string& base) {
    std::string s = base.empty() ? pickNeutral() : base;
    if (!isValidIdentifier(s)) s = sanitizeIdentifier(s);
    if (usedNames_.insert(s).second) return s;
    int& n = counters_[s];
    while (true) {
        ++n;
        std::string candidate = s + std::to_string(n);
        if (usedNames_.insert(candidate).second) return candidate;
    }
}

std::string NamingContext::pickNeutral() {
    const auto& pool = neutralPool();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        if (!usedNames_.count(pool[i])) return pool[i];
    }
    std::string s = "value" + std::to_string(++neutralCounter_);
    return s;
}

std::string NamingContext::reserve(const std::string& base) {
    return uniquify(base);
}

std::string NamingContext::suggestForRegister(std::uint32_t reg,
                                              const std::string& hint) {
    auto it = regToName_.find(reg);
    if (it != regToName_.end()) {
        // Already known (from debug info or a prior suggestion).
        return it->second;
    }

    std::string candidate;
    if (!hint.empty()) {
        candidate = sanitizeIdentifier(toCamelCase(hint));
    } else {
        candidate = pickNeutral();
    }

    // If the hint turns out to collide, uniquify.
    std::string assigned = uniquify(candidate);
    regToName_[reg] = assigned;
    return assigned;
}

std::string NamingContext::suggestForParameter(std::uint32_t reg) {
    auto it = regToName_.find(reg);
    if (it != regToName_.end()) return it->second;
    std::string n = uniquify("argument");
    regToName_[reg] = n;
    return n;
}

std::string NamingContext::suggestForUpvalue(std::uint32_t index,
                                              const std::string& hint) {
    auto it = upvalueNames_.find(index);
    if (it != upvalueNames_.end()) return it->second;

    // A parent closure's CAPTURE operand can provide stronger evidence than
    // the generic "upvalue" fallback. Debug names are loaded first and always
    // win; inferred names are only used when the child has no debug metadata.
    const std::string base = hint.empty()
        ? std::string("upvalue")
        : sanitizeIdentifier(toCamelCase(hint));
    std::string n = uniquify(base);
    upvalueNames_[index] = n;
    return n;
}

std::string NamingContext::suggestForLoopIndex() {
    static const char* names[] = {"i", "j", "k", "l"};
    while (loopIndexCounter_ < 4) {
        const std::string n = names[loopIndexCounter_++];
        if (usedNames_.insert(n).second) return n;
    }
    return uniquify("i");
}

void NamingContext::suggestForGenericFor(std::string& key, std::string& value) {
    key   = uniquify("key");
    value = uniquify("value");
}

const std::string& NamingContext::registerName(std::uint32_t reg) const {
    static const std::string empty;
    auto it = regToName_.find(reg);
    return it == regToName_.end() ? empty : it->second;
}

const std::string& NamingContext::debugLocalName(std::uint32_t reg,
                                                 std::uint32_t startpc) const {
    static const std::string empty;
    const std::uint64_t key =
        (static_cast<std::uint64_t>(reg) << 32) | startpc;
    auto it = localLifetimeNames_.find(key);
    return it == localLifetimeNames_.end() ? empty : it->second;
}

} // namespace naming
} // namespace insaneluau
