#include "InsaneLuau/Decompiler.hpp"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {
std::vector<std::uint8_t> readFixture(const std::string& name) {
    std::ifstream in(std::string(INSANELUAU_FIXTURE_DIR) + "/" + name + ".luac", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void bench(const std::string& name, std::size_t iters) {
    auto bytes = readFixture(name);
    if (bytes.empty()) { std::cout << name << ": missing\n"; return; }
    insaneluau::Decompiler d;
    // Warm-up.
    for (int i = 0; i < 3; ++i)
        (void)d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < iters; ++i)
        (void)d.decompileBytes(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    const auto dt = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - t0).count();
    std::cout << name << ": " << (dt / 1000.0 / iters) << " ms/op ("
              << iters << " iters)\n";
}
} // namespace

int main() {
    bench("simple_arith", 2000);
    bench("call_table",   2000);
    bench("closures",     1000);
    bench("control_flow", 2000);
    bench("loops",        1000);
    bench("while_loop",   1000);
    return 0;
}
