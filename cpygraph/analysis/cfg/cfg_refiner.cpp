#include "analysis/cfg/cfg_refiner.h"

#include <algorithm>
#include <deque>
#include <iterator>
#include <set>

namespace cpygraph::cfg {
namespace {
using Names = std::set<std::string>;
using O = bytecode::SemanticOpcode;
using Access = bytecode::LexicalAccessKind;

Names intersection(const Names& left, const Names& right) {
    Names result;
    std::set_intersection(left.begin(), left.end(), right.begin(), right.end(),
                          std::inserter(result, result.end()));
    return result;
}

void transfer(Names& bound, const bytecode::SemanticInstruction& op) {
    if (op.lexical_access == Access::CellCreation) bound.insert(op.symbol);
    if (op.lexical_access != Access::FastLocal) return;
    if (op.opcode == O::StoreLocal || op.opcode == O::StoreLocalPair || op.opcode == O::StoreLoadLocal)
        bound.insert(op.symbol);
    if (op.opcode == O::StoreLocalPair) bound.insert(op.secondary_symbol);
    if (op.opcode == O::DeleteLocal || op.clear_local_after_load) bound.erase(op.symbol);
}

bool mayFail(const Names& bound, const bytecode::SemanticInstruction& op) {
    if (op.opcode != O::LoadLocal && op.opcode != O::LoadLocalPair && op.opcode != O::StoreLoadLocal)
        return false;
    if (op.lexical_access == Access::CellValue) return true;
    const bool primary = op.opcode == O::StoreLoadLocal || bound.count(op.symbol);
    const bool secondary = (op.opcode != O::LoadLocalPair && op.opcode != O::StoreLoadLocal) ||
        (op.opcode == O::StoreLoadLocal && op.symbol == op.secondary_symbol) || bound.count(op.secondary_symbol);
    return !primary || !secondary;
}

struct Exits {
    Names normal, exceptional;
    bool initialized{};
    bool operator==(const Exits& other) const {
        return initialized == other.initialized && normal == other.normal && exceptional == other.exceptional;
    }
};

class AvailabilityFlow {
public:
    AvailabilityFlow(const ControlFlowGraph& graph, const std::vector<std::string>& parameters)
        : graph_(graph), parameters_(parameters.begin(), parameters.end()), universe_(parameters_),
          incoming_(graph.blocks().size() + 1), outgoing_(incoming_.size()), exits_(incoming_.size()) {
        for (const auto& edge : graph.edges()) {
            incoming_[edge.target].push_back(edge);
            outgoing_[edge.source].push_back(edge.target);
        }
        for (const auto& op : graph.program()) {
            if (!op.symbol.empty()) universe_.insert(op.symbol);
            if (!op.secondary_symbol.empty()) universe_.insert(op.secondary_symbol);
        }
    }
    std::vector<bool> run();
private:
    const ControlFlowGraph& graph_;
    Names parameters_, universe_;
    std::vector<std::vector<Edge>> incoming_;
    std::vector<std::vector<BlockId>> outgoing_;
    std::vector<Exits> exits_;
    std::set<BlockId> reachable_;
    Names entry(BlockId block) const {
        auto bound = block == 1 ? parameters_ : universe_;
        for (const auto& edge : incoming_[block]) {
            const auto& source = exits_[edge.source];
            if (!reachable_.count(edge.source) || !source.initialized) continue;
            bound = intersection(bound, edge.kind == EdgeKind::Exception ? source.exceptional : source.normal);
        }
        return bound;
    }
    Exits exit(BlockId block) const {
        Exits result{entry(block), {}, true};
        const auto& instructions = graph_.block(block).instruction_indices;
        for (auto index : instructions) {
            if (index == instructions.back()) result.exceptional = result.normal;
            transfer(result.normal, graph_.program()[index]);
        }
        // A protected block ends at its raising operation. A partial packed
        // write may have happened; neither outcome proves it on the handler edge.
        result.exceptional = intersection(result.exceptional, result.normal);
        return result;
    }
};

std::vector<bool> AvailabilityFlow::run() {
    std::deque<BlockId> pending{1};
    while (!pending.empty()) {
        const auto block = pending.front(); pending.pop_front();
        if (!reachable_.insert(block).second) continue;
        for (auto next : outgoing_[block]) pending.push_back(next);
    }
    pending.assign(reachable_.begin(), reachable_.end());
    auto queued = reachable_;
    while (!pending.empty()) {
        const auto block = pending.front(); pending.pop_front(); queued.erase(block);
        auto next = exit(block);
        if (exits_[block] == next) continue;
        exits_[block] = std::move(next);
        for (auto successor : outgoing_[block])
            if (queued.insert(successor).second) pending.push_back(successor);
    }
    std::vector<bool> failures(graph_.program().size(), true);
    for (auto block : reachable_) {
        auto bound = entry(block);
        for (auto index : graph_.block(block).instruction_indices) {
            failures[index] = mayFail(bound, graph_.program()[index]);
            transfer(bound, graph_.program()[index]);
        }
    }
    return failures;
}
} // namespace

std::vector<bool> BindingAnalysis::mayFail(const ControlFlowGraph& graph,
                                          const std::vector<std::string>& parameters) const {
    return graph.blocks().empty() ? std::vector<bool>{} : AvailabilityFlow(graph, parameters).run();
}

ControlFlowGraph CFGRefiner::refine(const ControlFlowGraph& graph,
                                  const std::vector<std::string>& initially_assigned) const {
    const auto failures = BindingAnalysis().mayFail(graph, initially_assigned);
    std::vector<Edge> edges;
    edges.reserve(graph.edges().size());
    for (const auto& edge : graph.edges()) {
        const auto index = graph.block(edge.source).instruction_indices.back();
        const auto& last = graph.program()[index];
        if (edge.kind != EdgeKind::Exception || last.opcode != O::LoadLocal ||
            last.clear_local_after_load || failures[index]) edges.push_back(edge);
    }
    return ControlFlowGraph(graph.program(), graph.blocks(), std::move(edges));
}
} // namespace cpygraph::cfg
