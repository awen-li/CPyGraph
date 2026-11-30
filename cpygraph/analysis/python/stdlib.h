#pragma once

#include "bytecode/semantic_ir.h"

#include <array>
#include <limits>
#include <optional>
#include <string_view>

namespace cpygraph::python {

// Effect models for exact imported identities, not matching attribute spellings.
// These describe supported effects, not completeness of the external operation.
enum class StdlibEffect { AbstractMethod, ShallowCopy, DeepCopy };

inline std::optional<StdlibEffect> stdlibEffect(std::string_view target) {
    if (target == "abc.abstractmethod") return StdlibEffect::AbstractMethod;
    if (target == "copy.copy") return StdlibEffect::ShallowCopy;
    if (target == "copy.deepcopy") return StdlibEffect::DeepCopy;
    return std::nullopt;
}

struct StdlibArguments {
    static constexpr auto absent = std::numeric_limits<std::size_t>::max();
    std::size_t object{absent}, memo{absent};
};

// Ordinary positional/keyword forms shared by CPython 3.10--3.14. Expanded
// arguments and invalid/ambiguous bindings stay with the unresolved fallback.
inline std::optional<StdlibArguments> stdlibArguments(
    StdlibEffect effect, const bytecode::SemanticInstruction& call,
    std::size_t count) {
    if (call.expanded_arguments ||
        (call.keyword_arguments && call.keyword_names.empty())) return std::nullopt;
    const auto keywords = call.keyword_arguments ? call.keyword_names.size() : 0U;
    if (keywords > count) return std::nullopt;
    const auto positional = count - keywords;
    const auto formals = effect == StdlibEffect::DeepCopy ? 2U : 1U;
    if (positional > formals) return std::nullopt;
    std::array<std::size_t, 2> actual{StdlibArguments::absent, StdlibArguments::absent};
    for (std::size_t i = 0; i < positional; ++i) actual[i] = i;
    for (std::size_t i = 0; i < keywords; ++i) {
        const auto& name = call.keyword_names[i];
        const auto first = effect == StdlibEffect::AbstractMethod ? "funcobj" : "x";
        const auto formal = name == first ? 0U : name == "memo" && formals == 2U ? 1U : 2U;
        if (formal >= formals || actual[formal] != StdlibArguments::absent) return std::nullopt;
        actual[formal] = positional + i;
    }
    if (actual[0] == StdlibArguments::absent) return std::nullopt;
    return StdlibArguments{actual[0], actual[1]};
}

}  // namespace cpygraph::python
