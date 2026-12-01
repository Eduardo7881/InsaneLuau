#include "InsaneLuau/Analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace insaneluau {
namespace ir {

namespace {

constexpr std::uint32_t kUndef = 0xFFFFFFFFu;

bool dominates(std::uint32_t header, std::uint32_t node,
               const std::vector<std::uint32_t>& idom) {
    if (header == kNoBlock || node == kNoBlock) return false;
    std::uint32_t cur = node;
    std::size_t guard = 0;
    while (cur != kUndef && cur != header) {
        cur = idom[cur];
        if (++guard > idom.size()) return false;
    }
    return cur == header;
}

// DFS postorder used only for the reducibility check.
std::vector<std::uint32_t> dfsPostorder(const ControlFlowGraph& cfg) {
    const std::size_t n = cfg.blocks.size();
    std::vector<std::uint32_t> post(n, kUndef);
    if (n == 0 || cfg.entryBlock == kNoBlock) return post;

    struct Frame { std::uint32_t node; std::size_t next; };
    std::vector<Frame> stack;
    std::vector<std::uint8_t> onStack(n, 0);
    stack.push_back({cfg.entryBlock, 0});
    onStack[cfg.entryBlock] = 1;
    std::uint32_t counter = 0;
    while (!stack.empty()) {
        Frame& f = stack.back();
        const auto& s = cfg.blocks[f.node].successors;
        if (f.next < s.size()) {
            const auto v = s[f.next++];
            if (!onStack[v] && post[v] == kUndef) {
                stack.push_back({v, 0});
                onStack[v] = 1;
            }
        } else {
            post[f.node] = counter++;
            onStack[f.node] = 0;
            stack.pop_back();
        }
    }
    return post;
}

} // namespace

void findNaturalLoops(ControlFlowGraph& cfg, const DominatorInfo& dom,
                      std::vector<NaturalLoop>& out) {
    out.clear();
    const std::size_t n = cfg.blocks.size();
    if (n == 0 || dom.idom.empty()) return;

    // ---- Step 1: back edges ----------------------------------------------
    struct BackEdge { std::uint32_t header, latch; };
    std::vector<BackEdge> backEdges;
    for (std::size_t u = 0; u < n; ++u) {
        for (auto v : cfg.blocks[u].successors) {
            if (dominates(v, static_cast<std::uint32_t>(u), dom.idom))
                backEdges.push_back({v, static_cast<std::uint32_t>(u)});
        }
    }

    // ---- Step 2: reducibility (Hecht–Ullman) -----------------------------
    // A CFG is reducible iff every retreating DFS edge is a back edge.
    {
        const auto post = dfsPostorder(cfg);
        cfg.reducible = true;
        for (std::size_t u = 0; u < n && cfg.reducible; ++u) {
            if (post[u] == kUndef) continue;
            for (auto v : cfg.blocks[u].successors) {
                if (post[v] == kUndef) continue;
                if (post[v] >= post[u] &&
                    !dominates(v, static_cast<std::uint32_t>(u), dom.idom)) {
                    cfg.reducible = false;
                    break;
                }
            }
        }
    }

    // ---- Step 3: merge back edges by header ------------------------------
    std::sort(backEdges.begin(), backEdges.end(),
              [](const BackEdge& a, const BackEdge& b) {
                  return a.header < b.header ||
                         (a.header == b.header && a.latch < b.latch);
              });

    std::vector<NaturalLoop> loops;
    for (const auto& be : backEdges) {
        auto it = std::find_if(loops.begin(), loops.end(),
                               [&](const NaturalLoop& l) { return l.header == be.header; });
        NaturalLoop* loop;
        if (it == loops.end()) {
            loops.push_back(NaturalLoop{});
            loop = &loops.back();
            loop->header = be.header;
        } else {
            loop = &*it;
        }
        if (std::find(loop->latches.begin(), loop->latches.end(), be.latch) ==
            loop->latches.end()) {
            loop->latches.push_back(be.latch);
        }
    }

    // ---- Step 4: node sets via backwards reachability --------------------
    for (auto& loop : loops) {
        std::vector<std::uint8_t> inLoop(n, 0);
        inLoop[loop.header] = 1;
        std::vector<std::uint32_t> stack(loop.latches.begin(), loop.latches.end());
        while (!stack.empty()) {
            const auto node = stack.back(); stack.pop_back();
            if (inLoop[node]) continue;
            inLoop[node] = 1;
            for (auto p : cfg.blocks[node].predecessors)
                if (!inLoop[p]) stack.push_back(p);
        }
        loop.blocks.clear();
        for (std::size_t i = 0; i < n; ++i)
            if (inLoop[i]) loop.blocks.push_back(static_cast<std::uint32_t>(i));
    }

    // ---- Step 5: exits ---------------------------------------------------
    for (auto& loop : loops) {
        std::vector<std::uint8_t> inLoop(n, 0);
        for (auto b : loop.blocks) inLoop[b] = 1;
        std::vector<std::uint32_t> exits;
        for (auto b : loop.blocks) {
            for (auto s : cfg.blocks[b].successors) {
                if (!inLoop[s] &&
                    std::find(exits.begin(), exits.end(), s) == exits.end())
                    exits.push_back(s);
            }
        }
        loop.exits = std::move(exits);
    }

    // ---- Step 6: nesting -------------------------------------------------
    std::vector<std::uint32_t> idx(loops.size());
    for (std::uint32_t i = 0; i < loops.size(); ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&](std::uint32_t a, std::uint32_t b) {
        return loops[a].blocks.size() < loops[b].blocks.size();
    });

    for (auto i : idx) {
        auto& loop = loops[i];
        std::uint32_t parent = kNoLoop;
        std::size_t parentSize = SIZE_MAX;
        for (std::uint32_t j = 0; j < loops.size(); ++j) {
            if (j == i) continue;
            const auto& other = loops[j];
            if (other.blocks.size() <= loop.blocks.size()) continue;
            bool encloses = true;
            for (auto b : loop.blocks) {
                if (std::find(other.blocks.begin(), other.blocks.end(), b) ==
                    other.blocks.end()) {
                    encloses = false;
                    break;
                }
            }
            if (encloses && other.blocks.size() < parentSize) {
                parent = j;
                parentSize = other.blocks.size();
            }
        }
        loop.parent = parent;
    }

    // Depth: process largest first so parents are resolved before children.
    for (auto it = idx.rbegin(); it != idx.rend(); ++it) {
        auto& loop = loops[*it];
        loop.depth = (loop.parent == kNoLoop) ? 0 : loops[loop.parent].depth + 1;
    }

    out = std::move(loops);
}

} // namespace ir
} // namespace insaneluau
