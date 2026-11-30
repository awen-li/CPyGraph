#pragma once

#include "analysis/cfg/control_flow_graph.h"
#include "analysis/ddg/data_dependency_graph.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cpygraph::ddg {

// Port order follows the instruction transfer's consumption order. Alternatives
// at one position are distinct from repeated uses of a value at two positions.
struct DDGOperandPort {
    NodeId target{};
    EdgeKind kind{EdgeKind::Operand};
    // The first consumed operand of a normalized exception match is its class.
    bool exception_class{false};
    std::vector<NodeId> definitions;
};

enum class DDGResultRole : std::uint8_t { Operation, Secondary, Constant, Stack };

struct DDGResultPort {
    NodeId definition{};
    DDGResultRole role{DDGResultRole::Operation};
    bool exception_match_predicate{false};
    // Stack results use zero-based push order (bottom to top); other roles use zero.
    std::size_t position{};
};

struct DDGInstructionBoundary {
    // Local to the code object of results.front().definition, including in package exports.
    std::size_t instruction_index{};
    std::vector<DDGOperandPort> operands;
    std::vector<DDGResultPort> results;
    bool observed{}; // False when the entry-reachable DDG traversal never visits the instruction.
    bool complete{true}; // Operand shape stayed consistent; usable only together with observed.
    bool control_effect{true}; // Can fail a binding read, change control state, or leave the frame.
};

// A generic bridge from a DDG predicate to the two CFG outcomes of a branch.
// Node IDs are local in DDGBuildResult and remapped in package results.
struct DDGBranchBoundary {
    std::size_t instruction_index{};
    cfg::BlockId block{};
    cfg::BlockId true_target{};
    cfg::BlockId false_target{};
    std::vector<NodeId> predicate_definitions;
    bool observed{};
    bool complete{};
};

struct DDGCallBoundary {
    std::size_t instruction_index{};
    NodeId call{};
    std::vector<std::vector<NodeId>> actual_arguments;
};

struct DDGCollectionBoundary {
    std::size_t instruction_index{};
    NodeId collection{};
    // Reaching definitions in source stack order. Maps therefore preserve
    // key/value alternation, while tuples and lists preserve element order.
    std::vector<std::vector<NodeId>> elements;
};

enum class DDGAccessKind : std::uint8_t { Load, Store, Delete };
enum class DDGHeapLocationKind : std::uint8_t { Attribute, Element };

struct DDGHeapAccess {
    std::size_t instruction_index{};
    cfg::BlockId block{};
    NodeId node{};
    DDGAccessKind kind{DDGAccessKind::Load};
    DDGHeapLocationKind location{DDGHeapLocationKind::Attribute};
    std::string field;
    std::vector<NodeId> bases;
    // Subscript element accesses preserve explicit key definitions separately
    // from receivers. Collection-building stores and attributes leave it empty.
    std::vector<NodeId> keys;
};

struct DDGGlobalAccess {
    NodeId node{};
    DDGAccessKind kind{DDGAccessKind::Load};
    std::string name;
};

struct DDGExceptionBoundary {
    CodeObjectId code{};
    std::size_t source_instruction{}, target_instruction{};
    std::vector<NodeId> inputs;
    std::uint32_t stack_depth{};
    bool push_lasti{};
};

struct DDGBuildResult {
    DataDependencyGraph graph;
    std::vector<NodeId> formal_parameters;
    std::vector<NodeId> return_values;
    std::vector<DDGCallBoundary> call_boundaries;
    std::vector<DDGCollectionBoundary> collection_boundaries;
    std::vector<DDGHeapAccess> heap_accesses;
    std::vector<DDGGlobalAccess> global_accesses;
    std::vector<DDGInstructionBoundary> instruction_boundaries;
    std::vector<DDGBranchBoundary> branch_boundaries;
    std::vector<DDGExceptionBoundary> exception_boundaries;
};

class DDGBuilder {
public:
    DataDependencyGraph build(const cfg::ControlFlowGraph& cfg,
                              CodeObjectId code = 0) const;
    DDGBuildResult buildWithBoundaries(
        const cfg::ControlFlowGraph& cfg,
        CodeObjectId code,
        const std::vector<std::string>& parameter_names) const;
};

}  // namespace cpygraph::ddg
