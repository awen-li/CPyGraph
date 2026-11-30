#pragma once

#include "bytecode/python_protocol.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cpygraph::bytecode {

enum class SemanticOpcode {
    Nop,
    LoadConst,
    LoadLocal,
    StoreLocal,
    LoadGlobal,
    StoreGlobal,
    LoadAttribute,
    StoreAttribute,
    ImportModule,
    ImportAttribute,
    EnterContext,
    CreateFunction,
    SetFunctionAttribute,
    Call,
    PrepareKeywordCall,
    CallProtocolMarker,
    Generic,
    LoadLiteral,
    StackCopy,
    StackSwap,
    StackRotate,
    LoadElement,
    StoreElement,
    StoreCollectionElement,
    DeleteElement,
    DeleteLocal,
    DeleteGlobal,
    LoadLocalPair,
    StoreLocalPair,
    StoreLoadLocal,
    Raise,
    Return,
    Pop,
    Branch,
    ConditionalBranch,
    Suspend,
    Unsupported,
    // Append semantic operations to preserve the stable numeric values used
    // by serialized observations and external result adapters.
    BuildCollection,
    UnpackCollection,
    Yield,
};

// CPython exposes lexical cells through version-specific opcodes. Preserve
// the storage operation independently of the general load/store opcode so
// downstream analyses can model shared capture storage in one common core.
enum class LexicalAccessKind : std::uint8_t {
    FastLocal,
    CellValue,
    CellReference,
    CellCreation,
};

enum class ExceptionStateOperation : std::uint8_t {
    None, Enter, Restore
};

enum class BranchPredicate : std::uint8_t { Truth, IsNone };

// Numeric identities for constants whose semantics affect Python
// protocol dispatch.  Analyses use this metadata instead of debug strings.
enum class PythonConstantKind : std::uint8_t {
    Other,
    None,
    NotImplemented,
    Boolean,
    Slice,
};

// Members of immutable tuples. Unsupported objects stay Other;
// this metadata does not change opcode, CFG, stack, or DDG behavior.
struct LiteralConstant {
    PythonConstantKind kind{PythonConstantKind::Other};
    std::optional<std::string> string;
    std::optional<std::int64_t> integer;
    std::optional<std::vector<LiteralConstant>> elements;
};

// Additive shape metadata for collection construction. The normalized opcode
// and stack effects remain unchanged for existing CPyGraph clients.
enum class CollectionKind : std::uint8_t {
    Unknown,
    Tuple,
    List,
    Set,
    Map,
};

enum class PythonComparisonKind : std::uint8_t {
    None,
    Less,
    LessEqual,
    Equal,
    NotEqual,
    Greater,
    GreaterEqual,
};

// CPython uses the same bit assignments for MAKE_FUNCTION flags through
// 3.12 and SET_FUNCTION_ATTRIBUTE operands from 3.13 onward. Exposing the
// flags preserves metadata that would otherwise be discarded by semantic
// normalization, without changing the normalized opcode or its stack model.
enum class FunctionAttribute : std::uint32_t {
    Defaults = 0x01U,
    KeywordDefaults = 0x02U,
    Annotations = 0x04U,
    Closure = 0x08U,
    Annotate = 0x10U,
};

inline bool hasFunctionAttribute(std::uint32_t flags,
                                 FunctionAttribute attribute) noexcept {
    return (flags & static_cast<std::uint32_t>(attribute)) != 0U;
}

struct SourcePosition {
    std::uint32_t start_line{};
    std::uint32_t end_line{};
    std::uint32_t start_column{};
    std::uint32_t end_column{};
    bool line_available{false};
    bool columns_available{false};
};

struct SemanticInstruction {
    std::uint32_t offset{};
    SemanticOpcode opcode{SemanticOpcode::Unsupported};
    std::uint32_t operand{};
    std::string symbol;
    std::optional<std::uint32_t> jump_target;
    // None-check branches use the predicate "operand is None": IF_NONE
    // jumps on true and IF_NOT_NONE jumps on false. Other truth tests retain
    // their decoded boolean polarity. CFG and CDG share these outcomes.
    bool jump_on_true{false};
    std::uint32_t discarded_stack_values{};
    std::uint32_t auxiliary_input_count{};
    bool implicit_constant{false};
    std::uint32_t stack_input_count{};
    std::uint32_t stack_output_count{};
    std::uint32_t stack_peek_count{};
    bool fresh_result{false};
    bool provenance_preserving{false};
    bool positional_collection{false};
    CollectionKind collection_kind{CollectionKind::Unknown};
    // True for BUILD_CONST_KEY_MAP, whose stack layout differs from BUILD_MAP.
    bool constant_key_map{false};
    bool mutable_sequence{false};
    bool slice_creation{false};
    bool collection_copy{false};
    std::string secondary_symbol;
    // Conditional branches can have distinct effects on the explicit jump
    // and fallthrough edges.  The ordinary stack counts describe the
    // fallthrough edge; these counts describe the jump edge.
    std::uint32_t jump_stack_input_count{};
    std::uint32_t jump_stack_output_count{};
    bool explicit_conditional_stack_effect{false};
    bool push_call_protocol_marker{false};
    bool push_call_receiver{false};
    bool super_attribute{false};
    std::uint32_t call_protocol_input_count{1};
    // If roles are unavailable, retain both protocol inputs as possible
    // callees without selecting an implicit receiver argument.
    bool call_protocol_roles{true};
    bool keyword_arguments{false};
    bool expanded_arguments{false};
    std::vector<std::string> keyword_names;
    // Shared-core description of an implicit Python dispatch. Version
    // adapters preserve this semantic identity while normalizing opcodes.
    PythonProtocolOperation protocol_operation{PythonProtocolOperation::None};
    PythonMethodSet protocol_methods{};
    std::optional<std::int64_t> constant_integer;
    std::optional<std::string> constant_string;
    PythonConstantKind constant_kind{PythonConstantKind::Other};
    PythonComparisonKind comparison_kind{PythonComparisonKind::None};
    std::optional<std::uint32_t> import_level;
    // IMPORT_NAME returns either the named module (from-import) or the
    // top-level package (ordinary dotted import). Adapters recover this from
    // the preceding fromlist constant so downstream analyses stay version
    // independent.
    bool import_fromlist{false};
    // Names decoded from IMPORT_NAME's fromlist constant. Keeping these on
    // the semantic instruction lets package analyses describe imports without
    // correlating later version-specific IMPORT_FROM instruction sequences.
    std::vector<std::string> import_from_names;
    // Some CPython instructions preserve a local on the operand stack while
    // clearing its slot. Adapters expose that behavior here so analyses do
    // not need to know version-specific opcode numbers.
    bool clear_local_after_load{false};
    LexicalAccessKind lexical_access{LexicalAccessKind::FastLocal};
    // NAME operations use the execution namespace; GLOBAL operations bypass it.
    bool namespace_local{false};
    // Additive metadata for clients that need annotation-aware bytecode.
    // These fields do not participate in CFG construction or stack effects.
    bool setup_annotations{false};
    std::uint32_t function_attribute_flags{};
    // String-only immutable collection constants.  Tuples preserve source
    // order; frozensets are normalized to lexical order by the loader.
    std::vector<std::string> constant_string_tuple;
    SourcePosition source_position;
    // Additive view of heterogeneous tuple constants. Clients can recover
    // structural string keys without requiring every tuple value to be a
    // string. This metadata does not affect opcode or stack semantics.
    std::optional<std::size_t> constant_tuple_size;
    std::vector<std::pair<std::size_t, std::string>> constant_tuple_strings;
    // Describes handler matching without changing opcode or stack effects.
    bool exception_match{false};
    // CHECK_EG_MATCH uses exception-group semantics, unlike an ordinary handler.
    bool exception_group_match{false};
    // RERAISE and bare RAISE_VARARGS reuse the currently handled exception.
    bool reraises_active_exception{false};
    // Depth of an in-place mapping updated by DICT_MERGE/DICT_UPDATE after
    // their input mapping is popped. Zero means no mapping update.
    // In-place mapping or set update: depth of the mutated collection after
    // consuming the update operand. Kept under the existing field name for
    // adapter/API compatibility.
    std::uint32_t mapping_update_depth{};
    // DICT_MERGE rejects an existing key; DICT_UPDATE replaces it.
    bool mapping_reject_duplicates{false};
    // Additive metadata: BUILD_STRING joins formatted text. It does not
    // change CFG, stack, or DDG semantics, but lets clients distinguish it
    // from other fresh generic results such as BUILD_SLICE.
    bool string_build{false};
    std::vector<LiteralConstant> constant_tuple_values;
    ExceptionStateOperation exception_state_operation{ExceptionStateOperation::None};
    BranchPredicate branch_predicate{BranchPredicate::Truth};
};

inline std::uint32_t conditionalStackInputs(const SemanticInstruction& instruction,
                                            bool jump_edge) noexcept {
    if (!instruction.explicit_conditional_stack_effect) return 1;
    return jump_edge ? instruction.jump_stack_input_count : instruction.stack_input_count;
}

inline std::uint32_t conditionalStackOutputs(const SemanticInstruction& instruction,
                                             bool jump_edge) noexcept {
    if (!instruction.explicit_conditional_stack_effect) return 0;
    return jump_edge ? instruction.jump_stack_output_count : instruction.stack_output_count;
}

struct CodeMetadata {
    std::vector<std::string> names;
    std::vector<std::string> locals;
    std::size_t constant_count{};
    // Indexed like co_consts. Non-string-tuple constants have an empty entry.
    // Historical name retained for API compatibility; entries may represent
    // a string-only tuple or frozenset.
    std::vector<std::vector<std::string>> constant_string_tuples;
    std::vector<std::optional<std::string>> constant_strings;
    std::vector<std::optional<std::int64_t>> constant_integers;
    std::vector<PythonConstantKind> constant_kinds;
    // Indexed by the raw oparg used by LOAD/STORE_DEREF.  Entries may be
    // empty when an interpreter reserves an unnamed locals-plus slot.
    std::vector<std::string> deref_names;
    std::vector<std::string> free_names;
    // Opaque CPython exception-table bytes. Only version adapters interpret
    // this encoding; CFG and downstream analyses consume ExceptionRegion.
    std::vector<std::uint8_t> exception_table;
    // Cell variables are separate from free variables because CPython 3.13+
    // lowers the compiler-only LOAD_CLOSURE pseudo-opcode to LOAD_FAST.
    std::vector<std::string> cell_names;
    // One entry per two-byte code unit. Missing interpreter position data is
    // represented by an entry whose availability flags are false.
    std::vector<SourcePosition> source_positions;
    // Indexed like co_consts. These entries describe heterogeneous tuples
    // without changing the historical all-string tuple representation.
    std::vector<std::optional<std::size_t>> constant_tuple_sizes;
    std::vector<std::vector<std::pair<std::size_t, std::string>>>
        constant_tuple_strings;
    std::vector<std::vector<LiteralConstant>> constant_tuple_values;
};

using SemanticProgram = std::vector<SemanticInstruction>;

struct ExceptionRegion {
    std::uint32_t start_offset{};
    std::uint32_t end_offset{};
    std::uint32_t handler_offset{};
    std::uint32_t stack_depth{};
    std::uint32_t exception_stack_items{1};
    bool push_lasti{false};
};

}  // namespace cpygraph::bytecode
