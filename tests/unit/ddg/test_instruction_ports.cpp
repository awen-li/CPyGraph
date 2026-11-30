#include "api/cfg.h"
#include "api/ddg.h"
#include "api/package.h"
#include "test_support.h"

#include <map>
#include <set>

using Instruction = cpygraph::bytecode::SemanticInstruction;
using Opcode = cpygraph::bytecode::SemanticOpcode;
using SemanticProgram = cpygraph::bytecode::SemanticProgram;
using Definition = cpygraph::ddg::NodeId;
using Edge = cpygraph::ddg::EdgeKind;
using ResultRole = cpygraph::ddg::DDGResultRole;

// Keep assertions active in release builds and print the failing expression.
#define CHECK(...) require((__VA_ARGS__), #__VA_ARGS__)

namespace {
Instruction op(std::uint32_t offset, Opcode opcode, const std::string& symbol = {},
               std::optional<std::uint32_t> target = {}, bool jump_on_true = false) {
    Instruction result;
    result.offset = offset;
    result.opcode = opcode;
    result.symbol = symbol;
    result.jump_target = target;
    result.jump_on_true = jump_on_true;
    return result;
}

auto build(SemanticProgram code) {
    return cpygraph::ddg::DDGBuilder{}.buildWithBoundaries(
        cpygraph::cfg::CFGBuilder{}.build(std::move(code)), 1, {});
}

Definition primary(const cpygraph::ddg::DDGBuildResult& graph, std::size_t index) {
    return graph.instruction_boundaries.at(index).results.front().definition;
}

void controlEffects() {
    const auto graph = build({op(0, Opcode::LoadConst), op(2, Opcode::StoreLocal, "item"),
        op(4, Opcode::LoadLocal, "item"), op(6, Opcode::Pop), op(8, Opcode::DeleteLocal, "item"),
        op(10, Opcode::LoadLocal, "item"), op(12, Opcode::Return)});
    CHECK(!graph.instruction_boundaries[2].control_effect);
    CHECK(graph.instruction_boundaries[5].control_effect);
    CHECK(graph.instruction_boundaries[6].control_effect);
    for (auto kind : {cpygraph::bytecode::ExceptionStateOperation::Enter,
                      cpygraph::bytecode::ExceptionStateOperation::Restore}) {
        auto effect = op(0, Opcode::Generic);
        effect.exception_state_operation = kind;
        auto finish = op(2, Opcode::Return);
        finish.implicit_constant = true;
        CHECK(build({effect, finish}).instruction_boundaries.front().control_effect);
    }
}

void operandPositions() {
    auto binary = op(4, Opcode::Generic);
    binary.stack_input_count = 2;
    binary.stack_output_count = 1;
    const auto graph = build({op(0, Opcode::LoadConst), op(2, Opcode::LoadConst),
                             binary, op(6, Opcode::Return)});
    const auto& operands = graph.instruction_boundaries[2].operands;
    CHECK(operands.size() == 2);
    CHECK(operands[0].definitions == std::vector<Definition>{primary(graph, 1)});
    CHECK(operands[1].definitions == std::vector<Definition>{primary(graph, 0)});
    binary.offset = 2;
    binary.stack_input_count = 1;
    binary.stack_peek_count = 1;
    const auto repeated = build({op(0, Opcode::LoadConst), binary, op(4, Opcode::Return)});
    const auto& uses = repeated.instruction_boundaries[1].operands;
    CHECK(uses.size() == 2 && uses[0].definitions == uses[1].definitions);
    CHECK(repeated.instruction_boundaries[1].complete);
}

void deletionAccesses() {
    const auto element = build({op(0, Opcode::LoadConst), op(2, Opcode::LoadConst),
                               op(4, Opcode::DeleteElement), op(6, Opcode::LoadConst),
                               op(8, Opcode::Return)});
    CHECK(element.heap_accesses.size() == 1);
    const auto& access = element.heap_accesses.front();
    CHECK(access.kind == cpygraph::ddg::DDGAccessKind::Delete);
    CHECK(access.bases == std::vector<Definition>{primary(element, 0)});
    CHECK(access.keys == std::vector<Definition>{primary(element, 1)});
    CHECK(element.instruction_boundaries[2].operands.size() == 2);
    auto erase = op(2, Opcode::Generic, "field");
    erase.protocol_operation = cpygraph::bytecode::PythonProtocolOperation::DeleteAttribute;
    erase.stack_input_count = 1;
    const auto attribute = build({op(0, Opcode::LoadConst), erase, op(4, Opcode::LoadConst),
                                 op(6, Opcode::Return)});
    CHECK(attribute.heap_accesses.size() == 1);
    CHECK(attribute.heap_accesses.front().kind == cpygraph::ddg::DDGAccessKind::Delete);
    CHECK(attribute.heap_accesses.front().field == "field");
    CHECK(attribute.heap_accesses.front().bases == std::vector<Definition>{primary(attribute, 0)});
}

void alternatives() {
    auto binary = op(12, Opcode::Generic);
    binary.stack_input_count = 2;
    binary.stack_output_count = 1;
    const auto graph =
        build({op(0, Opcode::LoadLocal, "flag"), op(2, Opcode::ConditionalBranch, {}, 8),
               op(4, Opcode::LoadConst), op(6, Opcode::Branch, {}, 10), op(8, Opcode::LoadConst),
               op(10, Opcode::LoadConst), binary, op(14, Opcode::Return)});
    const auto &operands = graph.instruction_boundaries[6].operands;
    CHECK(operands.size() == 2);
    CHECK(operands[0].definitions == std::vector<Definition>{primary(graph, 5)});
    CHECK((std::set<Definition>(operands[1].definitions.begin(), operands[1].definitions.end()) ==
           std::set<Definition>{primary(graph, 2), primary(graph, 4)}));
    CHECK(graph.instruction_boundaries[6].complete);
    CHECK(graph.branch_boundaries.size() == 1);
    CHECK(graph.branch_boundaries.front().complete);
    CHECK(graph.branch_boundaries.front().predicate_definitions ==
          graph.instruction_boundaries[1].operands.front().definitions);
}

void loopResults() {
    auto unpack = op(6, Opcode::UnpackCollection);
    unpack.stack_input_count = 1;
    unpack.stack_output_count = 2;
    const auto graph =
        build({op(0, Opcode::LoadConst), op(2, Opcode::StoreLocal, "value"),
               op(4, Opcode::LoadLocal, "value"), unpack, op(8, Opcode::StoreLocal, "left"),
               op(10, Opcode::StoreLocal, "right"), op(12, Opcode::LoadLocal, "right"),
               op(14, Opcode::StoreLocal, "value"), op(16, Opcode::LoadLocal, "flag"),
               op(18, Opcode::ConditionalBranch, {}, 4, true), op(20, Opcode::LoadLocal, "left"),
               op(22, Opcode::Return)});
    const auto &ports = graph.instruction_boundaries[3];
    CHECK(ports.observed && ports.complete && ports.results.size() == 3);
    for (std::size_t position = 0; position < 2; ++position) {
        const auto &result = ports.results[position + 1];
        CHECK(result.role == ResultRole::Stack && result.position == position);
        CHECK(graph.graph.hasEdge(primary(graph, 3), result.definition, Edge::Result));
        CHECK(graph.graph.hasEdge(result.definition, primary(graph, 5 - position), Edge::Operand));
    }
    std::size_t nodes = 0;
    for (const auto &node : graph.graph.nodes())
        nodes += node.bytecode_offset == 6;
    CHECK(nodes == 3); // A fixed point reuses the same two indexed result nodes.
}

void unavailable() {
    const SemanticProgram instructions{op(0, Opcode::Branch, {}, 4), op(2, Opcode::LoadConst),
                                       op(4, Opcode::LoadConst), op(6, Opcode::Return)};
    const auto graph = build(instructions);
    CHECK(!graph.instruction_boundaries[1].observed);
    CHECK(graph.instruction_boundaries[1].operands.empty());
    CHECK(graph.instruction_boundaries[1].results.size() == 1);
    const auto dead_branch = build({op(0, Opcode::Branch, {}, 6), op(2, Opcode::LoadConst),
                                    op(4, Opcode::ConditionalBranch, {}, 8),
                                    op(6, Opcode::LoadConst), op(8, Opcode::Return)});
    CHECK(dead_branch.branch_boundaries.size() == 1);
    CHECK(!dead_branch.branch_boundaries.front().observed);
    CHECK(!dead_branch.branch_boundaries.front().complete);
}

void exceptionMatchBindings() {
    auto match = op(4, Opcode::Generic);
    match.exception_match = true;
    match.stack_input_count = 2;
    match.stack_output_count = 2;
    const auto split = build({op(0, Opcode::LoadConst), op(2, Opcode::LoadGlobal, "ImportError"),
                              match, op(6, Opcode::ConditionalBranch, {}, 10),
                              op(8, Opcode::Return), op(10, Opcode::Return)});
    const auto &operand = split.instruction_boundaries[2].operands.front();
    CHECK(operand.exception_class);
    CHECK(operand.definitions == std::vector<Definition>{primary(split, 1)});
    CHECK(!split.instruction_boundaries[2].results[1].exception_match_predicate);
    CHECK(split.instruction_boundaries[2].results.back().exception_match_predicate);
    const auto &branch = split.branch_boundaries.front();
    CHECK(branch.instruction_index == 3 && branch.observed && branch.complete);
    CHECK(branch.true_target != branch.false_target);
    CHECK(branch.predicate_definitions ==
          std::vector<Definition>{split.instruction_boundaries[2].results.back().definition});

    auto combined = op(4, Opcode::ConditionalBranch, {}, 8);
    combined.exception_match = true;
    const auto fused = build({op(0, Opcode::LoadConst), op(2, Opcode::LoadGlobal, "ImportError"),
                              combined, op(6, Opcode::Return), op(8, Opcode::Return)});
    CHECK(fused.instruction_boundaries[2].operands.front().exception_class);
    CHECK(fused.branch_boundaries.front().instruction_index == 2);
    CHECK(fused.branch_boundaries.front().predicate_definitions ==
          std::vector<Definition>{primary(fused, 1)});

    const SemanticProgram body{op(0, Opcode::LoadConst),
                               op(2, Opcode::LoadGlobal, "ImportError"),
                               match,
                               op(6, Opcode::ConditionalBranch, {}, 10),
                               op(8, Opcode::Return),
                               op(10, Opcode::Return)};
    std::vector<cpygraph::package::CodeObjectAnalysis> codes;
    codes.push_back({1,
                     0,
                     "match",
                     "match",
                     "match",
                     "unavailable",
                     false,
                     0,
                     0,
                     0,
                     false,
                     false,
                     {},
                     {},
                     cpygraph::cfg::CFGBuilder{}.build(body),
                     {}});
    const cpygraph::package::PackageAnalysis package("unavailable", "3.14", 2, codes);
    const auto result = cpygraph::package::GraphBuilder{}.dataDependencyGraph(package);
    CHECK(result.branch_boundaries.size() == 1);
    const auto &exported = result.branch_boundaries.front();
    CHECK(exported.code == 1 && exported.branch.complete);
    CHECK(exported.branch.predicate_definitions.size() == 1);
    CHECK(result.instruction_boundaries[2].operands.front().exception_class);
    CHECK(result.instruction_boundaries[2].results.back().exception_match_predicate);
    const auto predicate = exported.branch.predicate_definitions.front();
    CHECK(result.graph.node(predicate).code == 1);
    CHECK(result.graph.node(predicate).bytecode_offset == 4);
}

void constantAndPackedResults() {
    auto leave = op(0, Opcode::Return);
    leave.implicit_constant = true;
    const auto constant = build({leave});
    const auto &ports = constant.instruction_boundaries.front();
    CHECK(ports.results.size() == 2 && ports.operands.size() == 1);
    CHECK(ports.results[1].role == ResultRole::Constant);
    CHECK(ports.operands[0].kind == Edge::ReturnValue);
    CHECK(ports.operands[0].definitions == std::vector<Definition>{ports.results[1].definition});
    CHECK(ports.operands[0].target == ports.results[0].definition);
    auto store = op(4, Opcode::StoreLocalPair, "x");
    store.secondary_symbol = "y";
    auto load = op(6, Opcode::LoadLocalPair, "x");
    load.secondary_symbol = "y";
    auto mixed = op(8, Opcode::StoreLoadLocal, "z");
    mixed.secondary_symbol = "x";
    const auto packed = build({op(0, Opcode::LoadConst), op(2, Opcode::LoadConst),
                              store, load, mixed, op(10, Opcode::Pop), op(12, Opcode::Return)});
    for (auto index : {2U, 3U, 4U}) {
        const auto& pair = packed.instruction_boundaries[index];
        CHECK(pair.results.size() == 2 && pair.operands.size() == 2);
        CHECK(pair.results[0].role == ResultRole::Operation);
        CHECK(pair.results[1].role == ResultRole::Secondary);
        CHECK(pair.operands[0].target == pair.results[0].definition);
        CHECK(pair.operands[1].target == pair.results[1].definition);
    }
    const auto& stored = packed.instruction_boundaries[2].operands;
    CHECK(stored[0].definitions == std::vector<Definition>{primary(packed, 1)});
    CHECK(stored[1].definitions == std::vector<Definition>{primary(packed, 0)});
}

void exceptionInputs() {
    auto raising = op(2, Opcode::Raise);
    raising.stack_input_count = 1;
    const SemanticProgram body{op(0, Opcode::LoadConst), raising, op(4, Opcode::Return)};
    std::vector<cpygraph::package::CodeObjectAnalysis> codes;
    for (cpygraph::CodeObjectId id : {1U, 2U}) {
        const auto name = "exception" + std::to_string(id);
        const auto cfg = cpygraph::cfg::CFGBuilder{}.build(body, {{0, 4, 4, 0, 2, true}});
        const auto local = cpygraph::ddg::DDGBuilder{}.buildWithBoundaries(cfg, id, {});
        CHECK(local.exception_boundaries.size() == 1);
        const auto& edge = local.exception_boundaries.front();
        CHECK(edge.code == id && edge.source_instruction == 1 && edge.target_instruction == 2);
        CHECK(edge.push_lasti && edge.inputs.size() == 2 && edge.stack_depth == 0);
        for (auto input : edge.inputs) {
            CHECK(local.graph.node(input).kind == cpygraph::ddg::NodeKind::Input);
            CHECK(local.graph.hasEdge(primary(local, 1), input, Edge::Result));
        }
        codes.push_back({id, 0, name, name, name, "unavailable", false,
                         0, 0, 0, false, false, {}, {}, cfg, {}});
    }
    const cpygraph::package::PackageAnalysis package("unavailable", "3.14", 2, codes);
    const auto result = cpygraph::package::GraphBuilder{}.dataDependencyGraph(package);
    CHECK(result.exception_boundaries.size() == 2);
    std::set<Definition> unique;
    for (const auto& edge : result.exception_boundaries)
        for (auto input : edge.inputs) {
            CHECK(result.graph.node(input).code == edge.code);
            CHECK(result.graph.node(input).bytecode_offset == 4);
            CHECK(unique.insert(input).second);
        }
}

void packageRemapping() {
    auto split = op(6, Opcode::UnpackCollection);
    split.stack_input_count = 1;
    split.stack_output_count = 2;
    auto store = op(8, Opcode::StoreLocalPair, "x");
    store.secondary_symbol = "y";
    auto leave = op(10, Opcode::Return);
    leave.implicit_constant = true;
    const SemanticProgram body{op(0, Opcode::LoadConst), op(2, Opcode::Pop),
                               op(4, Opcode::LoadConst), split, store, leave};
    std::vector<cpygraph::package::CodeObjectAnalysis> codes;
    for (cpygraph::CodeObjectId id : {1U, 2U}) {
        const auto name = "ports" + std::to_string(id);
        codes.push_back({id, 0, name, name, name, "unavailable", false,
                         0, 0, 0, false, false, {}, {},
                         cpygraph::cfg::CFGBuilder{}.build(body), {}});
    }
    const cpygraph::package::PackageAnalysis package("unavailable", "3.14", 2, codes);
    const auto result = cpygraph::package::GraphBuilder{}.dataDependencyGraph(package);
    CHECK(result.instruction_boundaries.size() == body.size() * codes.size());
    const auto local = build(body);
    std::set<std::pair<cpygraph::CodeObjectId, std::size_t>> sites;
    std::map<cpygraph::CodeObjectId, std::map<Definition, Definition>> remaps;
    for (const auto& boundary : result.instruction_boundaries) {
        CHECK(boundary.observed && boundary.complete && !boundary.results.empty());
        const auto code = result.graph.node(boundary.results.front().definition).code;
        CHECK(sites.emplace(code, boundary.instruction_index).second);
        const auto& original = local.instruction_boundaries.at(boundary.instruction_index);
        CHECK(boundary.results.size() == original.results.size());
        for (std::size_t i = 0; i < boundary.results.size(); ++i) {
            const auto& port = boundary.results[i];
            CHECK(port.role == original.results[i].role &&
                  port.position == original.results[i].position &&
                  port.exception_match_predicate == original.results[i].exception_match_predicate);
            CHECK(result.graph.node(port.definition).code == code);
            CHECK(result.graph.node(port.definition).bytecode_offset == body[boundary.instruction_index].offset);
            CHECK(remaps[code].emplace(original.results[i].definition, port.definition).second);
        }
    }
    CHECK(remaps.size() == 2);
    for (const auto& boundary : result.instruction_boundaries) {
        const auto code = result.graph.node(boundary.results.front().definition).code;
        const auto& original = local.instruction_boundaries.at(boundary.instruction_index);
        CHECK(boundary.control_effect == original.control_effect);
        CHECK(boundary.operands.size() == original.operands.size());
        for (std::size_t i = 0; i < boundary.operands.size(); ++i) {
            const auto& port = boundary.operands[i];
            CHECK(port.kind == original.operands[i].kind);
            CHECK(port.target == remaps.at(code).at(original.operands[i].target));
            std::set<Definition> expected;
            for (auto definition : original.operands[i].definitions)
                expected.insert(remaps.at(code).at(definition));
            CHECK(expected == std::set<Definition>(port.definitions.begin(), port.definitions.end()));
            for (auto definition : port.definitions)
                CHECK(result.graph.hasEdge(definition, port.target, port.kind));
        }
    }
}
} // namespace

int main() {
    controlEffects();
    operandPositions();
    deletionAccesses();
    alternatives();
    loopResults();
    unavailable();
    exceptionMatchBindings();
    constantAndPackedResults();
    packageRemapping();
    exceptionInputs();
}
