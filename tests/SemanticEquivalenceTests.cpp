#include "InsaneLuau/Decompiler.hpp"
#include "Luau/Compiler.h"

#include "lua.h"
#include "lualib.h"

#include <cmath>
#include <cstddef>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

struct Value {
    int type = LUA_TNIL;
    double number = 0.0;
    bool boolean = false;
    std::string string;
};

bool compileSource(const std::string& source, std::string& bytecode,
                   std::string& error) {
    try {
        Luau::CompileOptions options;
        options.optimizationLevel = 1;
        options.debugLevel = 2;
        options.typeInfoLevel = 0;
        bytecode = Luau::compile(source, options);
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
    if (bytecode.empty()) {
        error = "compiler returned an empty bytecode buffer";
        return false;
    }
    if (bytecode.front() == '\0') {
        error = bytecode.substr(1);
        return false;
    }
    return true;
}

bool execute(const std::string& bytecode, std::vector<Value>& values,
             std::string& error) {
    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state) {
        error = "luaL_newstate failed";
        return false;
    }
    luaL_openlibs(state.get());
    if (luau_load(state.get(), "=semantic-equivalence", bytecode.data(),
                  bytecode.size(), 0) != 0) {
        std::size_t length = 0;
        const char* message = lua_tolstring(state.get(), -1, &length);
        error.assign(message ? message : "luau_load failed", message ? length : 15);
        return false;
    }
    if (lua_pcall(state.get(), 0, LUA_MULTRET, 0) != 0) {
        std::size_t length = 0;
        const char* message = lua_tolstring(state.get(), -1, &length);
        error.assign(message ? message : "lua_pcall failed", message ? length : 15);
        return false;
    }

    const int count = lua_gettop(state.get());
    values.reserve(static_cast<std::size_t>(count));
    for (int index = 1; index <= count; ++index) {
        Value value;
        value.type = lua_type(state.get(), index);
        switch (value.type) {
        case LUA_TNUMBER:
            value.number = lua_tonumber(state.get(), index);
            break;
        case LUA_TBOOLEAN:
            value.boolean = lua_toboolean(state.get(), index) != 0;
            break;
        case LUA_TSTRING: {
            std::size_t length = 0;
            const char* string = lua_tolstring(state.get(), index, &length);
            if (string) value.string.assign(string, length);
            break;
        }
        case LUA_TNIL:
            break;
        default:
            error = "semantic corpus only compares primitive return values";
            return false;
        }
        values.push_back(std::move(value));
    }
    return true;
}

bool equivalent(const std::vector<Value>& left, const std::vector<Value>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].type != right[index].type) return false;
        switch (left[index].type) {
        case LUA_TNUMBER:
            if (left[index].number != right[index].number &&
                !(std::isnan(left[index].number) && std::isnan(right[index].number)))
                return false;
            break;
        case LUA_TBOOLEAN:
            if (left[index].boolean != right[index].boolean) return false;
            break;
        case LUA_TSTRING:
            if (left[index].string != right[index].string) return false;
            break;
        case LUA_TNIL:
            break;
        default:
            return false;
        }
    }
    return true;
}

bool runCase(const char* name, const std::string& source) {
    std::string originalBytecode;
    std::string error;
    if (!compileSource(source, originalBytecode, error)) {
        std::cerr << "[" << name << "] source compile failed: " << error << '\n';
        return false;
    }

    insaneluau::Decompiler decompiler;
    insaneluau::Options options;
    options.semanticNaming = true;
    options.reconstructControlFlow = true;
    decompiler.setOptions(options);
    const auto reconstructed = decompiler.decompileBytes(originalBytecode);
    if (!reconstructed.success) {
        std::cerr << "[" << name << "] decompilation failed\n";
        for (const auto& diagnostic : reconstructed.diagnostics.items())
            std::cerr << "  " << diagnostic.code << ": " << diagnostic.message << '\n';
        return false;
    }

    std::string reconstructedBytecode;
    if (!compileSource(reconstructed.source, reconstructedBytecode, error)) {
        std::cerr << "[" << name << "] reconstructed source failed to compile: "
                  << error << "\n--- source ---\n" << reconstructed.source
                  << "\n--- end source ---\n";
        return false;
    }

    std::vector<Value> originalValues;
    std::vector<Value> reconstructedValues;
    if (!execute(originalBytecode, originalValues, error)) {
        std::cerr << "[" << name << "] original program failed to execute: " << error << '\n';
        return false;
    }
    if (!execute(reconstructedBytecode, reconstructedValues, error)) {
        std::cerr << "[" << name << "] reconstructed program failed to execute: " << error << '\n';
        return false;
    }
    if (!equivalent(originalValues, reconstructedValues)) {
        std::cerr << "[" << name << "] return values differ\n"
                  << "--- reconstructed source ---\n" << reconstructed.source
                  << "\n--- end source ---\n";
        return false;
    }
    std::cout << "[PASS] " << name << '\n';
    return true;
}

} // namespace

int main() {
    int failures = 0;
    failures += !runCase("nested-loops-and-mutable-closure", R"(
        local function makeCounter(start)
            local current = start
            return function(step)
                current += step
                return current
            end
        end
        local counter = makeCounter(3)
        local total = 0
        for i = 1, 4 do
            for j = 1, 2 do
                total += counter(i + j)
            end
        end
        return total, counter(5)
    )");
    failures += !runCase("multiple-returns", R"(
        local function choose(flag)
            if flag then return 4, "left", true end
            return 9, "right", false
        end
        local a, b, c = choose(true)
        local d, e, f = choose(false)
        return a + d, b .. e, c and not f
    )");
    failures += !runCase("varargs-and-open-table-constructor", R"(
        local function produce()
            return 5, 6, 7
        end
        local function sum(...)
            local values = {...}
            return values[1] + values[2] + values[3]
        end
        local values = {1, 2, produce()}
        return sum(table.unpack(values, 3, 5)), values[1] + values[5]
    )");
    failures += !runCase("fastcall-builtins-and-boolean-expressions", R"(
        local a = math.abs(-17)
        local b = string.byte("Luau", 2)
        local flag = (a > 10 and b == 117) or false
        return a + b, not (flag == false)
    )");
    failures += !runCase("short-circuit-side-effect-order", R"(
        local trace = 0
        local function mark(value)
            trace = trace * 10 + value
            return value
        end
        local skippedAnd = false and mark(1)
        local skippedOr = true or mark(2)
        local first = true and mark(3)
        local second = false or mark(4)
        return trace, skippedAnd, skippedOr, first, second
    )");
    failures += !runCase("while-repeat-break-and-continue", R"(
        local index = 0
        local total = 0
        while index < 10 do
            index += 1
            if index == 2 then continue end
            if index == 8 then break end
            total += index
        end
        local repeatCount = 0
        repeat
            repeatCount += 1
        until repeatCount >= 3
        return total, repeatCount
    )");
    failures += !runCase("numeric-and-generic-for", R"(
        local numericTotal = 0
        for index = 2, 10, 2 do
            numericTotal += index
        end
        local genericTotal = 0
        for _, value in ipairs({3, 5, 7}) do
            genericTotal += value
        end
        return numericTotal, genericTotal
    )");
    if (failures != 0) {
        std::cerr << failures << " semantic equivalence case(s) failed\n";
        return 1;
    }
    std::cout << "All semantic equivalence cases passed\n";
    return 0;
}
