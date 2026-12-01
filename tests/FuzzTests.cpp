#include "InsaneLuau/Decompiler.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace {

// Deterministic xorshift64.
struct Rng {
    std::uint64_t s = 0x9E3779B97F4A7C15ull;
    std::uint64_t next() {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s;
    }
};

std::vector<std::uint8_t> randomBytes(Rng& rng, std::size_t len) {
    std::vector<std::uint8_t> out(len);
    for (auto& b : out) b = static_cast<std::uint8_t>(rng.next());
    return out;
}

std::vector<std::uint8_t> loadFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Feed bytes through every phase; any crash is a bug. Discard the result.
void fuzzOnce(const std::vector<std::uint8_t>& bytes) {
    insaneluau::Decompiler d;
    insaneluau::Options o;
    o.maxWallClockMs = 2'000;   // hard cap so a hang does not stall the run
    d.setOptions(o);
    (void)d.decompileBytes(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

void mutate(Rng& rng, std::vector<std::uint8_t>& b) {
    if (b.empty()) return;
    switch (rng.next() % 6) {
    case 0: b[rng.next() % b.size()] ^= static_cast<std::uint8_t>(1u << (rng.next() % 8)); break;
    case 1: b.resize(rng.next() % (b.size() + 1)); break;
    case 2: { std::size_t i = rng.next() % b.size(); b.insert(b.begin() + i, 0xFF); break; }
    case 3: { std::size_t i = rng.next() % b.size(); b.erase(b.begin() + i); break; }
    case 4: { std::size_t i = rng.next() % b.size(); b[i] = 0x00; break; }
    case 5: {
        std::size_t i = rng.next() % b.size();
        std::size_t j = rng.next() % b.size();
        std::swap(b[i], b[j]);
        break;
    }
    }
}

} // namespace

int main(int argc, char** argv) {
    std::size_t iterations = 2000;
    if (argc > 1) iterations = static_cast<std::size_t>(std::stoull(argv[1]));

    Rng rng;

    // 1. Pure random bytes (mostly rejected by the version gate).
    std::cout << "[fuzz] random " << iterations << " iterations\n";
    for (std::size_t i = 0; i < iterations; ++i) {
        auto b = randomBytes(rng, 1 + (rng.next() % 4096));
        fuzzOnce(b);
    }

    // 2. Prefix-valid bytes: version 4/tv1 header + random tail.
    std::cout << "[fuzz] versioned " << iterations << " iterations\n";
    for (std::size_t i = 0; i < iterations; ++i) {
        auto b = randomBytes(rng, rng.next() % 8192);
        b.insert(b.begin(), 0x01);   // tv1
        b.insert(b.begin(), 0x04);   // v4
        fuzzOnce(b);
    }

    // 3. Mutations of real fixtures (if provided via argv).
    if (argc > 2) {
        auto seed = loadFile(argv[2]);
        if (!seed.empty()) {
            std::cout << "[fuzz] mutations " << iterations * 4 << " iterations\n";
            for (std::size_t i = 0; i < iterations * 4; ++i) {
                auto b = seed;
                const std::size_t edits = 1 + (rng.next() % 8);
                for (std::size_t e = 0; e < edits; ++e) mutate(rng, b);
                fuzzOnce(b);
            }
        }
    }

    std::cout << "Fuzz run complete; no crash\n";
    return 0;
}
