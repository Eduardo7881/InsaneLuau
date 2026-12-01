#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace insaneluau {

enum class Severity : std::uint8_t {
    Info = 0,
    Warning,
    Error,
    Fatal
};

struct SourceSpan {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
};

struct Diagnostic {
    Severity    severity = Severity::Error;
    std::string code;       // e.g. "IL1001"
    std::string message;
    SourceSpan  span{};
    std::string context;    // e.g. "prototype #3", "function _G.foo"
};

class Diagnostics {
public:
    void push(Severity sev,
              std::string code,
              std::string message,
              SourceSpan span = {},
              std::string context = {})
    {
        if (sev == Severity::Error || sev == Severity::Fatal) {
            hasErrors_ = true;
        }
        items_.push_back(Diagnostic{sev,
                                    std::move(code),
                                    std::move(message),
                                    span,
                                    std::move(context)});
    }

    void info   (std::string code, std::string message)
        { push(Severity::Info,    std::move(code), std::move(message)); }
    void warning(std::string code, std::string message)
        { push(Severity::Warning, std::move(code), std::move(message)); }
    void error  (std::string code, std::string message)
        { push(Severity::Error,   std::move(code), std::move(message)); }
    void fatal  (std::string code, std::string message)
        { push(Severity::Fatal,   std::move(code), std::move(message)); }

    bool hasErrors() const noexcept { return hasErrors_; }
    bool empty()     const noexcept { return items_.empty(); }
    std::size_t size() const noexcept { return items_.size(); }

    const std::vector<Diagnostic>& items() const noexcept { return items_; }

private:
    std::vector<Diagnostic> items_;
    bool hasErrors_ = false;
};

} // namespace insaneluau
