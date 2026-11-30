#pragma once
#include "analysis/cfg/control_flow_graph.h"
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace cpygraph::python {
struct NativeStringPrefix {
    std::size_t instruction_index;
    bool secondary;
    std::string prefix;
};
// A block-local proof about native str results. Incoming values are unknown;
// proofs never cross a CFG join, call boundary, or lexical-cell access.
inline std::vector<NativeStringPrefix> nativeStringPrefixes(
    const cfg::ControlFlowGraph& graph) {
    struct Value {
        enum Kind { Unknown, String, FormatMethod, LowerMethod } kind{Unknown};
        std::string text;
        bool exact{};
    };
    using O = bytecode::SemanticOpcode;
    std::vector<NativeStringPrefix> result;
    for (const auto& block : graph.blocks()) {
        std::vector<Value> stack;
        std::unordered_map<std::string, Value> locals;
        for (const auto index : block.instruction_indices) {
            const auto& op = graph.program()[index];
            if (op.opcode == O::LoadLocalPair) {
                for (const bool secondary : {false, true}) {
                    const auto found = locals.find(secondary ? op.secondary_symbol : op.symbol);
                    const auto value = found == locals.end() ? Value{} : found->second;
                    stack.push_back(value);
                    if (value.kind == Value::String && !value.text.empty())
                        result.push_back({index, secondary, value.text});
                }
                continue;
            }
            if (op.opcode == O::StackCopy || op.opcode == O::StackSwap ||
                op.opcode == O::StackRotate) {
                // Unsupported shuffles discard proofs, not analysis facts.
                std::fill(stack.begin(), stack.end(), Value{});
            }
            std::size_t count = 0, produced = 0;
            switch (op.opcode) {
                case O::LoadConst: case O::LoadLiteral: case O::LoadLocal:
                case O::LoadGlobal: case O::CallProtocolMarker: produced = 1; break;
                case O::StoreLocal: case O::StoreGlobal: case O::Pop: count = 1; break;
                case O::LoadAttribute:
                    count = 1 + op.discarded_stack_values;
                    produced = 1 + op.push_call_receiver; break;
                case O::Call:
                    count = op.operand + op.call_protocol_input_count + op.discarded_stack_values;
                    produced = 1; break;
                case O::Generic: case O::BuildCollection:
                    count = op.stack_input_count; produced = op.stack_output_count; break;
                case O::Nop: case O::PrepareKeywordCall: case O::DeleteLocal: break;
                default:
                    stack.clear();
                    if (op.opcode == O::StoreLocalPair || op.opcode == O::StoreLoadLocal) {
                        locals.erase(op.symbol); locals.erase(op.secondary_symbol);
                    }
                    continue;
            }
            if (stack.size() < count) stack.insert(stack.begin(), count - stack.size(), Value{});
            std::vector<Value> input(stack.end() - count, stack.end());
            stack.resize(stack.size() - count);
            Value output;
            if (op.constant_string && (op.opcode == O::LoadLiteral || op.opcode == O::LoadConst))
                output = {Value::String, *op.constant_string, true};
            else if (op.opcode == O::LoadLocal &&
                     op.lexical_access == bytecode::LexicalAccessKind::FastLocal) {
                const auto found = locals.find(op.symbol);
                if (found != locals.end()) output = found->second;
                if (op.clear_local_after_load) locals.erase(op.symbol);
            } else if (op.opcode == O::StoreLocal &&
                       op.lexical_access == bytecode::LexicalAccessKind::FastLocal)
                locals[op.symbol] = input.empty() ? Value{} : input.back();
            else if (op.opcode == O::DeleteLocal) locals.erase(op.symbol);
            else if (op.opcode == O::StoreLocalPair || op.opcode == O::StoreLoadLocal) {
                locals.erase(op.symbol);
                locals.erase(op.secondary_symbol);
            } else if (op.opcode == O::LoadAttribute && !input.empty() &&
                       input.back().kind == Value::String) {
                if (op.symbol == "format" && input.back().exact) {
                    output = input.back();
                    output.kind = Value::FormatMethod;
                } else if (op.symbol == "lower") {
                    output = input.back();
                    output.kind = Value::LowerMethod;
                }
            } else if (op.opcode == O::Call && !op.expanded_arguments &&
                       op.call_protocol_roles) {
                // Only the call-protocol slots can supply the callable.
                for (std::size_t i = 0; i < std::min<std::size_t>(
                         op.call_protocol_input_count, input.size()); ++i) {
                    const auto& callee = input[i];
                    if (callee.kind == Value::FormatMethod) {
                        output = {Value::String, {}, true};
                        for (std::size_t j = 0; j < callee.text.size(); ++j) {
                            const auto ch = callee.text[j];
                            if (ch == '{' || ch == '}') {
                                if (j + 1 < callee.text.size() && callee.text[j + 1] == ch) ++j;
                                else { output.exact = false; break; }
                            }
                            output.text += ch;
                        }
                    } else if (callee.kind == Value::LowerMethod && op.operand == 0U) {
                        output = {Value::String, callee.text, callee.exact};
                        for (auto& ch : output.text) {
                            if (static_cast<unsigned char>(ch) >= 128) { output = {}; break; }
                            if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
                        }
                    }
                }
            }
            if (produced) {
                if (op.push_call_protocol_marker) stack.push_back({});
                stack.push_back(output);
                for (std::size_t i = 1; i < produced; ++i) stack.push_back({});
                if (output.kind == Value::String && !output.text.empty())
                    result.push_back({index, false, output.text});
            }
        }
    }
    return result;
}
}  // namespace cpygraph::python
