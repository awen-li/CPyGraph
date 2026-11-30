#pragma once

#include "analysis/cfg/control_flow_graph.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace cpygraph {

// Prove a narrow relational summary: every normal return is the unchanged
// fast-local parameter. Body effects still run; only return flow is specialized.
inline std::optional<std::size_t> unchangedReturnParameter(
    const cfg::ControlFlowGraph& cfg, const std::vector<std::string>& parameters) {
    using O = bytecode::SemanticOpcode;
    const auto& program = cfg.program();
    std::optional<std::size_t> parameter;
    for (std::size_t i = 0; i < program.size(); ++i) {
        const auto& op = program[i];
        if (op.opcode == O::Yield || op.opcode == O::Suspend) return std::nullopt;
        if (op.opcode != O::Return) continue;
        if (op.implicit_constant || i == 0 ||
            cfg.blockForInstruction(i) != cfg.blockForInstruction(i - 1)) return std::nullopt;
        const auto& input = program[i - 1];
        if (input.opcode != O::LoadLocal || input.clear_local_after_load ||
            input.lexical_access != bytecode::LexicalAccessKind::FastLocal) return std::nullopt;
        const auto found = std::find(parameters.begin(), parameters.end(), input.symbol);
        if (found == parameters.end()) return std::nullopt;
        const auto index = static_cast<std::size_t>(found - parameters.begin());
        if (parameter && *parameter != index) return std::nullopt;
        parameter = index;
    }
    if (!parameter) return std::nullopt;
    const auto& name = parameters[*parameter];
    for (const auto& op : program) {
        if (op.symbol != name && op.secondary_symbol != name) continue;
        if (op.lexical_access != bytecode::LexicalAccessKind::FastLocal ||
            op.clear_local_after_load || op.opcode == O::StoreLocal ||
            op.opcode == O::DeleteLocal || op.opcode == O::StoreLocalPair ||
            op.opcode == O::StoreLoadLocal) return std::nullopt;
    }
    return parameter;
}

}  // namespace cpygraph
