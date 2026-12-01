#include "InsaneLuau/Decompiler.hpp"

#include <cstdint>
#include <cstddef>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.maxWallClockMs      = 1'000;
    o.maxInputBytes       = 1u << 20;     // 1 MiB cap during fuzz
    o.maxEmittedSourceBytes = 1u << 22;   // 4 MiB
    d.setOptions(o);
    (void)d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(data), size));
    return 0;
}
