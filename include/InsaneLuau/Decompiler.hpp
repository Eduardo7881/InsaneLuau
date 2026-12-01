#pragma once

#include <string>
#include <string_view>

#include "Options.hpp"
#include "Result.hpp"

namespace insaneluau {

class Decompiler {
public:
    Decompiler() = default;
    ~Decompiler() = default;

    Decompiler(Decompiler&&) noexcept = default;
    Decompiler& operator=(Decompiler&&) noexcept = default;
    Decompiler(const Decompiler&) = delete;
    Decompiler& operator=(const Decompiler&) = delete;

    void setOptions(Options options);
    const Options& options() const noexcept;

    Result decompileBytes(std::string_view bytes);
    Result decompileFile(const std::string& path);

private:
    Options options_{};
};

} // namespace insaneluau
