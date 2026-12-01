#include "InsaneLuau/Analysis.hpp"

#include <cstdint>
#include <vector>

namespace insaneluau {
namespace ir {

namespace {

constexpr std::uint32_t kUndef = 0xFFFFFFFFu;

// Iterative postorder. postorder[b] is the block's postorder number; the
// entry receives the highest number (visited last). Nodes unreachable from
// the entry keep kUndef.
void computePostorder(const std::vector<std::vector<std::uint32_t>>& succ,
                      std::uint32_t entry,
                      std::vector<std::uint32_t>& postorder,
                      std::vector<std::uint32_t>& order) {
    const std::size_t n = succ.size();
    postorder.assign(n, kUndef);
    order.clear();
    order.reserve(n);
    if (n == 0 || entry >= n) return;

    struct Frame { std::uint32_t node; std::size_t next; };
    std::vector<Frame> stack;
    std::vector<std::uint8_t> onStack(n, 0);

    stack.push_back({entry, 0});
    onStack[entry] = 1;

    std::uint32_t counter = 0;
    while (!stack.empty()) {
        Frame& f = stack.back();
        const auto& s = succ[f.node];
        if (f.next < s.size()) {
            const std::uint32_t v = s[f.next++];
            if (!onStack[v] && postorder[v] == kUndef) {
                stack.push_back({v, 0});
                onStack[v] = 1;
            }
        } else {
            postorder[f.node] = counter++;
            order.push_back(f.node);
            onStack[f.node] = 0;
            stack.pop_back();
        }
    }
}

// Cooper–Harvey–Kennedy intersect: climb the node with the smaller postorder
// number (i.e. the one further from the entry).
std::uint32_t intersect(std::uint32_t b1, std::uint32_t b2,
                        const std::vector<std::uint32_t>& postorder,
                        const std::vector<std::uint32_t>& idom) {
    std::size_t guard = 0;
    const std::size_t limit = idom.size() + 1;
    while (b1 != b2) {
        while (postorder[b1] < postorder[b2]) b1 = idom[b1];
        while (postorder[b2] < postorder[b1]) b2 = idom[b2];
        if (++guard > limit) return kUndef;
    }
    return b1;
}

// CHK iterative dominators on an explicit successor/predecessor graph.
void computeIdomOnGraph(const std::vector<std::vector<std::uint32_t>>& succ,
                        const std::vector<std::vector<std::uint32_t>>& pred,
                        std::uint32_t entry,
                        std::vector<std::uint32_t>& idom) {
    const std::size_t n = succ.size();
    idom.assign(n, kUndef);
    if (n == 0 || entry >= n) return;

    std::vector<std::uint32_t> postorder;
    std::vector<std::uint32_t> order;
    computePostorder(succ, entry, postorder, order);

    idom[entry] = entry;

    bool changed = true;
    while (changed) {
        changed = false;
        // Reverse postorder, skipping the entry.
        for (std::size_t i = order.size(); i-- > 0;) {
            const std::uint32_t b = order[i];
            if (b == entry) continue;

            std::uint32_t newIdom = kUndef;
            for (auto p : pred[b]) {
                if (idom[p] == kUndef) continue;
                newIdom = (newIdom == kUndef)
                              ? p
                              : intersect(p, newIdom, postorder, idom);
                if (newIdom == kUndef) break;
            }
            if (newIdom != kUndef && idom[b] != newIdom) {
                idom[b] = newIdom;
                changed = true;
            }
        }
    }
}

} // namespace

void computeDominators(ControlFlowGraph& cfg, DominatorInfo& out) {
    out = DominatorInfo{};

    const std::size_t n = cfg.blocks.size();
    if (n == 0 || cfg.entryBlock == kNoBlock) return;

    std::vector<std::vector<std::uint32_t>> succ(n), pred(n);
    for (std::size_t i = 0; i < n; ++i) {
        succ[i] = cfg.blocks[i].successors;
        pred[i] = cfg.blocks[i].predecessors;
    }

    computeIdomOnGraph(succ, pred, cfg.entryBlock, out.idom);

    // ---- Post-dominators -------------------------------------------------
    // Add a virtual exit index n. Reverse edges; every block with no
    // successors gets an edge from the virtual exit in the reversed graph.
    const std::uint32_t virtualExit = static_cast<std::uint32_t>(n);

    std::vector<std::vector<std::uint32_t>> rsucc(n + 1), rpred(n + 1);
    for (std::size_t i = 0; i < n; ++i)
        for (auto s : cfg.blocks[i].successors)
            rpred[s].push_back(static_cast<std::uint32_t>(i));
    for (std::size_t i = 0; i < n; ++i)
        if (cfg.blocks[i].successors.empty())
            rpred[virtualExit].push_back(static_cast<std::uint32_t>(i));
    for (std::size_t i = 0; i <= n; ++i)
        for (auto p : rpred[i]) rsucc[p].push_back(static_cast<std::uint32_t>(i));

    std::vector<std::uint32_t> postIdom;
    computeIdomOnGraph(rsucc, rpred, virtualExit, postIdom);

    out.postIdom.assign(n, kNoBlock);
    out.hasPostDominators = true;
    for (std::size_t i = 0; i < n; ++i) {
        if (postIdom[i] != kUndef && postIdom[i] != virtualExit)
            out.postIdom[i] = postIdom[i];
        else
            out.postIdom[i] = kNoBlock;
    }
}

} // namespace ir
} // namespace insaneluau
