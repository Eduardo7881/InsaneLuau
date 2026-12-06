#pragma once

#include "Bytecode.hpp"
#include "IR.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace insaneluau {
namespace naming {

class NamingContext {
public:
    NamingContext() = default;

    // Seed debug names from the prototype. Must be called before any
    // suggest() call. Uses proto.debug.locals matched by register.
    void loadDebugNames(const bytecode::Prototype& proto,
                        const bytecode::Chunk&    chunk);

    // Suggest a name for a given register. `hint` is a preferred base name
    // derived from usage (e.g. method called on the register, or the key
    // expression it is assigned from). Returns a scope-unique identifier.
    std::string suggestForRegister(std::uint32_t reg,
                                   const std::string& hint = {});

    // Suggest a parameter name (register < numParams).
    std::string suggestForParameter(std::uint32_t reg);

    // Suggest a name for an upvalue.
    std::string suggestForUpvalue(std::uint32_t index,
                                  const std::string& hint = {});

    // Suggest a loop variable name (numeric for).
    std::string suggestForLoopIndex();

    // Suggest generic-for variable names (in pairs: key, value).
    void suggestForGenericFor(std::string& key, std::string& value);

    // Reserve a name globally in this context. Appends a numeric suffix on
    // collision. Safe to call for user-chosen names.
    std::string reserve(const std::string& base);

    // The name assigned to a register, if any (may be empty).
    const std::string& registerName(std::uint32_t reg) const;
    const std::string& debugLocalName(std::uint32_t reg, std::uint32_t startpc) const;

private:
    std::unordered_map<std::uint32_t, std::string> regToName_;
    std::unordered_map<std::uint64_t, std::string> localLifetimeNames_;
    std::unordered_map<std::uint32_t, std::string> upvalueNames_;
    std::unordered_set<std::string>                usedNames_;
    std::unordered_map<std::string, int>           counters_;

    std::string uniquify(const std::string& base);
    std::string pickNeutral();

    int loopIndexCounter_ = 0;
    int neutralCounter_   = 0;
};

// Sanitize a string into a valid Luau identifier (alphanumeric + underscore,
// non-empty, not a keyword).
bool        isValidIdentifier(const std::string& s);
std::string sanitizeIdentifier(const std::string& s);
std::string toCamelCase(const std::string& s);

} // namespace naming
} // namespace insaneluau
