#pragma once

#include "analysis/cfg/control_flow_graph.h"

#include <optional>

namespace cpygraph {

// Find a same-block store through the same unchanged fast-local receiver.
// Calls, shuffles, reassignment, and ambiguous stores stop the proof. The
// caller must separately establish ordinary instance-field semantics.
inline std::optional<std::size_t> precedingFieldStore(
    const cfg::ControlFlowGraph& cfg, std::size_t read) {
    using O = bytecode::SemanticOpcode;
    const auto& ops = cfg.program();
    if (read == 0 || read >= ops.size())
        return std::nullopt;
    const auto& base = ops[read - 1];
    if (base.opcode != O::LoadLocal || base.clear_local_after_load ||
        base.lexical_access != bytecode::LexicalAccessKind::FastLocal) return std::nullopt;
    const auto block = cfg.blockForInstruction(read);
    for (auto i = read - 1; i > 0;) {
        --i;
        if (cfg.blockForInstruction(i) != block) break;
        const auto& op = ops[i];
        if (op.opcode == O::StoreAttribute) {
            if (i && cfg.blockForInstruction(i - 1) == block &&
                op.symbol == ops[read].symbol && ops[i - 1].opcode == O::LoadLocal &&
                ops[i - 1].lexical_access == bytecode::LexicalAccessKind::FastLocal &&
                !ops[i - 1].clear_local_after_load && ops[i - 1].symbol == base.symbol)
                return i;
            break;
        }
        if (op.opcode == O::LoadConst || op.opcode == O::LoadGlobal || op.opcode == O::Nop)
            continue;
        if ((op.opcode == O::LoadLocal || op.opcode == O::StoreLocal) &&
            op.lexical_access == bytecode::LexicalAccessKind::FastLocal &&
            !op.clear_local_after_load &&
            (op.opcode != O::StoreLocal || op.symbol != base.symbol)) continue;
        break;
    }
    return std::nullopt;
}


}  // namespace cpygraph
