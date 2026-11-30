#include "package/call_graph.h"

#include "analysis/argument_binding.h"
#include "analysis/cg/on_the_fly.h"
#include "analysis/python/language_features.h"
#include "analysis/python/attribute_access.h"
#include "analysis/python/string_prefix.h"
#include "analysis/python/protocol.h"
#include "analysis/python/runtime_models.h"
#include "analysis/pta/andersen.h"
#include "analysis/pta/semantic_pta.h"
#include "analysis/pta/return_alias.h"
#include "analysis/pta/field_forwarding.h"

#include <algorithm>
#include <array>
#include <deque>
#include <iterator>
#include <set>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cpygraph::package {
namespace {

constexpr FunctionId kFirstFunctionId = 1;
constexpr PTAContextId kFirstPTAContextId = 1;
constexpr std::size_t kPTACallStringDepth = 2;
constexpr std::string_view kSuperBuiltinName = "super";
constexpr std::string_view kClassMethodBuiltinName = "classmethod";
constexpr std::string_view kStaticMethodBuiltinName = "staticmethod";
constexpr std::string_view kCallSpecialMethodName = "__call__";
constexpr std::string_view kInitSpecialMethodName = "__init__";
constexpr std::string_view kPropertyBuiltinName = "property";
constexpr std::string_view kPropertySetterMethodName = "setter";
constexpr std::string_view kGetAttributeSpecialMethodName = "__getattribute__";
constexpr std::string_view kMetaclassKeywordName = "metaclass";
constexpr FieldId kSummaryFieldId = 0U;

struct FieldFactRange {
    using Iterator =
        std::vector<AndersenPointerAnalysis::FieldFactView>::const_iterator;
    Iterator first;
    Iterator last;
    Iterator begin() const { return first; }
    Iterator end() const { return last; }
};

FieldFactRange fieldFactsFor(
    const std::vector<AndersenPointerAnalysis::FieldFactView>& facts,
    ObjectId object, FieldId field) {
    // AndersenPointerAnalysis::fieldFacts() orders facts by base, field, object.
    // Protocol dispatch queries exact fields repeatedly; retain that ordering
    // instead of scanning the entire heap for every receiver/method pair.
    const auto key = std::make_pair(object, field);
    const auto first = std::lower_bound(
        facts.begin(), facts.end(), key, [](const auto& fact, const auto& wanted) {
            return std::tie(fact.base, fact.field) <
                   std::tie(wanted.first, wanted.second);
        });
    const auto last = std::upper_bound(
        first, facts.end(), key, [](const auto& wanted, const auto& fact) {
            return std::tie(wanted.first, wanted.second) <
                   std::tie(fact.base, fact.field);
        });
    return {first, last};
}

struct QualifiedSymbol {
    std::string module;
    std::string name;

    bool operator==(const QualifiedSymbol& other) const noexcept {
        return module == other.module && name == other.name;
    }
};

struct QualifiedSymbolHash {
    std::size_t operator()(const QualifiedSymbol& symbol) const noexcept {
        const auto first = std::hash<std::string>{}(symbol.module);
        const auto second = std::hash<std::string>{}(symbol.name);
        return first ^ (second << 1U);
    }
};

class SensitivityPolicy {
public:
    SensitivityPolicy(const PackageAnalysis& package,
                      const PTASensitivityConfiguration& configuration)
        : level_(configuration.level),
          maximum_path_variants_(configuration.maximum_path_variants) {
        if (level_ != PTASensitivityLevel::Insensitive &&
            level_ != PTASensitivityLevel::Selective &&
            level_ != PTASensitivityLevel::Complete)
            throw std::invalid_argument("PTA sensitivity level is invalid");
        if (maximum_path_variants_ == 0U)
            throw std::invalid_argument(
                "PTA maximum path variants must be nonzero");
        if (level_ != PTASensitivityLevel::Selective &&
            !configuration.functions.empty())
            throw std::invalid_argument(
                "PTA function selections require the selective level");
        constexpr auto valid_bits =
            static_cast<std::uint8_t>(kAllPTASensitivities);
        for (const auto& function : configuration.functions) {
            if (function.function == 0U)
                throw std::invalid_argument(
                    "PTA sensitivity function id zero is reserved");
            package.codeObject(function.function);
            const auto bits = static_cast<std::uint8_t>(function.attributes);
            if (bits == 0U || (bits & static_cast<std::uint8_t>(~valid_bits)) != 0U)
                throw std::invalid_argument(
                    "PTA sensitivity attributes are empty or invalid");
            if (!attributes_.emplace(
                    function.function, function.attributes).second)
                throw std::invalid_argument(
                    "PTA sensitivity function ids must be unique");
        }
    }

    PTASensitivity attributes(CodeObjectId function) const noexcept {
        if (level_ == PTASensitivityLevel::Complete)
            return kAllPTASensitivities;
        if (level_ == PTASensitivityLevel::Insensitive)
            return PTASensitivity::None;
        const auto found = attributes_.find(function);
        if (found == attributes_.end()) return PTASensitivity::None;
        auto result = found->second;
        if (hasSensitivity(result, PTASensitivity::Path))
            result = result | PTASensitivity::Flow;
        return result;
    }

    std::size_t maximumPathVariants() const noexcept {
        return maximum_path_variants_;
    }

private:
    PTASensitivityLevel level_;
    std::size_t maximum_path_variants_;
    std::unordered_map<CodeObjectId, PTASensitivity> attributes_;
};

bool reachesBlock(const cfg::ControlFlowGraph& graph, cfg::BlockId start,
                  cfg::BlockId target) {
    std::vector<cfg::BlockId> work{start};
    std::unordered_set<cfg::BlockId> visited;
    while (!work.empty()) {
        const auto current = work.back();
        work.pop_back();
        if (current == target) return true;
        if (!visited.insert(current).second) continue;
        for (const auto successor : graph.successors(current))
            work.push_back(successor);
    }
    return false;
}

bool blockIsCyclic(const cfg::ControlFlowGraph& graph, cfg::BlockId block) {
    for (const auto successor : graph.successors(block))
        if (reachesBlock(graph, successor, block)) return true;
    return false;
}

std::vector<std::vector<PTAPathDecision>> pathVariants(
    const cfg::ControlFlowGraph& graph, std::size_t maximum_variants) {
    std::vector<std::size_t> branches;
    std::vector<std::string> stable_local_predicates;
    const auto& program = graph.program();
    std::unordered_set<std::string> assigned_locals;
    for (const auto& instruction : program) {
        using O = bytecode::SemanticOpcode;
        if (instruction.opcode == O::StoreLocal ||
            instruction.opcode == O::DeleteLocal)
            assigned_locals.insert(instruction.symbol);
        else if (instruction.opcode == O::StoreLocalPair) {
            assigned_locals.insert(instruction.symbol);
            assigned_locals.insert(instruction.secondary_symbol);
        } else if (instruction.opcode == O::StoreLoadLocal)
            assigned_locals.insert(instruction.symbol);
    }
    for (const auto& block : graph.blocks()) {
        const auto instruction_index = block.instruction_indices.back();
        if (program[instruction_index].opcode ==
                bytecode::SemanticOpcode::ConditionalBranch &&
            !blockIsCyclic(graph, block.id)) {
            branches.push_back(instruction_index);
            std::string predicate;
            if (block.instruction_indices.size() >= 2U) {
                auto producer_position = block.instruction_indices.size() - 2U;
                while (producer_position != 0U &&
                       program[block.instruction_indices[producer_position]]
                           .provenance_preserving)
                    --producer_position;
                const auto& producer = program[
                    block.instruction_indices[producer_position]];
                if (producer.opcode == bytecode::SemanticOpcode::LoadLocal &&
                    producer.lexical_access ==
                        bytecode::LexicalAccessKind::FastLocal &&
                    assigned_locals.count(producer.symbol) == 0U)
                    predicate = (program[instruction_index].branch_predicate ==
                        bytecode::BranchPredicate::IsNone
                        ? "none:" : "truth:") + producer.symbol;
            }
            stable_local_predicates.push_back(std::move(predicate));
        }
    }

    std::size_t selected = 0U;
    std::size_t variant_count = 1U;
    while (selected < branches.size() &&
           variant_count <= maximum_variants / 2U) {
        ++selected;
        variant_count *= 2U;
    }
    std::vector<std::vector<PTAPathDecision>> result;
    result.reserve(variant_count);
    for (std::size_t variant = 0; variant < variant_count; ++variant) {
        std::vector<PTAPathDecision> decisions;
        decisions.reserve(selected);
        std::unordered_map<std::string, bool> required_truth;
        bool feasible = true;
        for (std::size_t branch = 0; branch < selected; ++branch) {
            const bool take_jump =
                (variant & (std::size_t{1U} << branch)) != 0U;
            decisions.push_back({branches[branch], take_jump});
            const auto& predicate = stable_local_predicates[branch];
            if (predicate.empty()) continue;
            const bool truth = take_jump
                ? program[branches[branch]].jump_on_true
                : !program[branches[branch]].jump_on_true;
            const auto [position, inserted] =
                required_truth.emplace(predicate, truth);
            if (!inserted && position->second != truth) {
                feasible = false;
                break;
            }
        }
        if (feasible) result.push_back(std::move(decisions));
    }
    if (result.empty()) result.push_back({});
    return result;
}

std::vector<std::string> parameterNames(const CodeObjectAnalysis& code) {
    auto count = static_cast<std::size_t>(code.argument_count) +
                 static_cast<std::size_t>(code.keyword_only_argument_count);
    if (code.has_var_arguments) ++count;
    if (code.has_var_keywords) ++count;
    count = std::min(count, code.local_names.size());
    using Difference = std::vector<std::string>::difference_type;
    return {code.local_names.begin(),
            code.local_names.begin() + static_cast<Difference>(count)};
}

CodeObjectId createdCodeObject(const CodeObjectAnalysis& code,
                               std::size_t create_function_index) {
    const auto& program = code.cfg.program();
    while (create_function_index != 0U) {
        --create_function_index;
        const auto& candidate = program[create_function_index];
        if (candidate.opcode != bytecode::SemanticOpcode::LoadConst ||
            candidate.operand >= code.constant_code_objects.size())
            continue;
        const auto child = code.constant_code_objects[candidate.operand];
        if (child != 0U) return child;
    }
    return 0;
}

bool isClassBody(const CodeObjectAnalysis& code) {
    bool stores_module = false;
    bool stores_qualname = false;
    for (const auto& instruction : code.cfg.program()) {
        if (instruction.opcode != bytecode::SemanticOpcode::StoreGlobal) continue;
        stores_module |= instruction.symbol == "__module__";
        stores_qualname |= instruction.symbol == "__qualname__";
    }
    return stores_module && stores_qualname;
}

std::size_t classConstructionCall(const CodeObjectAnalysis& code,
                                  std::size_t create_function_index) {
    const auto& program = code.cfg.program();
    for (auto index = create_function_index + 1U; index < program.size(); ++index) {
        if (program[index].opcode == bytecode::SemanticOpcode::Call) return index;
        if (program[index].opcode == bytecode::SemanticOpcode::CreateFunction) break;
    }
    return program.size();
}

class Coordinator : private python::RuntimeModelHost {
public:
    Coordinator(const PackageAnalysis& package,
                const PTASensitivityConfiguration& sensitivity,
                const ExternalCallConfiguration& external_calls)
        : package_(package), sensitivity_(package, sensitivity), builder_(pta_),
          requested_external_targets_(
              external_calls.qualified_targets.begin(),
              external_calls.qualified_targets.end()) {
        if (!external_calls.bytecode_summaries.empty()) {
            external_summaries_ = std::make_unique<python::ExternalSummaryCache>(
                std::string(package.pythonVersion()), external_calls.bytecode_summaries);
            for (const auto& spec : external_calls.bytecode_summaries)
                requested_external_targets_.insert(spec.qualified_target);
        }
        initializeModules();
    }

    PackageCallGraphResult build(
        const std::vector<CodeObjectId>& entry_points,
        PackageAnalysisObservations* observations) {
        collect_observations_ = observations != nullptr;
        // Library entry points are activated before the package call graph
        // reaches class construction. Give lexically defined methods the same
        // receiver abstraction that class construction will later use.
        std::unordered_multimap<CodeObjectId, const CodeObjectAnalysis*>
            lexical_children;
        const std::unordered_set<CodeObjectId> selected_entry_points(
            entry_points.begin(), entry_points.end());
        for (const auto& code : package_.codeObjects())
            if (code.parent != 0U)
                lexical_children.emplace(code.parent, &code);
        for (const auto& code : package_.codeObjects()) {
            if (!isClassBody(code)) continue;
            const auto children = lexical_children.equal_range(code.id);
            std::vector<CodeObjectId> receiver_methods;
            for (auto child = children.first; child != children.second;
                 ++child) {
                const auto& method = *child->second;
                if (selected_entry_points.count(method.id) == 0U) continue;
                const auto names = parameterNames(method);
                if (!names.empty() &&
                    (names.front() == "self" || names.front() == "cls"))
                    receiver_methods.push_back(method.id);
            }
            if (receiver_methods.empty()) continue;
            const auto instance = pta_.newObject();
            preseeded_class_instances_.emplace(code.id, instance);
            modeled_receiver_objects_.insert(instance);
            extra_object_origins_.push_back({
                instance, PTAObjectOriginKind::ClassInstance, code.id, 0U});
            for (const auto method : receiver_methods)
                receiver_objects_by_code_.emplace(method, instance);
        }
        for (const auto& code : package_.codeObjects()) {
            if (code.parent != 0U) continue;
            builder_.addCallSites(activate(code.id, 0U).call_sites);
        }
        finalizeStarImports();
        finalizeClassInheritance();
        std::unordered_set<CodeObjectId> rooted;
        for (const auto entry : entry_points) {
            const auto& code = package_.codeObject(entry);
            if (code.parent == 0U || !rooted.insert(entry).second) continue;
            external_entry_points_.insert(entry);
            auto function = function_ids_.find(entry);
            if (function == function_ids_.end()) {
                function = function_ids_.emplace(
                    entry, next_function_id_++).first;
            }
            const auto body = activate(entry, 0U);
            builder_.addEntryPoint({function->second, entry}, body);
        }
        finalizeGlobalInputs();
        auto result = builder_.build(
            [this](cg::CallableTarget target, PTAContextId context) {
                return activate(target.code, context);
            },
            [this](const cg::OnTheFlyCallSite& site,
                   cg::CallableTarget target) {
                return contextFor(site, target);
            },
            [this](const cg::OnTheFlyCallSite& site,
                   cg::CallableTarget target) {
                return bindings(site, target);
            },
            [this](const std::vector<std::uint64_t>& unresolved_sites) {
                return materializeUnresolvedCallFallbacks(unresolved_sites);
            });
        if (observations != nullptr) collectObservations(*observations);
        std::unordered_set<CodeObjectId> analyzed_codes;
        for (const auto& instance : constraints_)
            analyzed_codes.insert(instance.code);
        const auto statistics = pta_.statistics();
        const auto has_unresolved_call = std::any_of(
            result.graph.edges().begin(), result.graph.edges().end(),
            [](const auto& edge) { return !edge.target; });
        const auto relation_coverage = has_unresolved_call
            ? SoundnessCoverage::TypedUnresolved
            : SoundnessCoverage::ConcreteOnly;
        const auto points_to_coverage = statistics.unknown_fact_count != 0U
            ? SoundnessCoverage::TypedUnresolved
            : SoundnessCoverage::ConcreteOnly;
        return {std::move(result.graph), analyzed_codes.size(),
                result.activated_callable_count, result.call_site_count,
                points_to_coverage,
                relation_coverage,
                {statistics.value_count,
                 statistics.object_count,
                 statistics.constraint_count,
                 statistics.points_to_fact_count,
                 statistics.content_fact_count,
                 statistics.field_fact_count,
                 statistics.unknown_fact_count,
                 statistics.solver_iteration_count},
                external_summaries_ ? external_summaries_->statistics()
                                    : python::ExternalSummaryStatistics{}};
    }

private:
    using ValuesBySymbol = std::unordered_map<
        QualifiedSymbol, std::vector<NodeId>, QualifiedSymbolHash>;

    struct ActivationKey {
        CodeObjectId code{};
        PTAContextId context{};
        bool operator==(const ActivationKey& other) const noexcept {
            return code == other.code && context == other.context;
        }
    };

    struct ActivationKeyHash {
        std::size_t operator()(const ActivationKey& key) const noexcept {
            const auto code = std::hash<CodeObjectId>{}(key.code);
            const auto context = std::hash<PTAContextId>{}(key.context);
            return code ^ (context + (code << 6U) + (code >> 2U));
        }
    };

    struct SiteTargetKey {
        std::uint64_t site{};
        CodeObjectId target{};
        bool operator==(const SiteTargetKey& other) const noexcept {
            return site == other.site && target == other.target;
        }
    };

    struct SiteTargetKeyHash {
        std::size_t operator()(const SiteTargetKey& key) const noexcept {
            const auto site = std::hash<std::uint64_t>{}(key.site);
            const auto target = std::hash<CodeObjectId>{}(key.target);
            return site ^ (target + (site << 6U) + (site >> 2U));
        }
    };

    struct StaticCallSite {
        CodeObjectId caller{};
        std::size_t instruction_index{};
        bool operator==(const StaticCallSite& other) const noexcept {
            return caller == other.caller &&
                   instruction_index == other.instruction_index;
        }
    };

    using CallString = std::array<StaticCallSite, kPTACallStringDepth>;

    struct CallContextKey {
        CodeObjectId callee{};
        CallString call_string{};
        bool operator==(const CallContextKey& other) const noexcept {
            return callee == other.callee &&
                   call_string == other.call_string;
        }
    };

    struct CallContextKeyHash {
        std::size_t operator()(const CallContextKey& key) const noexcept {
            auto result = std::hash<CodeObjectId>{}(key.callee);
            for (const auto& site : key.call_string) {
                const auto caller = std::hash<CodeObjectId>{}(site.caller);
                result ^= caller + (result << 6U) + (result >> 2U);
                const auto instruction =
                    std::hash<std::size_t>{}(site.instruction_index);
                result ^= instruction + (result << 6U) + (result >> 2U);
            }
            return result;
        }
    };

    struct ConstraintInstance {
        CodeObjectId code{};
        PTAContextId context{};
        PTAConstraintResult generated;
    };

    // Implicit special methods are looked up on the receiver's type. Ordinary
    // LOAD_ATTR/getattr requests continue to use instance/descriptor lookup.
    std::vector<ObjectId> protocolTargets(ObjectId receiver, FieldId field,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) const {
        std::vector<ObjectId> result;
        // Modules expose their missing-attribute hook in the module namespace.
        if (module_name_by_object_.count(receiver) && pta_.debugField(field) == "__getattr__") {
            for (const auto& fact : fieldFactsFor(facts, receiver, field)) result.push_back(fact.object);
            return result;
        }
        const auto type = protocol_classes_.find(receiver);
        if (type == protocol_classes_.end()) return result;
        for (const auto owner : pta_.pointsTo(type->second))
            for (const auto& fact : fieldFactsFor(facts, owner, field))
                result.push_back(fact.object);
        return result;
    }

    ObjectId builtinCallable(const std::string& name) {
        const auto found = builtin_objects_.find(name);
        if (found != builtin_objects_.end()) return found->second;
        const auto model = python::builtinProtocolDispatch(name);
        const bool runtime = name == "list" || name == "tuple" || name == "map" ||
            name == "enumerate" || name == "print" || name == "str" || name == "iter" ||
            name == "next" || name == "format" || name == "slice";
        if (!model.candidate_methods && !runtime && name != "getattr" &&
            name != "setattr" && name != "object") return 0U;
        const auto object = pta_.newObject();
        builtin_objects_.emplace(name, object);
        if (runtime) runtime_builtins_.emplace(object, name);
        else if (name == "object") {
            const auto setter = pta_.newObject();
            default_setattr_objects_.insert(setter);
            setattr_callable_objects_.insert(setter);
            pta_.addFieldAddress(object, pta_.internField("__setattr__"), setter);
        }
        else if (name == "getattr") getattr_callable_objects_.insert(object);
        else if (name == "setattr") setattr_callable_objects_.insert(object);
        else builtin_method_by_callable_object_.emplace(object, model);
        return object;
    }

    python::ReceiverProtocolFacts receiverProtocolFacts(
        ObjectId receiver, bytecode::PythonMethodSet candidates,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        python::ReceiverProtocolFacts result;
        if (receiver == pta_.unknownObject()) {
            result.unknown = true;
            return result;
        }
        for (std::uint16_t method_index = 0U;
             method_index < static_cast<std::uint16_t>(
                 bytecode::PythonSpecialMethod::Count);
             ++method_index) {
            const auto method = static_cast<bytecode::PythonSpecialMethod>(
                method_index);
            if (!bytecode::containsPythonMethod(candidates, method)) continue;
            const auto field = pta_.internField(
                bytecode::specialMethodName(method));
            bool available = false;
            bool non_deferred = true;
            for (const auto object : protocolTargets(receiver, field, facts)) {
                available = true;
                const auto behavior =
                    method_may_return_not_implemented_.find(object);
                if (behavior == method_may_return_not_implemented_.end() ||
                    behavior->second)
                    non_deferred = false;
            }
            if (!available) continue;
            result.available_methods |= bytecode::pythonMethod(method);
            if (non_deferred)
                result.non_deferred_methods |= bytecode::pythonMethod(method);
        }
        if (!result.available_methods &&
            modeled_receiver_objects_.count(receiver) == 0U)
            result.unknown = true;
        return result;
    }

    bool objectHasField(
        ObjectId object, FieldId field,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) const {
        const auto range = fieldFactsFor(facts, object, field);
        return range.begin() != range.end() || !protocolTargets(object, field, facts).empty() ||
            (pta_.debugField(field) == "__class__" && protocol_classes_.count(object) != 0U);
    }

    python::AttributeNames attributeNames(const python::AttributeAccess& read) const {
        python::AttributeNames names;
        if (read.literal_name != 0U) names.fields.push_back(read.literal_name);
        for (const auto value : read.name_values)
            for (const auto object : pta_.pointsTo(value)) {
                const auto field = pta_.fieldKey(object);
                if (field == 0U) names.unresolved = true;
                else if (std::find(names.fields.begin(), names.fields.end(), field) ==
                         names.fields.end()) names.fields.push_back(field);
            }
        return names;
    }

    bool namePrefixMatches(const python::AttributeAccess& read, std::string_view name) const {
        if (read.name_values.empty()) return true;
        bool matches = false;
        for (const auto value : read.name_values) {
            const auto prefix = native_string_prefixes_.find(value);
            if (prefix == native_string_prefixes_.end()) return true;
            matches |= name.substr(0, prefix->second.size()) == prefix->second;
        }
        return matches;
    }

    bool attributeNameMatches(const python::AttributeAccess& access,
                              const python::AttributeNames& names, FieldId field) const {
        const auto name = pta_.debugField(field);
        return field != kSummaryFieldId && name.substr(0, 9) != "$cpygraph" &&
            (names.unresolved || std::find(names.fields.begin(), names.fields.end(), field) !=
                                     names.fields.end()) && namePrefixMatches(access, name);
    }

    bool plainInstanceField(ObjectId receiver, FieldId field,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) const {
        const auto type = protocol_classes_.find(receiver);
        if (type == protocol_classes_.end() || class_body_by_object_.count(receiver)) return false;
        bool known = false;
        for (const auto cls : pta_.pointsTo(type->second)) {
            const auto body = class_body_by_object_.find(cls);
            if (body == class_body_by_object_.end()) return false;
            const auto model = class_models_.find(body->second);
            if (model == class_models_.end() || !model->second.base_candidate_values.empty() ||
                model->second.metaclass_body || !model->second.base_class_bodies.empty()) return false;
            for (const auto& fact : facts) {
                if (fact.base != cls) continue;
                const auto name = pta_.debugField(fact.field);
                if (fact.field == field || name == "__getattribute__" || name == "__getattr__" ||
                    name == "__setattr__" || name == "__slots__") return false;
            }
            known = true;
        }
        return known;
    }

    void registerAttributeAccesses() {
        for (auto& instance : constraints_) {
            auto& generated = instance.generated;
            const auto& program = package_.codeObject(instance.code).cfg.program();
            if (prefix_instances_.insert({instance.code, instance.context}).second)
                for (const auto& [index, secondary, prefix] : python::nativeStringPrefixes(
                         package_.codeObject(instance.code).cfg)) {
                    const auto value = secondary ? generated.secondary_value_nodes.at(index)
                                                 : generated.value_nodes.at(index);
                    if (value) native_string_prefixes_.emplace(value, prefix);
                }
            for (std::size_t call = 0; call < generated.call_sites.size(); ++call) {
                const auto site = generated.call_sites[call].id;
                attribute_callees_.emplace(site, generated.call_sites[call].callee_value);
                attribute_sites_by_callee_.emplace(generated.call_sites[call].callee_value, site);
                if (attribute_reads_.count(site) != 0U || attribute_writes_.count(site) != 0U) continue;
                const auto index = generated.call_instruction_indices[call];
                const auto& instruction = program[index];
                if (instruction.opcode == bytecode::SemanticOpcode::LoadAttribute &&
                    !instruction.super_attribute && !instruction.symbol.empty()) {
                    if (hasSensitivity(sensitivity_.attributes(instance.code), PTASensitivity::Flow))
                        if (const auto write = precedingFieldStore(package_.codeObject(instance.code).cfg, index))
                            local_field_values_.emplace(site, generated.attribute_store_values[*write]);
                    attribute_reads_.emplace(site, python::AttributeAccess{
                        site, generated.attribute_load_bases[index],
                        pta_.internField(instruction.symbol), {},
                        generated.value_nodes[index], {}, python::AttributeAccessKind::Read, {}});
                    continue;
                }
                if (instruction.opcode == bytecode::SemanticOpcode::StoreAttribute &&
                    !instruction.symbol.empty()) {
                    attribute_writes_.emplace(site, python::AttributeAccess{
                        site, generated.attribute_store_bases[index],
                        pta_.internField(instruction.symbol), {}, 0U, {},
                        python::AttributeAccessKind::Write, generated.attribute_store_values[index]});
                    continue;
                }
                bool is_getattr = false;
                bool is_setattr = false;
                for (const auto object : pta_.pointsTo(generated.call_sites[call].callee_value)) {
                    is_getattr |= getattr_callable_objects_.count(object) != 0U;
                    is_setattr |= setattr_callable_objects_.count(object) != 0U;
                }
                const auto offset = generated.call_explicit_argument_offsets[call];
                const auto& arguments = generated.call_arguments[call];
                if ((!is_getattr && !is_setattr) || arguments.size() < offset + (is_setattr ? 3U : 2U)) continue;
                if (is_setattr)
                    attribute_writes_.emplace(site, python::AttributeAccess{
                        site, arguments[offset], 0U, arguments[offset + 1U],
                        generated.call_results[call], {}, python::AttributeAccessKind::Write,
                        arguments[offset + 2U]});
                else attribute_reads_.emplace(site, python::AttributeAccess{
                    site, arguments[offset], 0U, arguments[offset + 1U],
                    generated.call_results[call], arguments.size() > offset + 2U
                        ? arguments[offset + 2U] : std::vector<NodeId>{},
                    python::AttributeAccessKind::Read, {}});
                using M = bytecode::PythonSpecialMethod;
                auto& group = generated.call_sites[call].unresolved_group;
                group.kind = cg::UnresolvedCalleeKind::PythonProtocol;
                group.operation = is_setattr ? bytecode::PythonProtocolOperation::AttributeStore
                    : bytecode::PythonProtocolOperation::AttributeLoad;
                group.candidate_methods = is_setattr
                    ? bytecode::pythonMethod(M::SetAttr) | bytecode::pythonMethod(M::SetDescriptor)
                    : bytecode::pythonMethod(M::GetAttribute) | bytecode::pythonMethod(M::GetAttr) |
                      bytecode::pythonMethod(M::GetDescriptor);
                generated.protocol_receivers.push_back({index, arguments[offset], {}});
                builder_.updateUnresolvedGroup(site, group);
            }
        }
    }

    python::ProtocolMethodSelection attributeStoreSelection(
        const python::AttributeAccess& access, ObjectId receiver,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts,
        bool member_exists) {
        // Recheck native callees as their points-to set grows, including a
        // possible mixture of setattr and object.__setattr__.
        bool normal = access.literal_name != 0U;
        bool delegated = false;
        for (const auto object : pta_.pointsTo(attribute_callees_.at(access.site))) {
            if (default_setattr_objects_.count(object)) delegated = true;
            else if (setattr_callable_objects_.count(object)) normal = true;
        }
        using Mode = python::AttributeStoreMode;
        const auto mode = delegated ? (normal ? Mode::Either : Mode::Default) : Mode::Normal;
        using M = bytecode::PythonSpecialMethod;
        const auto candidates = bytecode::pythonMethod(M::SetAttr) |
                                bytecode::pythonMethod(M::SetDescriptor);
        return python::selectAttributeStoreMethods(candidates,
            receiverProtocolFacts(receiver, candidates, facts), member_exists, mode);
    }

    bool registerDescriptorCall(std::uint64_t site, ObjectId descriptor,
        ObjectId receiver, FieldId method,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        bool changed = false;
        for (const auto& function : fieldFactsFor(facts, descriptor, method)) {
            const auto target = function_targets_.find(function.object);
            if (target == function_targets_.end()) continue;
            if (descriptor_calls_.insert({site, target->second.code, descriptor, receiver}).second) {
                pta_.addAddressOf(attribute_callees_.at(site), function.object);
                changed = true;
            }
        }
        return changed;
    }

    bool materializeAttributeAccesses(
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        bool changed = false;
        // An unknown attribute name can match any named read of the same
        // concrete receiver. Unknown receiver information does not establish
        // a concrete alias to every object in the package.
        std::unordered_map<ObjectId, std::vector<const python::AttributeAccess*>> unknown_name_writes;
        for (const auto& [site, write] : attribute_writes_) {
            static_cast<void>(site);
            const auto names = attributeNames(write);
            if (names.unresolved)
                for (const auto base : write.receivers)
                    for (const auto receiver : pta_.pointsTo(base)) {
                        if (receiver == pta_.unknownObject()) continue;
                        unknown_name_writes[receiver].push_back(&write);
                    }
            for (const auto field : names.fields)
                for (const auto base : write.receivers)
                    for (const auto value : write.stored_values)
                        if (attribute_field_stores_.insert({value, base, field}).second) {
                            pta_.addFieldStore(value, base, field);
                            changed = true;
                        }
            for (const auto base : write.receivers)
                for (const auto receiver : pta_.pointsTo(base)) {
                    if (!bytecode::containsPythonMethod(
                            attributeStoreSelection(write, receiver, facts, true).primary_methods,
                            bytecode::PythonSpecialMethod::SetDescriptor)) continue;
                    const auto begin = std::lower_bound(facts.begin(), facts.end(), receiver,
                        [](const auto& fact, ObjectId wanted) { return fact.base < wanted; });
                    for (auto fact = begin; fact != facts.end() && fact->base == receiver; ++fact) {
                        if (!attributeNameMatches(write, names, fact->field)) continue;
                        changed = registerDescriptorCall(site, fact->object, receiver,
                            pta_.internField("__set__"), facts) || changed;
                    }
                }
        }
        for (const auto& [site, read] : attribute_reads_) {
            const auto names = attributeNames(read);
            if (names.fields.empty() && !names.unresolved) continue;
            bool may_miss = names.unresolved;
            for (const auto value : read.receivers)
                for (const auto receiver : pta_.pointsTo(value)) {
                    if (receiver == pta_.unknownObject()) {
                        may_miss = true;
                        continue;
                    }
                    const auto local = local_field_values_.find(site);
                    if (local != local_field_values_.end() && plainInstanceField(receiver, read.literal_name, facts)) {
                        for (const auto value : local->second)
                            if (attribute_unknown_copies_.insert({value, read.result}).second) {
                                pta_.addCopy(value, read.result);
                                changed = true;
                            }
                        continue;
                    }
                    const auto writes = unknown_name_writes.find(receiver);
                    if (writes != unknown_name_writes.end()) {
                        for (const auto* write : writes->second) {
                            // An unknown suffix does not erase a proven prefix
                            // of the name passed to setattr.
                            if (!names.unresolved && std::none_of(names.fields.begin(), names.fields.end(),
                                    [&](auto field) { return namePrefixMatches(*write, pta_.debugField(field)); }))
                                continue;
                            for (const auto value : write->stored_values)
                                if (attribute_unknown_copies_.insert({value, read.result}).second) {
                                    pta_.addCopy(value, read.result);
                                    changed = true;
                                }
                        }
                    }
                    for (const auto field : names.fields)
                        may_miss |= !objectHasField(receiver, field, facts);
                    // The native class relation is available even though
                    // object.__class__ has no package-defined descriptor body.
                    // An explicit class attribute/descriptor takes precedence.
                    const auto class_field = pta_.internField("__class__");
                    const auto type = protocol_classes_.find(receiver);
                    if (type != protocol_classes_.end() &&
                        std::find(names.fields.begin(), names.fields.end(),
                            class_field) != names.fields.end() &&
                        fieldFactsFor(facts, receiver, class_field).begin() ==
                            fieldFactsFor(facts, receiver, class_field).end() &&
                        protocolTargets(receiver, class_field, facts).empty())
                        for (const auto object : pta_.pointsTo(type->second))
                            if (attribute_read_values_.insert({read.result, object}).second) {
                                pta_.addAddressOf(read.result, object);
                                changed = true;
                            }
                    const auto begin = std::lower_bound(facts.begin(), facts.end(), receiver,
                        [](const auto& fact, ObjectId wanted) { return fact.base < wanted; });
                    for (auto fact = begin; fact != facts.end() && fact->base == receiver; ++fact) {
                        // Container contents and indexed elements are not Python
                        // attributes, even when the requested name is unknown.
                        if (!attributeNameMatches(read, names, fact->field)) continue;
                        if (property_models_.count(fact->object) != 0U) continue;
                        bool descriptor = false;
                        for (const auto& getter : fieldFactsFor(
                                 facts, fact->object, pta_.internField("__get__"))) {
                            const auto target = function_targets_.find(getter.object);
                            if (target == function_targets_.end()) continue;
                            descriptor = true;
                        }
                        if (descriptor) changed = registerDescriptorCall(site, fact->object,
                            receiver, pta_.internField("__get__"), facts) || changed;
                        if (descriptor) continue;
                        ObjectId result = fact->object;
                        const auto target = function_targets_.find(fact->object);
                        const bool class_method = target != function_targets_.end() &&
                            class_method_codes_.count(target->second.code) != 0U;
                        ObjectId bound_receiver = receiver;
                        if (class_method && class_body_by_object_.count(receiver) == 0U)
                            for (const auto& [code, model] : class_models_) {
                                static_cast<void>(code);
                                if (model.instance_object == receiver || std::any_of(
                                        model.allocated_instance_bindings.begin(),
                                        model.allocated_instance_bindings.end(),
                                        [&](const auto& entry) { return entry.first == receiver; })) {
                                    bound_receiver = model.class_objects.front();
                                    break;
                                }
                            }
                        if (target != function_targets_.end() &&
                            receiver_objects_by_code_.count(target->second.code) != 0U &&
                            static_method_codes_.count(target->second.code) == 0U &&
                            modeled_receiver_objects_.count(receiver) != 0U &&
                            (class_method || class_body_by_object_.count(receiver) == 0U) &&
                            module_name_by_object_.count(receiver) == 0U) {
                            const auto key = std::make_pair(fact->object, bound_receiver);
                            auto bound = bound_method_objects_.find(key);
                            if (bound == bound_method_objects_.end()) {
                                const auto object = pta_.newObject();
                                bound = bound_method_objects_.emplace(key, object).first;
                                bound_methods_.emplace(object, BoundMethod{
                                    fact->object, bound_receiver, target->second});
                                builder_.registerCallable(object, target->second);
                                if (collect_observations_)
                                    callable_objects_.push_back({object, target->second.function,
                                        target->second.code, 0U, 0U, 0U});
                            }
                            result = bound->second;
                        }
                        if (attribute_read_values_.insert({read.result, result}).second) {
                            pta_.addAddressOf(read.result, result);
                            changed = true;
                        }
                    }
                }
            if (may_miss && attribute_defaults_.insert(site).second)
                for (const auto value : read.defaults) {
                    pta_.addCopy(value, read.result);
                    changed = true;
                }
        }
        for (const auto& [object, method] : bound_methods_) {
            const auto begin = std::lower_bound(facts.begin(), facts.end(), method.function,
                [](const auto& fact, ObjectId wanted) { return fact.base < wanted; });
            for (auto fact = begin; fact != facts.end() && fact->base == method.function; ++fact)
                if (bound_function_fields_.insert({object, fact->field, fact->object}).second) {
                    pta_.addFieldAddress(object, fact->field, fact->object);
                    changed = true;
                }
        }
        for (const auto& call : descriptor_calls_) {
            const auto [site, target, descriptor, receiver] = call;
            const auto context = target_contexts_.find({site, target});
            if (context == target_contexts_.end()) continue;
            const auto activation = activations_.find({target, context->second});
            if (activation == activations_.end() ||
                !wired_descriptors_.insert(call).second) continue;
            const auto& formals = activation->second.formal_parameters;
            if (!formals.empty()) pta_.addAddressOf(formals[0], descriptor);
            if (formals.size() > 1U) pta_.addAddressOf(formals[1], receiver);
            const auto write = attribute_writes_.find(site);
            if (formals.size() > 2U && write != attribute_writes_.end()) {
                for (const auto value : write->second.stored_values)
                    pta_.addCopy(value, formals[2]);
            } else if (formals.size() > 2U)
                for (const auto& [code, model] : class_models_) {
                    static_cast<void>(code);
                    if (model.instance_object == receiver || std::any_of(
                            model.allocated_instance_bindings.begin(),
                            model.allocated_instance_bindings.end(),
                            [&](const auto& entry) { return entry.first == receiver; }))
                        for (const auto object : model.class_objects)
                            pta_.addAddressOf(formals[2], object);
                }
            changed = true;
        }
        for (const auto& call : attribute_receiver_calls_) {
            const auto [site, target, receiver] = call;
            const auto context = target_contexts_.find({site, target});
            if (context == target_contexts_.end()) continue;
            const auto activation = activations_.find({target, context->second});
            if (activation == activations_.end() || activation->second.formal_parameters.empty() ||
                !wired_attribute_receivers_.insert(call).second) continue;
            pta_.addAddressOf(activation->second.formal_parameters.front(), receiver);
            changed = true;
        }
        // A later receiver must reach an already activated method as well.
        // CG edge deduplication does not imply that its call boundary is final.
        std::vector<cg::CallSite> receiver_sites;
        for (const auto& instance : constraints_)
            for (const auto& site : instance.generated.call_sites) receiver_sites.push_back(site);
        for (const auto& site : runtime_calls_) receiver_sites.push_back(site.site);
        for (const auto& site : receiver_sites)
                for (const auto object : pta_.pointsTo(site.callee_value)) {
                    const auto method = bound_methods_.find(object);
                    if (method == bound_methods_.end()) continue;
                    const auto context = target_contexts_.find({site.id, method->second.target.code});
                    if (context == target_contexts_.end()) continue;
                    const auto activation = activations_.find({method->second.target.code, context->second});
                    if (activation == activations_.end() || activation->second.formal_parameters.empty()) continue;
                    if (!wired_bound_receivers_.insert({site.id, object, context->second}).second) continue;
                    pta_.addAddressOf(activation->second.formal_parameters.front(), method->second.receiver);
                    if (activation->second.capture_environment != 0U)
                        pta_.addAddressOf(activation->second.capture_environment, method->second.function);
                    changed = true;
                }
        return changed;
    }

    std::vector<python::ReceiverProtocolFacts> distinctReceiverProtocolFacts(
        const std::vector<ObjectId>& objects,
        bytecode::PythonMethodSet candidates,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        std::vector<python::ReceiverProtocolFacts> result;
        for (const auto object : objects) {
            const auto current = receiverProtocolFacts(object, candidates, facts);
            const auto found = std::find_if(
                result.begin(), result.end(), [&](const auto& previous) {
                    return previous.unknown == current.unknown &&
                        previous.available_methods == current.available_methods &&
                        previous.non_deferred_methods == current.non_deferred_methods;
                });
            if (found == result.end()) result.push_back(current);
        }
        return result;
    }

    bool getattributeMayMissKnownMember(
        ObjectId receiver,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        const auto field = pta_.internField(kGetAttributeSpecialMethodName);
        for (const auto object : protocolTargets(receiver, field, facts)) {
            const auto behavior = method_may_miss_known_attribute_.find(
                object);
            if (behavior == method_may_miss_known_attribute_.end() ||
                behavior->second)
                return true;
        }
        return false;
    }

    bool addSelectedProtocolTargets(ObjectId receiver,
        bytecode::PythonMethodSet methods, NodeId callee,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        bool changed = false;
        for (std::uint16_t method_index = 0U;
             method_index < static_cast<std::uint16_t>(
                 bytecode::PythonSpecialMethod::Count);
             ++method_index) {
            const auto method = static_cast<bytecode::PythonSpecialMethod>(
                method_index);
            if (!bytecode::containsPythonMethod(methods, method)) continue;
            const auto field = pta_.internField(
                bytecode::specialMethodName(method));
            for (const auto object : protocolTargets(receiver, field, facts)) {
                const auto target = function_targets_.find(object);
                const auto site = attribute_sites_by_callee_.find(callee);
                if (target != function_targets_.end() && site != attribute_sites_by_callee_.end() &&
                    module_name_by_object_.count(receiver))
                    module_attribute_calls_.insert({site->second, target->second.code});
                if (target != function_targets_.end() && site != attribute_sites_by_callee_.end() &&
                    module_name_by_object_.count(receiver) == 0U &&
                    static_method_codes_.count(target->second.code) == 0U)
                    changed = attribute_receiver_calls_.insert({site->second,
                        target->second.code, receiver}).second || changed;
                if (attribute_read_values_.insert({callee, object}).second) {
                    pta_.addAddressOf(callee, object);
                    changed = true;
                }
            }
        }
        return changed;
    }

    bool protocolMethodIsConcrete(
        const std::vector<NodeId>& receiver_values,
        bytecode::PythonSpecialMethod method,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        if (receiver_values.empty()) return false;
        const auto field = pta_.internField(
            bytecode::specialMethodName(method));
        bool saw_object = false;
        for (const auto value : receiver_values) {
            for (const auto object : pta_.pointsTo(value)) {
                saw_object = true;
                if (object == pta_.unknownObject()) return false;
                bool saw_callable = false;
                for (const auto target : protocolTargets(object, field, facts)) {
                    if (method_may_return_not_implemented_.count(
                            target) == 0U)
                        return false;
                    saw_callable = true;
                }
                if (!saw_callable) return false;
            }
        }
        return saw_object;
    }

    bool materializePythonProtocolDispatch(
        ConstraintInstance& instance, std::size_t call_index,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        auto& generated = instance.generated;
        const auto instruction_index =
            generated.call_instruction_indices[call_index];
        auto& group = generated.call_sites[call_index].unresolved_group;
        if (group.kind != cg::UnresolvedCalleeKind::PythonProtocol)
            return false;
        const auto site = generated.call_sites[call_index].id;
        if (runtime_conversion_sites_.count(site)) return false;
        auto original = original_protocol_methods_.find(site);
        if (original == original_protocol_methods_.end()) {
            if (!group.candidate_methods) return false;
            original = original_protocol_methods_.emplace(
                site, group.candidate_methods).first;
        }
        const auto candidates = original->second;
        const auto receiver_set = std::find_if(
            generated.protocol_receivers.begin(),
            generated.protocol_receivers.end(),
            [instruction_index](const auto& receivers) {
                return receivers.instruction_index == instruction_index;
            });
        if (receiver_set == generated.protocol_receivers.end()) return false;
        const auto& primary_values = receiver_set->primary;
        const auto& secondary_values = receiver_set->secondary;
        if (primary_values.empty()) return false;

        std::vector<ObjectId> primary_objects;
        std::unordered_set<ObjectId> seen_primary_objects;
        for (const auto value : primary_values)
            for (const auto object : pta_.pointsTo(value))
                if (seen_primary_objects.insert(object).second)
                    primary_objects.push_back(object);
        if (primary_objects.empty()) return false;

        std::vector<ObjectId> secondary_objects;
        std::unordered_set<ObjectId> seen_secondary_objects;
        for (const auto value : secondary_values)
            for (const auto object : pta_.pointsTo(value))
                if (seen_secondary_objects.insert(object).second)
                    secondary_objects.push_back(object);
        if (!secondary_values.empty() && secondary_objects.empty())
            return false;
        if (secondary_objects.empty())
            secondary_objects.push_back(pta_.unknownObject());

        python::ProtocolMethodSelection selected;
        bool targets_changed = false;
        const auto callee = generated.call_sites[call_index].callee_value;
        const auto attribute_read = attribute_reads_.find(site);
        if (attribute_read != attribute_reads_.end()) {
            const auto names = attributeNames(attribute_read->second);
            for (const auto receiver : primary_objects) {
                const auto receiver_facts = receiverProtocolFacts(
                    receiver, candidates, facts);
                bool all_present = !names.unresolved && !names.fields.empty();
                for (const auto field : names.fields)
                    all_present &= objectHasField(receiver, field, facts);
                const auto selection =
                    python::selectAttributeLoadMethods(
                        candidates, receiver_facts,
                        all_present,
                        getattributeMayMissKnownMember(receiver, facts));
                selected.primary_methods |= selection.primary_methods;
                targets_changed = addSelectedProtocolTargets(receiver,
                    selection.primary_methods, callee, facts) || targets_changed;
            }
        } else if (const auto write = attribute_writes_.find(site);
                   write != attribute_writes_.end()) {
            const auto names = attributeNames(write->second);
            for (const auto receiver : primary_objects) {
                bool all_present = !names.unresolved && !names.fields.empty();
                for (const auto field : names.fields)
                    all_present &= objectHasField(receiver, field, facts);
                const auto selection =
                    attributeStoreSelection(write->second, receiver, facts, all_present);
                selected.primary_methods |= selection.primary_methods;
                targets_changed = addSelectedProtocolTargets(receiver,
                    selection.primary_methods, callee, facts) || targets_changed;
            }
        } else {
            // Selection depends on protocol facts, not object identities.
            // Equal fact records therefore need only one pairwise selection;
            // concrete receiver identities remain in the later field loads.
            const auto primaries = distinctReceiverProtocolFacts(
                primary_objects, candidates, facts);
            const auto secondaries = distinctReceiverProtocolFacts(
                secondary_objects, candidates, facts);
            for (const auto receiver : primary_objects) {
                const auto primary = receiverProtocolFacts(receiver, candidates, facts);
                bytecode::PythonMethodSet methods;
                for (const auto& secondary : secondaries) {
                    const auto selection = python::selectProtocolMethods(
                        group.operation, candidates,
                        primary, secondary);
                    selected.primary_methods |= selection.primary_methods;
                    selected.secondary_methods |= selection.secondary_methods;
                    methods |= selection.primary_methods;
                }
                targets_changed = addSelectedProtocolTargets(receiver, methods,
                    callee, facts) || targets_changed;
            }
            for (const auto receiver : secondary_objects) {
                const auto secondary = receiverProtocolFacts(receiver, candidates, facts);
                bytecode::PythonMethodSet methods;
                for (const auto& primary : primaries)
                    methods |= python::selectProtocolMethods(group.operation,
                        candidates, primary, secondary).secondary_methods;
                targets_changed = addSelectedProtocolTargets(receiver, methods,
                    callee, facts) || targets_changed;
            }
        }
        auto unresolved_methods = selected.allMethods();
        for (std::uint16_t method_index = 0U;
             method_index < static_cast<std::uint16_t>(
                 bytecode::PythonSpecialMethod::Count);
             ++method_index) {
            const auto method = static_cast<bytecode::PythonSpecialMethod>(
                method_index);
            const auto selected_on_primary = bytecode::containsPythonMethod(
                selected.primary_methods, method);
            const auto selected_on_secondary = bytecode::containsPythonMethod(
                selected.secondary_methods, method);
            if ((!selected_on_primary || protocolMethodIsConcrete(
                     primary_values, method, facts)) &&
                (!selected_on_secondary || protocolMethodIsConcrete(
                     secondary_values, method, facts)))
                unresolved_methods = bytecode::withoutPythonMethod(
                    unresolved_methods, method);
        }
        const auto previous_methods = group.candidate_methods;
        const auto previous_selection = materialized_protocol_methods_.find(
            generated.call_sites[call_index].id);
        const bool selection_changed =
            previous_selection == materialized_protocol_methods_.end() ||
            previous_selection->second.primary_methods !=
                selected.primary_methods ||
            previous_selection->second.secondary_methods !=
                selected.secondary_methods;
        group.candidate_methods = unresolved_methods;
        if (!selection_changed) {
            if (previous_methods == group.candidate_methods) return targets_changed;
            builder_.updateUnresolvedGroup(
                generated.call_sites[call_index].id, group);
            return true;
        }
        materialized_protocol_methods_.insert_or_assign(
            generated.call_sites[call_index].id, selected);
        builder_.updateUnresolvedGroup(
            generated.call_sites[call_index].id, group);
        return true;
    }

    // Runtime callbacks retain the native caller/location, but have their own
    // argument and result bindings (e.g. map's element, not its iterable).
    bool runtimeCall(const cg::OnTheFlyCallSite& origin, const std::string& role,
        ObjectId receiver, NodeId callee, std::vector<std::vector<NodeId>> arguments,
        NodeId result) {
        const auto key = std::make_tuple(origin.site.id, role, receiver);
        if (runtime_call_keys_.count(key)) return false;
        cg::OnTheFlyCallSite call{{pta_.newValue(), origin.site.caller, callee, {}},
            std::move(arguments), result, origin.instruction_index, origin.caller_context};
        runtime_call_keys_.emplace(key, runtime_calls_.size());
        runtime_site_ids_.insert(call.site.id);
        runtime_calls_.push_back(call);
        builder_.addCallSite(std::move(call));
        return true;
    }

    bool runtimeMethod(const cg::OnTheFlyCallSite& origin, NodeId input,
        const std::string& method, NodeId result,
        const std::vector<AndersenPointerAnalysis::FieldFactView>& facts,
        const std::vector<NodeId>& extra = {}) {
        bool changed = false;
        const auto objects = pta_.pointsTo(input);
        for (const auto receiver : objects) {
            if (receiver == pta_.unknownObject()) continue;
            const auto targets = protocolTargets(receiver, pta_.internField(method), facts);
            if (targets.empty()) continue;
            const auto key = std::make_tuple(origin.site.id, method + std::to_string(input), receiver);
            auto found = runtime_call_keys_.find(key);
            if (found == runtime_call_keys_.end()) {
                const auto callee = pta_.newValue();
                const auto self = pta_.newValue();
                pta_.addAddressOf(self, receiver);
                std::vector<std::vector<NodeId>> arguments{{self}};
                if (!extra.empty()) arguments.push_back(extra);
                runtimeCall(origin, std::get<1>(key), receiver, callee, std::move(arguments), result);
                found = runtime_call_keys_.find(key);
                changed = true;
            }
            const auto callee = runtime_calls_[found->second].site.callee_value;
            for (const auto target : targets)
                if (!pta_.pointsTo(callee).count(target)) {
                    pta_.addAddressOf(callee, target);
                    changed = true;
                }
        }
        return changed;
    }

    NodeId runtimeElements(const cg::OnTheFlyCallSite& origin, const std::vector<NodeId>& inputs) {
        const auto input = pta_.newValue();
        const auto iterator = pta_.newValue();
        const auto element = pta_.newValue();
        for (const auto value : inputs) pta_.addCopy(value, input);
        // Native containers and generator objects expose contents directly;
        // package iterators expose them through __iter__ and __next__ calls.
        pta_.addLoad(input, element);
        pta_.addLoad(iterator, element);
        runtime_iterations_.push_back({origin, input, iterator, element});
        return element;
    }

    ObjectId runtimeAllocation(const cg::OnTheFlyCallSite& call) {
        const auto found = call_result_allocations_.find(call.call_result);
        if (found != call_result_allocations_.end()) return found->second;
        const auto object = pta_.newObject();
        extra_object_origins_.push_back({object, PTAObjectOriginKind::Instruction,
            call.site.caller, call.instruction_index, call.caller_context});
        return object;
    }

    bool materializeSubscriptLoads() {
        bool changed = false;
        for (const auto& instance : constraints_) {
            const auto& g = instance.generated;
            for (std::size_t i = 0; i < g.element_load_keys.size(); ++i) {
                for (const auto base : g.element_load_bases[i])
                    for (const auto receiver : pta_.pointsTo(base)) {
                        bool may_slice = false;
                        for (const auto key : g.element_load_keys[i])
                            for (const auto object : pta_.pointsTo(key)) {
                                const auto field = pta_.fieldKey(object);
                                const bool slice = pta_.debugField(field) == kPTASliceKeyFieldName;
                                const bool sequence = sequence_objects_.count(receiver) != 0U;
                                may_slice |= sequence && slice;
                                if (sequence && slice) continue;
                                if (!runtime_subscript_loads_.insert({g.value_nodes[i], receiver, field}).second)
                                    continue;
                                const auto source = pta_.newValue();
                                pta_.addAddressOf(source, receiver);
                                if (field == 0U) pta_.addLoad(source, g.value_nodes[i]);
                                else pta_.addFieldLoad(source, field, g.value_nodes[i]);
                                changed = true;
                            }
                        if (!may_slice ||
                            !runtime_slices_.insert({g.value_nodes[i], receiver}).second) continue;
                        auto allocation = runtime_slice_objects_.find(g.value_nodes[i]);
                        if (allocation == runtime_slice_objects_.end()) {
                            allocation = runtime_slice_objects_.emplace(g.value_nodes[i], pta_.newObject()).first;
                            extra_object_origins_.push_back({allocation->second, PTAObjectOriginKind::Instruction,
                                instance.code, i, instance.context});
                        }
                        const auto result = allocation->second;
                        const auto source = pta_.newValue();
                        const auto values = pta_.newValue();
                        pta_.addAddressOf(source, receiver);
                        pta_.addLoad(source, values);
                        pta_.addAddressOf(g.value_nodes[i], result);
                        pta_.addStore(values, g.value_nodes[i]);
                        pta_.addFieldStore(values, g.value_nodes[i], kSummaryFieldId);
                        sequence_objects_.insert(result);
                        if (list_objects_.count(receiver)) list_objects_.insert(result);
                        changed = true;
                    }
            }
        }
        return changed;
    }

    bool materializeSubscriptStores() {
        bool changed = false;
        for (const auto& instance : constraints_) {
            const auto& g = instance.generated;
            for (std::size_t i = 0; i < g.call_sites.size(); ++i) {
                const cg::OnTheFlyCallSite call{g.call_sites[i], g.call_arguments[i],
                    g.call_results[i], g.call_instruction_indices[i], instance.context};
                const auto& instruction = package_.codeObject(instance.code).cfg.program()[call.instruction_index];
                if (instruction.opcode == bytecode::SemanticOpcode::StoreElement) {
                    const auto index = call.instruction_index;
                    bool may_slice = false, may_item = false;
                    for (const auto key : g.subscript_store_keys[index])
                        for (const auto object : pta_.pointsTo(key)) {
                            const auto field = pta_.fieldKey(object);
                            const bool slice = pta_.debugField(field) == kPTASliceKeyFieldName;
                            may_slice |= slice;
                            may_item |= !slice;
                        }
                    for (const auto base : g.subscript_store_bases[index])
                        for (const auto receiver : pta_.pointsTo(base)) {
                            const bool list = list_objects_.count(receiver) != 0U;
                            for (const bool slice : {false, true}) {
                                if (slice ? (!list || !may_slice) : (list && !may_item)) continue;
                                if (!runtime_subscript_stores_.insert({call.site.id, receiver, slice}).second)
                                    continue;
                                const auto target = pta_.newValue();
                                pta_.addAddressOf(target, receiver);
                                auto values = g.subscript_store_values[index];
                                if (slice) values = {runtimeElements(call, values)};
                                for (const auto value : values) {
                                    pta_.addStore(value, target);
                                    pta_.addFieldStore(value, target, kSummaryFieldId);
                                }
                                changed = true;
                            }
                        }
                }
            }
        }
        return changed;
    }

    bool materializeRuntimeCalls(const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        bool changed = false;
        std::vector<std::pair<cg::OnTheFlyCallSite, std::size_t>> calls;
        for (const auto& instance : constraints_) {
            const auto& g = instance.generated;
            for (std::size_t i = 0; i < g.call_sites.size(); ++i) {
                cg::OnTheFlyCallSite call{g.call_sites[i], g.call_arguments[i],
                    g.call_results[i], g.call_instruction_indices[i], instance.context};
                calls.push_back({call, g.call_explicit_argument_offsets[i]});
                const auto& instruction = package_.codeObject(instance.code).cfg.program()[call.instruction_index];
                using M = bytecode::PythonSpecialMethod;
                const auto methods = instruction.protocol_methods;
                const bool formatting = bytecode::containsPythonMethod(methods, M::Format);
                const bool text = bytecode::containsPythonMethod(methods, M::Str);
                const bool repr = bytecode::containsPythonMethod(methods, M::Repr);
                if ((formatting || text || repr) &&
                    runtime_initialized_.insert({call.site.id, 0U}).second) {
                    runtime_conversion_sites_.insert(call.site.id);
                    for (const auto& receiver : g.protocol_receivers)
                        if (receiver.instruction_index == call.instruction_index)
                            for (const auto input : receiver.primary) {
                                auto spec = formatting ? receiver.secondary : std::vector<NodeId>{};
                                if (formatting && spec.empty()) {
                                    const auto empty = pta_.newValue();
                                    pta_.addAddressOf(empty, pta_.newObject());
                                    spec.push_back(empty);
                                }
                                runtime_conversions_.push_back({call, input, call.call_result,
                                    formatting ? "__format__" : text ? "__str__" : "__repr__", std::move(spec)});
                            }
                    changed = true;
                }
            }
            const auto& program = package_.codeObject(instance.code).cfg.program();
            for (std::size_t i = 0; i < program.size(); ++i)
                if (program[i].constant_string && !program[i].constant_string->empty() && g.allocated_objects[i])
                    nonempty_string_objects_.insert(g.allocated_objects[i]);
        }
        for (const auto& call : runtime_calls_) calls.push_back({call, 0U});
        for (const auto& [call, offset] : calls) {
            const auto objects = pta_.pointsTo(call.site.callee_value);
            for (const auto object : objects) {
                const auto builtin = runtime_builtins_.find(object);
                if (builtin == runtime_builtins_.end() ||
                    !runtime_initialized_.insert({call.site.id, object}).second) continue;
                const auto& name = builtin->second;
                std::vector<std::vector<NodeId>> args(call.actual_arguments.begin() + offset,
                    call.actual_arguments.end());
                modeled_call_results_.insert(call.site.id);
                changed = true;
                if (name == "slice") {
                    const auto result = runtimeAllocation(call);
                    pta_.bindFieldKey(result, pta_.internField(kPTASliceKeyFieldName));
                    pta_.addAddressOf(call.call_result, result);
                    continue;
                }
                if (name == "print" || name == "str" || name == "format") {
                    std::size_t count = args.size();
                    if (name != "print") count = std::min(count, std::size_t{1});
                    else if (!runtime_site_ids_.count(call.site.id)) {
                        const auto& op = package_.codeObject(call.site.caller).cfg.program()[call.instruction_index];
                        count -= std::min(count, op.keyword_names.size());
                    }
                    auto spec = name == "format" && args.size() > 1
                        ? args[1] : std::vector<NodeId>{};
                    if (name == "format" && spec.empty()) {
                        const auto empty = pta_.newValue();
                        pta_.addAddressOf(empty, pta_.newObject());
                        spec.push_back(empty);
                    }
                    for (std::size_t i = 0; i < count; ++i)
                        for (const auto input : args[i])
                            runtime_conversions_.push_back({call, input, call.call_result,
                                name == "format" ? "__format__" : "__str__", spec});
                    pta_.addAddressOf(call.call_result, runtimeAllocation(call));
                    continue;
                }
                if (name == "next") {
                    if (!args.empty()) for (const auto input : args.front()) {
                        pta_.addLoad(input, call.call_result);
                        runtime_iterations_.push_back({call, 0U, input, call.call_result});
                    }
                    if (args.size() > 1) for (const auto value : args[1]) pta_.addCopy(value, call.call_result);
                    continue;
                }
                const auto result_object = runtimeAllocation(call);
                pta_.addAddressOf(call.call_result, result_object);
                if (name == "list") list_objects_.insert(result_object);
                if (name == "list" || name == "tuple") sequence_objects_.insert(result_object);
                if (args.empty()) continue;
                NodeId element = 0U;
                if (name == "iter" && args.size() > 1) {
                    const auto callable = pta_.newValue();
                    for (const auto value : args[0]) pta_.addCopy(value, callable);
                    element = pta_.newValue();
                    runtimeCall(call, "sentinel iterator", object, callable, {}, element);
                } else if (name == "map") {
                    if (args.size() < 2) continue;
                    const auto mapper = pta_.newValue();
                    for (const auto value : args[0]) pta_.addCopy(value, mapper);
                    std::vector<std::vector<NodeId>> mapped_args;
                    for (std::size_t i = 1; i < args.size(); ++i)
                        mapped_args.push_back({runtimeElements(call, args[i])});
                    element = pta_.newValue();
                    runtimeCall(call, "map", object, mapper, std::move(mapped_args), element);
                } else {
                    element = runtimeElements(call, args[0]);
                    if (name == "iter")
                        pta_.addCopy(runtime_iterations_.back().iterator, call.call_result);
                }
                if (name == "enumerate") {
                    const auto pair = pta_.newValue();
                    const auto ordinal = pta_.newValue();
                    pta_.addAddressOf(pair, pta_.newObject());
                    pta_.addAddressOf(ordinal, pta_.newObject());
                    pta_.addFieldStore(ordinal, pair, pta_.internIndexField(0));
                    pta_.addFieldStore(element, pair, pta_.internIndexField(1));
                    pta_.addStore(ordinal, pair);
                    pta_.addStore(element, pair);
                    element = pair;
                }
                pta_.addStore(element, call.call_result);
                if (name == "list" || name == "tuple")
                    pta_.addFieldStore(element, call.call_result, kSummaryFieldId);
            }
        }
        for (const auto& iteration : runtime_iterations_) {
            if (iteration.input != 0U)
                changed = runtimeMethod(iteration.origin, iteration.input, "__iter__", iteration.iterator, facts) || changed;
            changed = runtimeMethod(iteration.origin, iteration.iterator, "__next__", iteration.element, facts) || changed;
        }
        for (const auto& conversion : runtime_conversions_) {
            const auto receivers = pta_.pointsTo(conversion.input);
            for (const auto receiver : receivers) {
                if (receiver == pta_.unknownObject()) continue;
                auto method = conversion.method;
                if (method == "__format__" && protocolTargets(receiver, pta_.internField(method), facts).empty()) {
                    bool may_be_empty = conversion.format_spec.empty();
                    for (const auto spec : conversion.format_spec) {
                        const auto& values = pta_.pointsTo(spec);
                        may_be_empty |= values.empty();
                        for (const auto value : values)
                            may_be_empty |= nonempty_string_objects_.count(value) == 0U;
                    }
                    // object.__format__ rejects a known nonempty format spec.
                    if (!may_be_empty) continue;
                    method = "__str__";
                }
                if (method == "__str__" && protocolTargets(receiver, pta_.internField(method), facts).empty())
                    method = "__repr__";
                if (protocolTargets(receiver, pta_.internField(method), facts).empty()) continue;
                const auto key = std::make_pair(conversion.input, receiver);
                auto node = runtime_receiver_values_.find(key);
                if (node == runtime_receiver_values_.end()) {
                    const auto value = pta_.newValue();
                    pta_.addAddressOf(value, receiver);
                    node = runtime_receiver_values_.emplace(key, value).first;
                    changed = true;
                }
                changed = runtimeMethod(conversion.origin, node->second, method, conversion.result, facts,
                    method == "__format__" ? conversion.format_spec : std::vector<NodeId>{}) || changed;
            }
        }
        return changed;
    }

    bool materializeExternalSummaries() {
        if (!external_summaries_) return false;
        bool changed = false;
        for (const auto& instance : constraints_) {
            const auto& g = instance.generated;
            for (std::size_t i = 0; i < g.call_sites.size(); ++i) {
                const auto& site = g.call_sites[i];
                const auto objects = pta_.pointsTo(site.callee_value);
                for (auto object : objects) {
                    const auto found = qualified_target_by_callable_object_.find(object);
                    if (found == qualified_target_by_callable_object_.end() ||
                        !external_summary_sites_.insert({site.id, found->second}).second) continue;
                    const auto& instruction = package_.codeObject(instance.code).cfg.program()
                        .at(g.call_instruction_indices[i]);
                    const auto offset = g.call_explicit_argument_offsets[i];
                    std::vector<std::vector<NodeId>> args(g.call_arguments[i].begin() + offset,
                        g.call_arguments[i].end());
                    const auto callbacks = external_summaries_->instantiate(found->second, pta_,
                        instruction, args, g.call_results[i]);
                    cg::OnTheFlyCallSite origin{site, g.call_arguments[i], g.call_results[i],
                        g.call_instruction_indices[i], instance.context};
                    for (std::size_t j = 0; j < callbacks.size(); ++j) {
                        const auto& callback = callbacks[j];
                        const auto role = "external-summary:" + found->second + ":" + std::to_string(j);
                        runtimeCall(origin, role, 0, callback.callee, callback.arguments, callback.result);
                        const auto index = runtime_call_keys_.at({site.id, role, 0});
                        external_callback_instructions_.emplace(runtime_calls_[index].site.id,
                            callback.instruction);
                    }
                    // Original fallback and unresolved coverage remain active.
                    changed = true;
                }
            }
        }
        return changed;
    }

    bool materializeRuntimeModels(const std::vector<AndersenPointerAnalysis::FieldFactView>& facts) {
        if (!has_runtime_models_) return false;
        bool changed = false;
        for (const auto& instance : constraints_) {
            const auto& g = instance.generated;
            for (std::size_t i = 0; i < g.call_sites.size(); ++i) {
                const auto& site = g.call_sites[i];
                for (const auto object : pta_.pointsTo(site.callee_value)) {
                    const auto target = qualified_target_by_callable_object_.find(object);
                    if (target == qualified_target_by_callable_object_.end()) continue;
                    if (!python::RuntimeModels::supports(target->second)) continue;
                    // Omit a module receiver introduced by LOAD_METHOD, but
                    // retain a decorator argument carried in the same slot.
                    std::size_t offset = 0U;
                    if (g.call_explicit_argument_offsets[i] != 0U)
                        for (const auto value : g.call_arguments[i].front())
                            for (const auto receiver : pta_.pointsTo(value)) {
                                const auto module = module_name_by_object_.find(receiver);
                                if (module != module_name_by_object_.end() &&
                                    target->second.substr(0, target->second.rfind('.')) == module->second)
                                    offset = g.call_explicit_argument_offsets[i];
                            }
                    const auto& instruction = package_.codeObject(instance.code).cfg.program()
                        .at(g.call_instruction_indices[i]);
                    const cg::OnTheFlyCallSite origin{site, g.call_arguments[i], g.call_results[i],
                        g.call_instruction_indices[i], instance.context};
                    changed = runtime_models_.observeCall(target->second, object,
                        instruction, origin, offset, pta_) || changed;
                }
            }
        }
        return runtime_models_.propagate(pta_, *this, facts) || changed;
    }

    bool materializeUnresolvedCallFallbacks(
        const std::vector<std::uint64_t>& unresolved_sites) {
        const std::unordered_set<std::uint64_t> unresolved(
            unresolved_sites.begin(), unresolved_sites.end());
        bool changed = materializeExternalModuleAttributes();
        changed = materializeExternalSummaries() || changed;
        changed = connectEntryDefaults() || changed;
        changed = materializeListMethods() || changed;
        const auto field_facts = pta_.fieldFacts();
        changed = materializeRuntimeModels(field_facts) || changed;
        changed = materializeRuntimeCalls(field_facts) || changed;
        changed = materializeSubscriptStores() || changed;
        changed = materializeSubscriptLoads() || changed;
        registerAttributeAccesses();
        changed = materializeAttributeAccesses(field_facts) || changed;

        for (auto& instance : constraints_) {
            auto& generated = instance.generated;
            for (std::size_t index = 0; index < generated.call_sites.size(); ++index) {
                const auto site = generated.call_sites[index].id;
                if (unresolved.count(site) == 0U) continue;
                auto& group = generated.call_sites[index].unresolved_group;
                auto selected_external = group.external_callee;
                for (const auto object : pta_.pointsTo(
                         generated.call_sites[index].callee_value)) {
                    const auto external =
                        external_callee_by_callable_object_.find(object);
                    if (external ==
                        external_callee_by_callable_object_.end())
                        continue;
                    if (selected_external ==
                        bytecode::PythonExternalCallee::None)
                        selected_external = external->second;
                    else if (selected_external != external->second)
                        selected_external =
                            bytecode::PythonExternalCallee::None;
                }
                if (selected_external != group.external_callee) {
                    group.external_callee = selected_external;
                    builder_.updateUnresolvedGroup(site, group);
                    changed = true;
                }
                if (materializePythonProtocolDispatch(
                        instance, index, field_facts))
                    changed = true;
                if (materializePropertyDispatch(
                        instance, index, field_facts))
                    changed = true;
                if (isPropertySetterCall(instance, index) &&
                    deferred_property_setter_sites_.insert(site).second) {
                    changed = true;
                    continue;
                }
                // Runtime builtins use the same selector and type lookup as
                // native protocol instructions. Only the receiver argument
                // participates; defaults and formatting arguments do not.
                const auto& runtime_callees = pta_.pointsTo(generated.call_sites[index].callee_value);
                const std::vector<ObjectId> runtime_objects(runtime_callees.begin(), runtime_callees.end());
                for (const auto object : runtime_objects) {
                    const auto model = builtin_method_by_callable_object_.find(object);
                    if (model == builtin_method_by_callable_object_.end()) continue;
                    const auto offset = generated.call_explicit_argument_offsets[index];
                    if (offset >= generated.call_arguments[index].size()) continue;
                    for (const auto value : generated.call_arguments[index][offset])
                        for (const auto receiver : pta_.pointsTo(value)) {
                            const auto selection = python::selectProtocolMethods(
                                model->second.operation, model->second.candidate_methods,
                                receiverProtocolFacts(receiver, model->second.candidate_methods, field_facts),
                                python::ReceiverProtocolFacts{});
                            changed = addSelectedProtocolTargets(receiver, selection.primary_methods,
                                generated.call_sites[index].callee_value, field_facts) || changed;
                        }
                }
                for (const auto object : pta_.pointsTo(
                         generated.call_sites[index].callee_value)) {
                    const auto method = list_methods_.find(object);
                    if (method == list_methods_.end() ||
                        !applied_list_methods_.insert({site, object}).second)
                        continue;
                    const auto& arguments = generated.call_arguments[index];
                    const auto explicit_offset =
                        generated.call_explicit_argument_offsets[index];
                    const auto argument_index = explicit_offset +
                        (method->second.name == "insert" ? 1U : 0U);
                    const auto receiver = pta_.newValue();
                    pta_.addAddressOf(receiver, method->second.receiver);
                    if (method->second.name == "pop") {
                        pta_.addLoad(receiver, generated.call_results[index]);
                        modeled_call_results_.insert(site);
                        changed = true;
                        continue;
                    }
                    if (argument_index >= arguments.size()) continue;
                    for (const auto value : arguments[argument_index]) {
                        if (method->second.name == "extend") {
                            const cg::OnTheFlyCallSite origin{generated.call_sites[index],
                                arguments, generated.call_results[index],
                                generated.call_instruction_indices[index], instance.context};
                            const auto element = runtimeElements(origin, {value});
                            pta_.addFieldStore(element, receiver, kSummaryFieldId);
                            pta_.addStore(element, receiver);
                        } else {
                            pta_.addFieldStore(value, receiver, kSummaryFieldId);
                            pta_.addStore(value, receiver);
                        }
                    }
                    changed = true;
                }
                const bool first_fallback = materialized_call_fallback_sites_.insert(site).second;
                std::vector<ObjectId> pending_callees;
                for (const auto object : pta_.pointsTo(generated.call_sites[index].callee_value))
                    if (materialized_callee_objects_.insert({site, object}).second)
                        pending_callees.push_back(object);
                if (!first_fallback && pending_callees.empty()) continue;
                const auto instruction = generated.call_instruction_indices[index];
                if (instruction >= generated.allocated_objects.size())
                    throw std::logic_error(
                        "unresolved PTA call-site instruction is out of range");
                const auto allocation = generated.allocated_objects[instruction];
                const auto& semantic_instruction =
                    package_.codeObject(instance.code).cfg.program()[instruction];
                bool modeled_result = modeled_call_results_.count(site) != 0U ||
                    semantic_instruction.slice_creation ||
                    semantic_instruction.collection_copy ||
                    python::hasIntrinsicProtocolResult(
                        semantic_instruction.opcode);
                bool has_unmodeled_callee = false;
                const auto& callee_objects = pta_.pointsTo(
                    generated.call_sites[index].callee_value);
                if (callee_objects.empty()) has_unmodeled_callee = true;
                for (const auto object : pending_callees) {
                    const auto class_body = class_body_by_object_.find(object);
                    if (class_body != class_body_by_object_.end()) {
                        const auto model = class_models_.find(class_body->second);
                        if (model == class_models_.end())
                            throw std::logic_error(
                                "class object has no registered class model");
                        if (allocation == 0U)
                            throw std::logic_error(
                                "class call has no result allocation");
                        ensureAllocatedClassInstance(model->second, allocation);
                        pta_.addAddressOf(generated.call_results[index], allocation);
                        extra_object_origins_.push_back(
                            {allocation, PTAObjectOriginKind::ClassInstance,
                             class_body->second, 0U, instance.context});
                        modeled_result = true;
                        continue;
                    }
                    const auto super_owner =
                        super_owner_by_callable_object_.find(object);
                    if (super_owner != super_owner_by_callable_object_.end()) {
                        if (allocation == 0U)
                            throw std::logic_error(
                                "super call has no result allocation");
                        materializeSuperProxy(super_owner->second, allocation);
                        pta_.addAddressOf(
                            generated.call_results[index], allocation);
                        modeled_result = true;
                        continue;
                    }
                    if (runtime_builtins_.count(object) != 0U || list_methods_.count(object) != 0U) {
                        modeled_result = true;
                        continue;
                    }
                    if (getattr_callable_objects_.count(object) != 0U) {
                        // The shared attribute service supplies this result.
                        modeled_result = true;
                        continue;
                    }
                    if (setattr_callable_objects_.count(object) != 0U) {
                        if (allocation != 0U)
                            pta_.addAddressOf(generated.call_results[index], allocation);
                        modeled_result = true;
                        continue;
                    }
                    if (identity_decorator_objects_.count(object) != 0U) {
                        for (const auto& argument :
                             generated.call_arguments[index])
                            for (const auto value : argument) {
                                if (static_decorator_objects_.count(object) != 0U ||
                                    class_decorator_objects_.count(object) != 0U)
                                    for (const auto function : pta_.pointsTo(value)) {
                                        const auto target = function_targets_.find(function);
                                        if (target != function_targets_.end()) {
                                            if (static_decorator_objects_.count(object) != 0U)
                                                static_method_codes_.insert(target->second.code);
                                            else class_method_codes_.insert(target->second.code);
                                        }
                                    }
                                pta_.addCopy(
                                    value, generated.call_results[index]);
                            }
                        modeled_result = true;
                        continue;
                    }
                    if (property_constructor_objects_.count(object) != 0U) {
                        if (allocation == 0U)
                            throw std::logic_error(
                                "property call has no result allocation");
                        materializePropertyConstructor(
                            generated, index, allocation);
                        pta_.addAddressOf(
                            generated.call_results[index], allocation);
                        modeled_result = true;
                        continue;
                    }
                    const auto property_setter =
                        property_by_setter_callable_.find(object);
                    if (property_setter !=
                        property_by_setter_callable_.end()) {
                        materializePropertySetter(
                            generated, index, property_setter->second);
                        pta_.addAddressOf(
                            generated.call_results[index],
                            property_setter->second);
                        modeled_result = true;
                        continue;
                    }
                    const auto builtin_method =
                        builtin_method_by_callable_object_.find(object);
                    if (builtin_method !=
                        builtin_method_by_callable_object_.end()) {
                        generated.call_sites[index].unresolved_group = {
                            cg::UnresolvedCalleeKind::PythonProtocol,
                            builtin_method->second.operation,
                            builtin_method->second.candidate_methods,
                            generated.call_sites[index].unresolved_group
                                .external_callee,
                        };
                        builder_.updateUnresolvedGroup(
                            generated.call_sites[index].id,
                            generated.call_sites[index].unresolved_group);
                        has_unmodeled_callee = true;
                        continue;
                    }
                    has_unmodeled_callee = true;
                }
                if (modeled_result) modeled_call_results_.insert(site);
                if (!modeled_result && allocation != 0U)
                    pta_.addAddressOf(generated.call_results[index], allocation);
                if (has_unmodeled_callee && !modeled_result)
                    pta_.addUnknown(generated.call_results[index]);
                changed = true;
            }
        }
        if (changed) pta_.solve();
        return changed;
    }

    bool connectEntryDefaults() {
        bool changed = false;
        for (const auto code_id : external_entry_points_) {
            const auto activation = activations_.find({code_id, 0U});
            const auto functions = function_values_.find(code_id);
            if (activation == activations_.end() || functions == function_values_.end())
                continue;
            const auto& code = package_.codeObject(code_id);
            const auto& formals = activation->second.formal_parameters;
            const auto owner = class_models_.find(code.parent);
            if (owner != class_models_.end() && !formals.empty() &&
                entry_receiver_codes_.count(code_id) == 0U) {
                NodeId receiver = 0U;
                if (class_method_codes_.count(code_id) != 0U) {
                    receiver = owner->second.class_binding;
                } else if (static_method_codes_.count(code_id) == 0U) {
                    // Wait for a decorated class member to resolve before
                    // choosing an instance or class receiver. Solver facts
                    // cannot be retracted after a decorator is discovered.
                    const auto matches = [&](NodeId value) {
                        for (const auto object : pta_.pointsTo(value)) {
                            const auto target = function_targets_.find(object);
                            if (target != function_targets_.end() && target->second.code == code_id)
                                return true;
                        }
                        return false;
                    };
                    for (const auto& [field, value] : owner->second.instance_definitions) {
                        static_cast<void>(field);
                        if (matches(value)) receiver = owner->second.instance_binding;
                        for (const auto object : pta_.pointsTo(value)) {
                            const auto property = property_models_.find(object);
                            if (property == property_models_.end()) continue;
                            for (const auto getter : property->second.getters)
                                if (matches(getter)) receiver = owner->second.instance_binding;
                            for (const auto setter : property->second.setters)
                                if (matches(setter)) receiver = owner->second.instance_binding;
                        }
                    }
                }
                if (receiver != 0U) {
                    pta_.addCopy(receiver, formals.front());
                    entry_receiver_codes_.insert(code_id);
                    changed = true;
                }
            }
            for (const auto function : functions->second) {
                if (!entry_default_values_.insert({code_id, function}).second)
                    continue;
                const auto defaults = pta_.newValue();
                pta_.addFieldLoad(function, pta_.internField("__defaults__"), defaults);
                pending_entry_defaults_.push_back({code_id, defaults});
                // Keyword defaults use the existing summary-field abstraction.
                const auto keywords = pta_.newValue();
                const auto values = pta_.newValue();
                pta_.addFieldLoad(function, pta_.internField("__kwdefaults__"), keywords);
                pta_.addFieldLoad(keywords, kSummaryFieldId, values);
                for (std::size_t i = code.argument_count;
                     i < code.argument_count + code.keyword_only_argument_count &&
                     i < formals.size(); ++i)
                    pta_.addCopy(values, formals[i]);
                changed = true;
            }
        }
        pta_.solve();
        for (const auto& [code_id, defaults] : pending_entry_defaults_) {
            const auto& code = package_.codeObject(code_id);
            const auto& formals = activations_.at({code_id, 0U}).formal_parameters;
            for (const auto object : pta_.pointsTo(defaults)) {
                if (!wired_entry_default_objects_.insert({code_id, object}).second)
                    continue;
                const auto tuple = pta_.newValue();
                pta_.addAddressOf(tuple, object);
                const auto size = sequence_sizes_.find(object);
                const auto count = size == sequence_sizes_.end()
                    ? code.argument_count : std::min(code.argument_count, size->second);
                for (std::size_t i = 0; i < count; ++i) {
                    const auto formal = code.argument_count - count + i;
                    if (formal >= formals.size()) break;
                    pta_.addFieldLoad(tuple, size == sequence_sizes_.end()
                        ? kSummaryFieldId : pta_.internIndexField(i), formals[formal]);
                }
                changed = true;
            }
        }
        return changed;
    }

    bool materializeListMethods() {
        bool changed = false;
        const auto bind = [&](ObjectId receiver, const std::string& name, NodeId result) {
            if (list_objects_.count(receiver) == 0U ||
                (name != "append" && name != "extend" && name != "insert" && name != "pop")) return;
            const auto field = pta_.internField(name);
            const auto key = std::make_pair(receiver, field);
            auto found = list_callable_objects_.find(key);
            if (found == list_callable_objects_.end()) {
                const auto callable = pta_.newObject();
                found = list_callable_objects_.emplace(key, callable).first;
                list_methods_.emplace(callable, ListMethod{receiver, name});
                // Methods belong to the named namespace, not the element relation.
                pta_.addFieldAddress(receiver, field, callable);
            }
            if (list_method_values_.insert({result, found->second}).second) {
                pta_.addAddressOf(result, found->second);
                changed = true;
            }
        };
        for (const auto& instance : constraints_) {
            const auto& generated = instance.generated;
            const auto& program = package_.codeObject(instance.code).cfg.program();
            for (std::size_t index = 0; index < program.size(); ++index)
                for (const auto base : generated.attribute_load_bases[index])
                    for (const auto receiver : pta_.pointsTo(base))
                        bind(receiver, program[index].symbol, generated.value_nodes[index]);
        }
        // Literal getattr and ordinary attribute access resolve the same model.
        for (const auto& [site, read] : attribute_reads_) {
            static_cast<void>(site);
            for (const auto field : attributeNames(read).fields)
                for (const auto base : read.receivers)
                    for (const auto receiver : pta_.pointsTo(base))
                        bind(receiver, std::string(pta_.debugField(field)), read.result);
        }
        if (changed) pta_.solve();
        return changed;
    }

    bool materializeExternalModuleAttributes() {
        bool changed = false;
        for (const auto& instance : constraints_) {
            const auto& generated = instance.generated;
            const auto& program = package_.codeObject(instance.code)
                                      .cfg.program();
            for (std::size_t index = 0;
                 index < generated.attribute_load_bases.size(); ++index) {
                if (generated.attribute_load_bases[index].empty() ||
                    program[index].symbol.empty())
                    continue;
                const auto field = pta_.internField(program[index].symbol);
                for (const auto base :
                     generated.attribute_load_bases[index])
                    for (const auto object : pta_.pointsTo(base)) {
                        const auto module =
                            module_name_by_object_.find(object);
                        if (module == module_name_by_object_.end()) continue;
                        if (analyzed_module_names_.count(module->second) != 0U)
                            continue;
                        if (module->second == "builtins") {
                            const auto builtin = builtinCallable(program[index].symbol);
                            if (builtin != 0U && builtin_module_fields_.insert({object, field}).second) {
                                pta_.addFieldAddress(object, field, builtin);
                                changed = true;
                            }
                        }
                        const auto external = python::moduleAttributeCallee(
                            module->second, program[index].symbol);
                        const auto qualified_target =
                            module->second + "." + program[index].symbol;
                        has_runtime_models_ |= python::RuntimeModels::supports(qualified_target);
                        if (external ==
                                bytecode::PythonExternalCallee::None &&
                            !python::RuntimeModels::supports(qualified_target) &&
                            requested_external_targets_.count(
                                qualified_target) == 0U)
                            continue;
                        const auto key = std::make_pair(object, field);
                        auto callable =
                            external_callable_objects_.find(key);
                        if (callable == external_callable_objects_.end()) {
                            const auto callable_object = pta_.newObject();
                            callable = external_callable_objects_
                                           .emplace(key, callable_object)
                                           .first;
                            if (external !=
                                bytecode::PythonExternalCallee::None)
                                external_callee_by_callable_object_.emplace(
                                    callable_object, external);
                            qualified_target_by_callable_object_.emplace(
                                callable_object, qualified_target);
                            pta_.addFieldAddress(
                                object, field, callable_object);
                            changed = true;
                        }
                    }
            }
        }
        if (changed) pta_.solve();
        return changed;
    }

    void collectObservations(PackageAnalysisObservations& observations) const {
        observations = {};
        std::unordered_set<FieldId> observed_attribute_fields;
        for (const auto& instance : constraints_) {
            const auto code_id = instance.code;
            const auto context = instance.context;
            const auto& generated = instance.generated;
            for (const auto& [source, target] :
                 generated.semantic_builder_copy_edges)
                observations.semantic_builder_copy_edges.push_back(
                    {source, target});
            for (std::size_t index = 0; index < generated.value_nodes.size(); ++index) {
                const auto value = generated.value_nodes[index];
                const auto& objects = pta_.pointsTo(value);
                std::vector<ObjectId> sorted(objects.begin(), objects.end());
                std::sort(sorted.begin(), sorted.end());
                observations.points_to.push_back(
                    {code_id, index, value, std::move(sorted), context});
                if (index < generated.secondary_value_nodes.size() &&
                    generated.secondary_value_nodes[index] != 0U) {
                    const auto secondary =
                        generated.secondary_value_nodes[index];
                    const auto& secondary_objects = pta_.pointsTo(secondary);
                    std::vector<ObjectId> secondary_sorted(
                        secondary_objects.begin(), secondary_objects.end());
                    std::sort(secondary_sorted.begin(),
                              secondary_sorted.end());
                    observations.points_to.push_back(
                        {code_id, index, secondary,
                         std::move(secondary_sorted), context, 1U});
                }
                if (index < generated.allocated_objects.size() &&
                    generated.allocated_objects[index] != 0U)
                    observations.object_origins.push_back(
                        {generated.allocated_objects[index],
                         PTAObjectOriginKind::Instruction, code_id, index,
                         context});
            }
            for (std::size_t index = 0;
                 index < generated.attribute_load_bases.size(); ++index) {
                std::vector<ObjectId> objects;
                const auto append_objects = [&](const auto& bases) {
                    for (const auto base : bases)
                        for (const auto object : pta_.pointsTo(base))
                            if (std::find(objects.begin(), objects.end(), object) ==
                                objects.end())
                                objects.push_back(object);
                };
                append_objects(generated.attribute_load_bases[index]);
                append_objects(generated.attribute_store_bases[index]);
                if (objects.empty()) continue;
                std::sort(objects.begin(), objects.end());
                observations.heap_bases.push_back(
                    {code_id, index, context, std::move(objects)});
            }
            const auto& program = package_.codeObject(code_id).cfg.program();
            for (std::size_t index = 0; index < program.size(); ++index) {
                const auto field = pta_.findField(program[index].symbol);
                if (field != 0U &&
                    observed_attribute_fields.insert(field).second)
                    observations.attribute_field_names.push_back(
                        {field, std::string(pta_.debugField(field))});
                if (!generated.attribute_load_bases[index].empty())
                    observations.attribute_accesses.push_back({
                        code_id, index, context,
                        PTAAttributeAccessKind::Load, field,
                        generated.attribute_load_bases[index],
                        {generated.value_nodes[index]},
                    });
                if (!generated.attribute_store_bases[index].empty())
                    observations.attribute_accesses.push_back({
                        code_id, index, context,
                        PTAAttributeAccessKind::Store, field,
                        generated.attribute_store_bases[index],
                        generated.attribute_store_values[index],
                    });
                if (!generated.element_load_bases[index].empty())
                    observations.element_loads.push_back({
                        code_id, index, context,
                        generated.element_load_bases[index],
                        generated.element_load_keys[index],
                        {generated.value_nodes[index]},
                    });
                if (!generated.subscript_store_bases[index].empty())
                    observations.subscript_stores.push_back({
                        code_id, index, context,
                        generated.subscript_store_bases[index],
                        generated.subscript_store_keys[index],
                        generated.subscript_store_values[index],
                    });
            }
            for (std::size_t index = 0; index < generated.formal_parameters.size(); ++index)
                for (const auto object : pta_.pointsTo(generated.formal_parameters[index]))
                    observations.object_origins.push_back(
                        {object, PTAObjectOriginKind::Parameter, code_id, index,
                         context});
            for (std::size_t index = 0; index < generated.call_sites.size(); ++index) {
                observations.call_sites.push_back({
                    generated.call_sites[index].id,
                    code_id,
                    generated.call_instruction_indices[index],
                    context,
                    generated.call_results[index],
                    generated.call_arguments[index],
                    generated.call_explicit_argument_offsets[index],
                    generated.call_sites[index].callee_value,
                    generated.call_callee_inputs[index],
                });
                const auto& call_site = generated.call_sites[index];
                const auto typed_target =
                    python::externalCalleeQualifiedTarget(
                        call_site.unresolved_group.external_callee);
                if (!typed_target.empty())
                    observations.external_calls.push_back({
                        call_site.id, code_id,
                        generated.call_instruction_indices[index], context,
                        std::string(typed_target),
                    });
                for (const auto object :
                     pta_.pointsTo(call_site.callee_value)) {
                    const auto target =
                        qualified_target_by_callable_object_.find(object);
                    if (target !=
                        qualified_target_by_callable_object_.end())
                        observations.external_calls.push_back({
                            call_site.id, code_id,
                            generated.call_instruction_indices[index],
                            context, target->second,
                        });
                }
            }
            for (const auto& request : generated.import_requests)
                observations.import_requests.push_back({
                    code_id, request.instruction_index, context,
                    request.module, request.from_names,
                    request.relative_name_valid, request.lexical_module,
                    request.relative_level,
                });
        }
        for (const auto& call : runtime_calls_)
            observations.call_sites.push_back({call.site.id, call.site.caller,
                call.instruction_index, call.caller_context, call.call_result,
                call.actual_arguments, 0U, call.site.callee_value, {call.site.callee_value}});
        observations.object_origins.insert(observations.object_origins.end(),
                                           extra_object_origins_.begin(),
                                           extra_object_origins_.end());
        for (const auto& [object, name] : module_name_by_object_)
            observations.module_objects.push_back({object, name});
        for (const auto& fact : pta_.contentFacts())
            observations.contents.push_back({fact.base, fact.object});
        std::unordered_set<FieldId> observed_fields;
        for (const auto& fact : pta_.fieldFacts()) {
            observations.fields.push_back({fact.base, fact.field, fact.object});
            if (observed_fields.insert(fact.field).second)
                observations.field_names.push_back(
                    {fact.field, std::string(pta_.debugField(fact.field))});
        }
        std::sort(observations.field_names.begin(), observations.field_names.end(),
                  [](const auto& first, const auto& second) {
                      return first.field < second.field;
                  });
        std::sort(observations.attribute_field_names.begin(),
                  observations.attribute_field_names.end(),
                  [](const auto& first, const auto& second) {
                      return first.field < second.field;
                  });
        std::sort(observations.module_objects.begin(),
                  observations.module_objects.end(),
                  [](const auto& first, const auto& second) {
                      return std::tie(first.object, first.name) <
                          std::tie(second.object, second.name);
                  });
        const auto value_order = [](const PTAValueObservation& first,
                                    const PTAValueObservation& second) {
            return std::tie(first.code, first.context,
                            first.instruction_index, first.output_index) <
                   std::tie(second.code, second.context,
                            second.instruction_index, second.output_index);
        };
        const auto origin_order = [](const PTAObjectOrigin& first,
                                     const PTAObjectOrigin& second) {
            return std::tie(first.object, first.kind, first.code, first.context,
                            first.index) <
                   std::tie(second.object, second.kind, second.code,
                            second.context, second.index);
        };
        const auto site_order = [](const PackageCallSiteObservation& first,
                                   const PackageCallSiteObservation& second) {
            return std::tie(first.code, first.context, first.instruction_index,
                            first.site) <
                   std::tie(second.code, second.context,
                            second.instruction_index, second.site);
        };
        std::sort(observations.points_to.begin(), observations.points_to.end(), value_order);
        std::sort(
            observations.semantic_builder_copy_edges.begin(),
            observations.semantic_builder_copy_edges.end(),
            [](const auto& first, const auto& second) {
                return std::tie(first.source, first.target) <
                    std::tie(second.source, second.target);
            });
        observations.semantic_builder_copy_edges.erase(
            std::unique(
                observations.semantic_builder_copy_edges.begin(),
                observations.semantic_builder_copy_edges.end(),
                [](const auto& first, const auto& second) {
                    return first.source == second.source &&
                        first.target == second.target;
                }),
            observations.semantic_builder_copy_edges.end());
        std::sort(observations.object_origins.begin(), observations.object_origins.end(),
                  origin_order);
        observations.object_origins.erase(
            std::unique(observations.object_origins.begin(),
                        observations.object_origins.end(),
                        [](const PTAObjectOrigin& first, const PTAObjectOrigin& second) {
                            return first.object == second.object && first.kind == second.kind &&
                                   first.code == second.code && first.context == second.context &&
                                   first.index == second.index;
                        }),
            observations.object_origins.end());
        std::sort(observations.call_sites.begin(), observations.call_sites.end(), site_order);
        std::sort(
            observations.external_calls.begin(),
            observations.external_calls.end(),
            [](const auto& first, const auto& second) {
                return std::tie(
                           first.code, first.context,
                           first.instruction_index, first.site,
                           first.qualified_target) <
                       std::tie(
                           second.code, second.context,
                           second.instruction_index, second.site,
                           second.qualified_target);
            });
        observations.external_calls.erase(
            std::unique(
                observations.external_calls.begin(),
                observations.external_calls.end(),
                [](const auto& first, const auto& second) {
                    return first.site == second.site &&
                           first.code == second.code &&
                           first.instruction_index ==
                               second.instruction_index &&
                           first.context == second.context &&
                           first.qualified_target ==
                               second.qualified_target;
                }),
            observations.external_calls.end());
        observations.callable_objects = callable_objects_;
        std::sort(
            observations.callable_objects.begin(),
            observations.callable_objects.end(),
            [](const auto& first, const auto& second) {
                return std::tie(first.object, first.function, first.code,
                                first.defining_code, first.instruction_index,
                                first.defining_context) <
                       std::tie(second.object, second.function, second.code,
                                second.defining_code, second.instruction_index,
                                second.defining_context);
            });
        observations.callable_objects.erase(
            std::unique(
                observations.callable_objects.begin(),
                observations.callable_objects.end(),
                [](const auto& first, const auto& second) {
                    return first.object == second.object &&
                           first.function == second.function &&
                           first.code == second.code &&
                           first.defining_code == second.defining_code &&
                           first.instruction_index == second.instruction_index &&
                           first.defining_context == second.defining_context;
                }),
            observations.callable_objects.end());
        observations.call_activations = call_activations_;
        std::sort(observations.call_activations.begin(),
                  observations.call_activations.end(),
                  [](const auto& first, const auto& second) {
                      return std::tie(
                                 first.site, first.caller,
                                 first.instruction_index,
                                 first.caller_context, first.target,
                                 first.context) <
                             std::tie(
                                 second.site, second.caller,
                                 second.instruction_index,
                                 second.caller_context, second.target,
                                 second.context);
                  });
        observations.call_activations.erase(
            std::unique(
                observations.call_activations.begin(),
                observations.call_activations.end(),
                [](const auto& first, const auto& second) {
                    return first.site == second.site &&
                           first.caller == second.caller &&
                           first.instruction_index ==
                               second.instruction_index &&
                           first.caller_context == second.caller_context &&
                           first.target == second.target &&
                           first.context == second.context &&
                           first.bindings == second.bindings;
                }),
            observations.call_activations.end());
        observations.eager_code_executions = eager_code_executions_;
        std::sort(
            observations.eager_code_executions.begin(),
            observations.eager_code_executions.end(),
            [](const auto& first, const auto& second) {
                return std::tie(first.source, first.source_context,
                                first.instruction_index, first.target,
                                first.target_context) <
                       std::tie(second.source, second.source_context,
                                second.instruction_index, second.target,
                                second.target_context);
            });
        observations.eager_code_executions.erase(
            std::unique(
                observations.eager_code_executions.begin(),
                observations.eager_code_executions.end(),
                [](const auto& first, const auto& second) {
                    return first.source == second.source &&
                           first.instruction_index ==
                               second.instruction_index &&
                           first.source_context == second.source_context &&
                           first.target == second.target &&
                           first.target_context == second.target_context;
                }),
            observations.eager_code_executions.end());
        std::sort(
            observations.import_requests.begin(),
            observations.import_requests.end(),
            [](const auto& first, const auto& second) {
                return std::tie(first.source, first.source_context,
                                first.instruction_index, first.module,
                                first.from_names, first.relative_name_valid,
                                first.lexical_module, first.relative_level) <
                       std::tie(second.source, second.source_context,
                                second.instruction_index, second.module,
                                second.from_names, second.relative_name_valid,
                                second.lexical_module, second.relative_level);
            });
        observations.import_requests.erase(
            std::unique(
                observations.import_requests.begin(),
                observations.import_requests.end(),
                [](const auto& first, const auto& second) {
                    return first.source == second.source &&
                           first.instruction_index == second.instruction_index &&
                           first.source_context == second.source_context &&
                           first.module == second.module &&
                           first.from_names == second.from_names &&
                           first.relative_name_valid == second.relative_name_valid &&
                           first.lexical_module == second.lexical_module &&
                           first.relative_level == second.relative_level;
                }),
            observations.import_requests.end());
    }

    struct ClassModel {
        std::vector<ObjectId> class_objects;
        NodeId class_binding{};
        ObjectId instance_object{};
        NodeId instance_binding{};
        std::vector<std::pair<FieldId, NodeId>> instance_definitions;
        std::vector<std::pair<FieldId, NodeId>> own_instance_definitions;
        std::vector<std::pair<ObjectId, NodeId>> allocated_instance_bindings;
        std::vector<CodeObjectId> base_class_bodies;
        cg::CallableTarget instance_call_target{};
        cg::CallableTarget own_constructor_target{};
        cg::CallableTarget resolved_constructor_target{};
        std::vector<NodeId> base_candidate_values;
        CodeObjectId metaclass_body{};
    };

    struct PropertyModel {
        std::vector<NodeId> getters;
        std::vector<NodeId> setters;
        ObjectId setter_callable{};
    };

    void materializePropertyConstructor(
        const PTAConstraintResult& generated, std::size_t call_index,
        ObjectId descriptor) {
        auto model = property_models_.find(descriptor);
        if (model == property_models_.end()) {
            const auto setter_callable = pta_.newObject();
            model = property_models_.emplace(
                descriptor,
                PropertyModel{{}, {}, setter_callable}).first;
            property_by_setter_callable_.insert_or_assign(
                setter_callable, descriptor);
            pta_.addFieldAddress(
                descriptor,
                pta_.internField(kPropertySetterMethodName),
                setter_callable);
        }
        if (!generated.call_arguments[call_index].empty())
            for (const auto getter :
                 generated.call_arguments[call_index].front())
                if (std::find(model->second.getters.begin(),
                              model->second.getters.end(), getter) ==
                    model->second.getters.end())
                    model->second.getters.push_back(getter);
    }

    void materializePropertySetter(
        const PTAConstraintResult& generated, std::size_t call_index,
        ObjectId descriptor) {
        auto& model = property_models_.at(descriptor);
        for (const auto& argument : generated.call_arguments[call_index])
            for (const auto setter : argument)
                if (std::find(model.setters.begin(), model.setters.end(),
                              setter) == model.setters.end())
                    model.setters.push_back(setter);
    }

    bool materializePropertyDispatch(const ConstraintInstance& instance,
                                     std::size_t call_index,
                                     const std::vector<
                                         AndersenPointerAnalysis::FieldFactView>&
                                         facts) {
        const auto& generated = instance.generated;
        const python::AttributeAccess* access = nullptr;
        const auto read = attribute_reads_.find(generated.call_sites[call_index].id);
        const bool load = read != attribute_reads_.end();
        python::AttributeNames names;
        if (load) {
            access = &read->second;
            names = attributeNames(read->second);
        }
        else if (const auto write = attribute_writes_.find(generated.call_sites[call_index].id);
                 write != attribute_writes_.end()) {
            access = &write->second;
            names = attributeNames(write->second);
        }
        if (access == nullptr) return false;

        bool changed = false;
        for (const auto base : access->receivers)
            for (const auto base_object : pta_.pointsTo(base)) {
                if (!load && !bytecode::containsPythonMethod(
                        attributeStoreSelection(*access, base_object, facts, true).primary_methods,
                        bytecode::PythonSpecialMethod::SetDescriptor)) continue;
                const auto begin = std::lower_bound(facts.begin(), facts.end(), base_object,
                    [](const auto& fact, ObjectId wanted) { return fact.base < wanted; });
                for (auto current = begin; current != facts.end() && current->base == base_object; ++current) {
                    const auto& fact = *current;
                    if (!attributeNameMatches(*access, names, fact.field)) continue;
                    const auto property = property_models_.find(fact.object);
                    if (property == property_models_.end()) continue;
                    const auto& targets = load
                        ? property->second.getters
                        : property->second.setters;
                    for (const auto target : targets) {
                        // Preserve the receiver that selected this accessor;
                        // a polymorphic lookup does not pass all receivers to
                        // every getter or setter.
                        for (const auto object : pta_.pointsTo(target)) {
                            const auto callable = function_targets_.find(object);
                            if (callable != function_targets_.end())
                                changed = attribute_receiver_calls_.insert({
                                    generated.call_sites[call_index].id,
                                    callable->second.code, base_object}).second || changed;
                        }
                        const auto key = std::make_pair(
                            generated.call_sites[call_index].id, target);
                        if (std::find(materialized_property_dispatches_.begin(),
                                      materialized_property_dispatches_.end(),
                                      key) !=
                            materialized_property_dispatches_.end())
                            continue;
                        materialized_property_dispatches_.push_back(key);
                        pta_.addCopy(
                            target,
                            generated.call_sites[call_index].callee_value);
                        changed = true;
                    }
                }
            }
        return changed;
    }

    bool isPropertySetterCall(const ConstraintInstance& instance,
                              std::size_t call_index) const {
        const auto instruction_index =
            instance.generated.call_instruction_indices[call_index];
        const auto& program = package_.codeObject(instance.code).cfg.program();
        for (auto index = instruction_index; index != 0U;) {
            --index;
            const auto& instruction = program[index];
            if (instruction.opcode == bytecode::SemanticOpcode::LoadAttribute)
                return instruction.symbol == kPropertySetterMethodName;
            if (instruction.opcode == bytecode::SemanticOpcode::Call)
                return false;
        }
        return false;
    }

    void wireMetaclassConstructor(
        const ActivationKey& activation_key,
        const cg::CallableBodySummary& body,
        CodeObjectId constructed_class) {
        if (metaclass_constructor_dispatch_objects_.count(activation_key) != 0U)
            return;
        const auto constructor =
            constructor_targets_by_class_body_.find(constructed_class);
        if (constructor == constructor_targets_by_class_body_.end()) return;
        const auto& program = package_.codeObject(activation_key.code).cfg.program();
        for (const auto& site : body.call_sites) {
            if (program[site.instruction_index].opcode !=
                bytecode::SemanticOpcode::Call)
                continue;
            bool calls_runtime_constructor = false;
            for (auto index = site.instruction_index; index != 0U;) {
                --index;
                const auto& instruction = program[index];
                if (instruction.opcode ==
                        bytecode::SemanticOpcode::LoadAttribute) {
                    calls_runtime_constructor =
                        instruction.symbol == kCallSpecialMethodName;
                    break;
                }
                if (instruction.opcode == bytecode::SemanticOpcode::Call)
                    break;
            }
            if (!calls_runtime_constructor) continue;
            const auto dispatch_object = pta_.newObject();
            builder_.registerCallable(dispatch_object, constructor->second);
            pta_.addAddressOf(site.site.callee_value, dispatch_object);
            metaclass_constructor_dispatch_objects_.insert_or_assign(
                activation_key, dispatch_object);
            return;
        }
    }

    NodeId ensureAllocatedClassInstance(ClassModel& model,
                                        ObjectId instance_object) {
        modeled_receiver_objects_.insert(instance_object);
        protocol_classes_.insert_or_assign(instance_object, model.class_binding);
        if (instance_object == model.instance_object)
            return model.instance_binding;
        const auto existing = std::find_if(
            model.allocated_instance_bindings.begin(),
            model.allocated_instance_bindings.end(),
            [&](const auto& entry) {
                return entry.first == instance_object;
            });
        if (existing != model.allocated_instance_bindings.end())
            return existing->second;

        const auto binding = pta_.newValue();
        pta_.addAddressOf(binding, instance_object);
        for (const auto& [field, definition] : model.instance_definitions)
            pta_.addFieldStore(definition, binding, field);
        model.allocated_instance_bindings.emplace_back(
            instance_object, binding);
        if (model.instance_call_target.code != 0U)
            builder_.assignCallable(
                instance_object, model.instance_call_target);
        return binding;
    }

    python::RuntimeObjectInfo objectInfo(ObjectId object) const override {
        python::RuntimeObjectInfo info;
        const auto function = function_targets_.find(object);
        info.function = function != function_targets_.end();
        info.class_object = class_body_by_object_.count(object) != 0U;
        info.ordinary_method = info.function &&
            !static_method_codes_.count(function->second.code) &&
            !class_method_codes_.count(function->second.code);
        info.list = list_objects_.count(object) != 0U;
        const auto type = protocol_classes_.find(object);
        if (type != protocol_classes_.end())
            for (const auto cls : pta_.pointsTo(type->second))
                info.instance |= class_body_by_object_.count(cls) != 0U;
        return info;
    }

    std::vector<ObjectId> specialMethods(ObjectId receiver, FieldId field,
                                        const python::RuntimeHeap& heap) override {
        return protocolTargets(receiver, field, heap);
    }

    python::InstanceFields instanceFields() const override {
        python::InstanceFields fields;
        for (const auto& [site, write] : attribute_writes_) {
            const auto names = attributeNames(write);
            for (const auto base : write.receivers)
                for (const auto receiver : pta_.pointsTo(base)) {
                    fields[receiver].insert(names.fields.begin(), names.fields.end());
                    if (names.unresolved) fields[receiver].insert(0U);
                }
        }
        return fields;
    }

    void initializeObject(ObjectId object, ObjectId exemplar,
                          const cg::OnTheFlyCallSite& origin) override {
        ClassModel* model = nullptr;
        const auto type = protocol_classes_.find(exemplar);
        if (type != protocol_classes_.end())
            for (const auto cls : pta_.pointsTo(type->second)) {
                const auto body = class_body_by_object_.find(cls);
                if (body != class_body_by_object_.end()) model = &class_models_.at(body->second);
            }
        if (model) ensureAllocatedClassInstance(*model, object);
        else if (list_objects_.count(exemplar)) {
            list_objects_.insert(object);
            sequence_objects_.insert(object);
        }
        extra_object_origins_.push_back({object, PTAObjectOriginKind::Instruction,
            origin.site.caller, origin.instruction_index, origin.caller_context});
    }

    bool invokeMethod(const cg::OnTheFlyCallSite& origin, NodeId receiver,
        const std::string& method, NodeId result, const python::RuntimeHeap& heap,
        const std::vector<NodeId>& extra) override {
        return runtimeMethod(origin, receiver, method, result, heap, extra);
    }

    void invoke(const cg::OnTheFlyCallSite& origin, const std::string& role,
        ObjectId receiver, NodeId callee, std::vector<std::vector<NodeId>> arguments,
        NodeId result) override {
        runtimeCall(origin, role, receiver, callee, std::move(arguments), result);
    }

    void addInstanceDefinition(ClassModel& model, FieldId field,
                               NodeId definition) {
        model.instance_definitions.emplace_back(field, definition);
        model.own_instance_definitions.emplace_back(field, definition);
        pta_.addFieldStore(definition, model.instance_binding, field);
        for (const auto& entry : model.allocated_instance_bindings)
            pta_.addFieldStore(definition, entry.second, field);
    }

    void discoverBaseClasses(ClassModel& model,
                             const PTAConstraintResult& generated,
                             std::size_t call_instruction) {
        const auto call = std::find(
            generated.call_instruction_indices.begin(),
            generated.call_instruction_indices.end(), call_instruction);
        if (call == generated.call_instruction_indices.end()) return;
        const auto call_index = static_cast<std::size_t>(
            call - generated.call_instruction_indices.begin());
        pta_.solve();
        for (const auto& argument : generated.call_arguments[call_index])
            for (const auto value : argument) {
                model.base_candidate_values.push_back(value);
                for (const auto object : pta_.pointsTo(value)) {
                    const auto base = class_body_by_object_.find(object);
                    if (base == class_body_by_object_.end() ||
                        std::find(model.base_class_bodies.begin(),
                                  model.base_class_bodies.end(),
                                  base->second) !=
                            model.base_class_bodies.end())
                        continue;
                    model.base_class_bodies.push_back(base->second);
                }
            }
    }

    void discoverMetaclass(const CodeObjectAnalysis& code, ClassModel& model,
                           const PTAConstraintResult& generated,
                           std::size_t call_instruction) {
        if (call_instruction >= code.cfg.program().size())
            return;
        const auto& instruction = code.cfg.program()[call_instruction];
        const auto keyword = std::find(
            instruction.keyword_names.begin(),
            instruction.keyword_names.end(), kMetaclassKeywordName);
        if (!instruction.keyword_arguments ||
            keyword == instruction.keyword_names.end()) return;
        const auto call = std::find(
            generated.call_instruction_indices.begin(),
            generated.call_instruction_indices.end(), call_instruction);
        if (call == generated.call_instruction_indices.end()) return;
        const auto call_index = static_cast<std::size_t>(
            call - generated.call_instruction_indices.begin());
        const auto& arguments = generated.call_arguments[call_index];
        if (instruction.keyword_names.size() > arguments.size()) return;
        const auto keyword_offset = static_cast<std::size_t>(
            keyword - instruction.keyword_names.begin());
        const auto argument_index = arguments.size() -
                                    instruction.keyword_names.size() +
                                    keyword_offset;
        pta_.solve();
        for (const auto value : arguments[argument_index])
            for (const auto object : pta_.pointsTo(value)) {
                const auto metaclass = class_body_by_object_.find(object);
                if (metaclass != class_body_by_object_.end()) {
                    model.metaclass_body = metaclass->second;
                    model.base_class_bodies.erase(
                        std::remove(model.base_class_bodies.begin(),
                                    model.base_class_bodies.end(),
                                    model.metaclass_body),
                        model.base_class_bodies.end());
                    return;
                }
            }
    }

    void finalizeClassInheritance() {
        pta_.solve();
        for (auto& [class_body, model] : class_models_) {
            static_cast<void>(class_body);
            for (const auto value : model.base_candidate_values)
                for (const auto object : pta_.pointsTo(value)) {
                    const auto base = class_body_by_object_.find(object);
                    if (base == class_body_by_object_.end() ||
                        base->second == model.metaclass_body ||
                        std::find(model.base_class_bodies.begin(),
                                  model.base_class_bodies.end(),
                                  base->second) !=
                            model.base_class_bodies.end())
                        continue;
                    model.base_class_bodies.push_back(base->second);
                }
            model.base_candidate_values.clear();
            model.base_candidate_values.shrink_to_fit();
        }
        for (std::size_t pass = 0U; pass < class_models_.size(); ++pass)
            for (auto& entry : class_models_)
                inheritBaseDefinitions(entry.second);
        for (auto& [class_body, model] : class_models_) {
            if (model.resolved_constructor_target.code == 0U) continue;
            constructor_targets_by_class_body_.insert_or_assign(
                class_body, model.resolved_constructor_target);
            if (model.metaclass_body != 0U) continue;
            for (const auto class_object : model.class_objects)
                builder_.assignCallable(
                    class_object, model.resolved_constructor_target);
        }
    }

    void inheritBaseDefinitions(ClassModel& model) {
        std::unordered_set<FieldId> defined_fields;
        model.instance_definitions = model.own_instance_definitions;
        for (const auto& entry : model.own_instance_definitions)
            defined_fields.insert(entry.first);
        const auto inherit = [&](const ClassModel& base, bool own_only) {
            const auto& definitions = own_only
                ? base.own_instance_definitions
                : base.instance_definitions;
            for (const auto& [field, definition] : definitions) {
                if (!defined_fields.insert(field).second) continue;
                model.instance_definitions.emplace_back(field, definition);
                pta_.addFieldStore(definition, model.instance_binding, field);
                for (const auto& entry : model.allocated_instance_bindings)
                    pta_.addFieldStore(definition, entry.second, field);
                pta_.addFieldStore(definition, model.class_binding, field);
            }
        };
        // Direct definitions outrank definitions inherited by an earlier
        // base. This preserves Python's C3 result for the common diamond
        // shape without flattening an ancestor ahead of a sibling override.
        for (const auto base_body : model.base_class_bodies) {
            const auto base = class_models_.find(base_body);
            if (base != class_models_.end()) inherit(base->second, true);
        }
        for (const auto base_body : model.base_class_bodies) {
            const auto base = class_models_.find(base_body);
            if (base == class_models_.end()) continue;
            inherit(base->second, false);
        }
        model.resolved_constructor_target = model.own_constructor_target;
        if (model.resolved_constructor_target.code == 0U) {
            for (const auto base_body : model.base_class_bodies) {
                const auto base = class_models_.find(base_body);
                if (base == class_models_.end() ||
                    base->second.resolved_constructor_target.code == 0U)
                    continue;
                model.resolved_constructor_target =
                    base->second.resolved_constructor_target;
                break;
            }
        }
    }

    void materializeSuperProxy(CodeObjectId owner_body,
                               ObjectId proxy_object) {
        if (!materialized_super_proxies_.insert(proxy_object).second) return;
        const auto owner = class_models_.find(owner_body);
        if (owner == class_models_.end())
            throw std::logic_error("super proxy owner has no class model");
        const auto binding = pta_.newValue();
        pta_.addAddressOf(binding, proxy_object);
        std::unordered_set<FieldId> defined_fields;
        for (const auto base_body : owner->second.base_class_bodies) {
            const auto base = class_models_.find(base_body);
            if (base == class_models_.end()) continue;
            for (const auto& [field, definition] :
                 base->second.instance_definitions) {
                if (!defined_fields.insert(field).second) continue;
                pta_.addFieldStore(definition, binding, field);
            }
        }
    }

    cg::CallableBodySummary activate(CodeObjectId code_id,
                                     PTAContextId activation_context) {
        const ActivationKey key{code_id, activation_context};
        const auto existing = activations_.find(key);
        if (existing != activations_.end()) return existing->second;
        activations_.emplace(key, cg::CallableBodySummary{});

        const auto attributes = sensitivity_.attributes(code_id);
        const auto& code = package_.codeObject(code_id);
        const auto contextual_receiver = receiver_objects_by_activation_.find(key);
        const auto receiver = receiver_objects_by_code_.find(code_id);
        const auto receiver_object = static_method_codes_.count(code_id) != 0U ||
                external_entry_points_.count(code_id) != 0U
            ? ObjectId{0U} : contextual_receiver !=
                receiver_objects_by_activation_.end()
            ? contextual_receiver->second
            : (receiver == receiver_objects_by_code_.end()
                   ? ObjectId{0U} : receiver->second);
        const auto decisions = hasSensitivity(attributes, PTASensitivity::Path)
            ? pathVariants(code.cfg, sensitivity_.maximumPathVariants())
            : std::vector<std::vector<PTAPathDecision>>{{}};
        std::vector<cg::CallableBodySummary> variants;
        variants.reserve(decisions.size());
        for (std::size_t variant = 0; variant < decisions.size(); ++variant) {
            const auto context = hasSensitivity(attributes, PTASensitivity::Path) &&
                                         (activation_context == 0U ||
                                          decisions.size() > 1U)
                                     ? newContext()
                                     : activation_context;
            if (context != activation_context && activation_context != 0U) {
                const auto lineage = context_call_strings_.find(
                    activation_context);
                if (lineage != context_call_strings_.end())
                    context_call_strings_.emplace(context, lineage->second);
            }
            SemanticPTAOptions options;
            options.flow_sensitive =
                hasSensitivity(attributes, PTASensitivity::Flow);
            options.ordered_module_globals = code.parent == 0U;
            options.allocation_sensitive =
                hasSensitivity(attributes, PTASensitivity::Context);
            options.defer_global_unknowns = true;
            options.defer_call_fallbacks = true;
            options.defer_attribute_loads = true;
            options.defer_subscripts = true;
            options.seed_external_parameters =
                activation_context == 0U &&
                external_entry_points_.count(code_id) != 0U;
            options.collect_copy_observations =
                collect_observations_;
            options.path_decisions = decisions[variant];
            auto generated = [&] {
                try {
                    return SemanticPTAConstraintBuilder(
                        pta_, &module_objects_, code.module_name,
                        code.module_is_package, receiver_object,
                        std::move(options))
                        .build(code.cfg, code.id, parameterNames(code),
                               code.free_names);
                } catch (const std::runtime_error& error) {
                    throw std::runtime_error(
                        "PTA analysis failed for " + code.filename.string() +
                        "::" + code.qualname + ": " + error.what());
                }
            }();
            constraints_.push_back(
                {code_id, context, std::move(generated)});
            auto& stored = constraints_.back().generated;
            for (std::size_t index = 0; index < code.cfg.program().size(); ++index) {
                const auto& instruction = code.cfg.program()[index];
                const auto object = stored.allocated_objects[index];
                if (object == 0U) continue;
                runtime_models_.observeLiteral(object, instruction);
                if (instruction.mutable_sequence) list_objects_.insert(object);
                if (instruction.collection_copy) sequence_objects_.insert(object);
                if (instruction.positional_collection) {
                    sequence_sizes_.emplace(object, instruction.stack_input_count);
                    sequence_objects_.insert(object);
                }
            }
            connectNamespaces(code, stored);
            variants.push_back(summarize(stored, code, context));
            registerCreatedCallables(code, stored, context);
            // Name lookup is needed only while wiring closure construction.
            // The solved graph retains numeric nodes/fields, so release the
            // per-activation string map before keeping observations.
            stored.lexical_cell_bindings.clear();
            stored.lexical_cell_bindings.rehash(0U);
        }

        cg::CallableBodySummary aggregate;
        if (variants.size() == 1U) {
            aggregate = std::move(variants.front());
        } else {
            const auto formal_count = variants.front().formal_parameters.size();
            for (const auto& variant : variants)
                if (variant.formal_parameters.size() != formal_count)
                    throw std::logic_error(
                        "path-sensitive PTA variants disagree on formal parameters");
            aggregate.formal_parameters.reserve(formal_count);
            for (std::size_t formal = 0; formal < formal_count; ++formal) {
                const auto shared = pta_.newValue();
                aggregate.formal_parameters.push_back(shared);
                for (const auto& variant : variants)
                    pta_.addCopy(shared, variant.formal_parameters[formal]);
            }
            for (auto& variant : variants) {
                aggregate.return_values.insert(
                    aggregate.return_values.end(),
                    variant.return_values.begin(), variant.return_values.end());
                aggregate.call_sites.insert(
                    aggregate.call_sites.end(),
                    std::make_move_iterator(variant.call_sites.begin()),
                    std::make_move_iterator(variant.call_sites.end()));
            }
            if (std::any_of(
                    variants.begin(), variants.end(), [](const auto& variant) {
                        return variant.capture_environment != 0U;
                    })) {
                aggregate.capture_environment = pta_.newValue();
                for (const auto& variant : variants)
                    if (variant.capture_environment != 0U)
                        pta_.addCopy(aggregate.capture_environment,
                                     variant.capture_environment);
            }
        }
        if (aggregate.capture_environment != 0U &&
            activation_context == 0U &&
            external_entry_points_.count(code_id) != 0U)
            pta_.addUnknown(aggregate.capture_environment);
        activations_.at(key) = aggregate;
        return aggregate;
    }

    FieldId captureField(std::size_t slot) {
        return pta_.internField(
            std::string(kPTACaptureFieldPrefix) + std::to_string(slot));
    }

    cg::CallableBodySummary summarize(const PTAConstraintResult& generated,
                                      const CodeObjectAnalysis& code,
                                      PTAContextId context) {
        if (generated.call_sites.size() != generated.call_arguments.size() ||
            generated.call_sites.size() !=
                generated.call_explicit_argument_offsets.size() ||
            generated.call_sites.size() != generated.call_callee_inputs.size() ||
            generated.call_sites.size() != generated.call_results.size() ||
            generated.call_sites.size() != generated.call_instruction_indices.size())
            throw std::logic_error("PTA call-site boundary vectors are inconsistent");

        std::vector<cg::OnTheFlyCallSite> sites;
        sites.reserve(generated.call_sites.size());
        for (std::size_t index = 0; index < generated.call_sites.size(); ++index) {
            const auto instruction = generated.call_instruction_indices[index];
            if (instruction < generated.allocated_objects.size() &&
                generated.allocated_objects[instruction] != 0U)
                call_result_allocations_.insert_or_assign(
                    generated.call_results[index],
                    generated.allocated_objects[instruction]);
            sites.push_back({generated.call_sites[index], generated.call_arguments[index],
                             generated.call_results[index],
                             instruction,
                             context});
        }
        NodeId environment = 0U;
        if (!code.free_names.empty()) {
            environment = pta_.newValue();
            for (std::size_t slot = 0; slot < code.free_names.size(); ++slot) {
                const auto binding = generated.lexical_cell_bindings.find(
                    code.free_names[slot]);
                if (binding == generated.lexical_cell_bindings.end())
                    throw std::logic_error(
                        "free variable has no lexical cell binding");
                pta_.addFieldLoad(environment, captureField(slot),
                                  binding->second);
            }
        }
        auto returns = generated.return_values;
        NodeId iterator = 0U;
        for (std::size_t i = 0; i < code.cfg.program().size(); ++i) {
            if (code.cfg.program()[i].opcode != bytecode::SemanticOpcode::Yield) continue;
            if (iterator == 0U) {
                iterator = pta_.newValue();
                pta_.addAddressOf(iterator, pta_.newObject());
            }
            pta_.addStore(generated.value_nodes[i], iterator);
        }
        if (iterator != 0U) returns = {iterator};
        // Variadic formals represent packed collections, not their individual
        // actual arguments. Only ordinary parameters qualify for this rule.
        auto parameters = parameterNames(code);
        parameters.resize(std::min(parameters.size(), static_cast<std::size_t>(
            code.argument_count) + code.keyword_only_argument_count));
        return {generated.formal_parameters, std::move(returns),
                std::move(sites), environment,
                unchangedReturnParameter(code.cfg, parameters)};
    }

    PTAContextId newContext() {
        if (next_context_id_ == 0U)
            throw std::overflow_error("PTA context id space exhausted");
        return next_context_id_++;
    }

    PTAContextId contextFor(const cg::OnTheFlyCallSite& site,
                            cg::CallableTarget target) {
        PTAContextId context = 0U;
        if (hasSensitivity(sensitivity_.attributes(target.code),
                           PTASensitivity::Context)) {
            CallString call_string{};
            call_string.front() = {
                site.site.caller, site.instruction_index};
            const auto parent = context_call_strings_.find(
                site.caller_context);
            if (parent != context_call_strings_.end())
                for (std::size_t depth = 1;
                     depth < call_string.size(); ++depth)
                    call_string[depth] = parent->second[depth - 1U];
            const CallContextKey key{target.code, call_string};
            const auto found = call_contexts_.find(key);
            if (found != call_contexts_.end()) {
                context = found->second;
            } else {
                context = newContext();
                call_contexts_.emplace(key, context);
                context_call_strings_.emplace(context, call_string);
            }
        }
        const auto constructor = constructor_class_bodies_.find(target.code);
        const auto allocation = call_result_allocations_.find(site.call_result);
        if (context != 0U && constructor != constructor_class_bodies_.end() &&
            allocation != call_result_allocations_.end()) {
            const auto model = class_models_.find(constructor->second);
            if (model == class_models_.end())
                throw std::logic_error(
                    "constructor has no registered class model");
            ensureAllocatedClassInstance(model->second, allocation->second);
            receiver_objects_by_activation_.insert_or_assign(
                ActivationKey{target.code, context}, allocation->second);
            pta_.addAddressOf(site.call_result, allocation->second);
            extra_object_origins_.push_back(
                {allocation->second, PTAObjectOriginKind::ClassInstance,
                 constructor->second, 0U, context});
        }
        const auto metaclass_owner =
            metaclass_body_by_call_code_.find(target.code);
        if (metaclass_owner != metaclass_body_by_call_code_.end()) {
            for (const auto class_object :
                 pta_.pointsTo(site.site.callee_value)) {
                const auto class_body =
                    class_body_by_object_.find(class_object);
                if (class_body == class_body_by_object_.end()) continue;
                auto model = class_models_.find(class_body->second);
                if (model == class_models_.end() ||
                    model->second.metaclass_body != metaclass_owner->second)
                    continue;
                receiver_objects_by_activation_.insert_or_assign(
                    ActivationKey{target.code, context}, class_object);
                constructed_class_by_activation_.insert_or_assign(
                    ActivationKey{target.code, context}, class_body->second);
                if (allocation != call_result_allocations_.end()) {
                    ensureAllocatedClassInstance(
                        model->second, allocation->second);
                    pta_.addAddressOf(site.call_result, allocation->second);
                    extra_object_origins_.push_back(
                        {allocation->second,
                         PTAObjectOriginKind::ClassInstance,
                         class_body->second, 0U, context});
                }
                break;
            }
        }
        if (collect_observations_)
            call_activations_.push_back(
                {site.site.id, site.site.caller, site.instruction_index,
                 site.caller_context, target.code, context, {}});
        target_contexts_.insert_or_assign(
            SiteTargetKey{site.site.id, target.code}, context);
        return context;
    }

    void connectNamespaces(const CodeObjectAnalysis& code,
                           const PTAConstraintResult& generated) {
        const auto class_model = class_models_.find(code.id);
        const auto owner_model = class_models_.find(code.parent);
        if (owner_model != class_models_.end()) {
            const auto& program = code.cfg.program();
            for (std::size_t index = 0U; index < program.size(); ++index) {
                const auto& instruction = program[index];
                if (!instruction.super_attribute || instruction.symbol.empty())
                    continue;
                const auto field = pta_.internField(instruction.symbol);
                std::unordered_set<NodeId> definitions;
                for (const auto base_body : owner_model->second.base_class_bodies) {
                    const auto base = class_models_.find(base_body);
                    if (base == class_models_.end()) continue;
                    for (const auto& [candidate_field, definition] :
                         base->second.instance_definitions) {
                        if (candidate_field != field ||
                            !definitions.insert(definition).second)
                            continue;
                        pta_.addCopy(definition,
                                     generated.value_nodes[index]);
                    }
                }
            }
        }
        for (const auto& [name, values] : generated.global_definitions) {
            if (class_model != class_models_.end()) {
                const auto field = pta_.internField(name);
                for (const auto definition : values) {
                    addInstanceDefinition(
                        class_model->second, field, definition);
                    pta_.addFieldStore(definition,
                                       class_model->second.class_binding, field);
                }
                continue;
            }
            const QualifiedSymbol symbol{code.module_name, name};
            const auto inputs = global_inputs_.find(symbol);
            if (inputs != global_inputs_.end())
                for (const auto definition : values)
                    for (const auto input : inputs->second)
                        pta_.addCopy(definition, input);
            auto& definitions = global_definitions_[symbol];
            definitions.insert(definitions.end(), values.begin(), values.end());
            const auto module_binding = module_bindings_.find(code.module_name);
            if (module_binding != module_bindings_.end()) {
                const auto field = pta_.internField(name);
                for (const auto definition : values)
                    pta_.addFieldStore(definition, module_binding->second, field);
            }
        }
        for (const auto& [name, values] : generated.global_inputs) {
            const auto owner = class_models_.find(code.parent);
            if (name == kSuperBuiltinName && owner != class_models_.end()) {
                const auto callable_object = pta_.newObject();
                super_owner_by_callable_object_.insert_or_assign(
                    callable_object, code.parent);
                for (const auto input : values)
                    pta_.addAddressOf(input, callable_object);
                continue;
            }
            if (name == kClassMethodBuiltinName ||
                name == kStaticMethodBuiltinName) {
                const auto callable_object = pta_.newObject();
                identity_decorator_objects_.insert(callable_object);
                if (name == kStaticMethodBuiltinName)
                    static_decorator_objects_.insert(callable_object);
                else class_decorator_objects_.insert(callable_object);
                for (const auto input : values)
                    pta_.addAddressOf(input, callable_object);
                continue;
            }
            if (name == kPropertyBuiltinName) {
                const auto callable_object = pta_.newObject();
                property_constructor_objects_.insert(callable_object);
                for (const auto input : values)
                    pta_.addAddressOf(input, callable_object);
                continue;
            }
            const QualifiedSymbol symbol{code.module_name, name};
            if (global_definitions_.find(symbol) == global_definitions_.end())
                if (const auto builtin = builtinCallable(name); builtin != 0U) {
                    for (const auto input : values) pta_.addAddressOf(input, builtin);
                    continue;
                }
            const auto definitions = global_definitions_.find(symbol);
            if (definitions != global_definitions_.end())
                for (const auto definition : definitions->second)
                    for (const auto input : values) pta_.addCopy(definition, input);
            auto& inputs = global_inputs_[symbol];
            inputs.insert(inputs.end(), values.begin(), values.end());
            if (globals_finalized_ && definitions == global_definitions_.end())
                for (const auto input : values) pta_.addUnknown(input);
        }
        for (const auto source : generated.star_import_sources)
            pending_star_imports_.emplace_back(code.module_name, source);
    }

    void finalizeStarImports() {
        pta_.solve();
        std::vector<std::pair<std::string, std::string>> imports;
        for (const auto& [importer, source] : pending_star_imports_)
            for (const auto object : pta_.pointsTo(source)) {
                const auto imported = module_name_by_object_.find(object);
                if (imported == module_name_by_object_.end()) continue;
                const auto relation = std::make_pair(
                    imported->second, importer);
                if (std::find(imports.begin(), imports.end(), relation) ==
                    imports.end())
                    imports.push_back(relation);
            }

        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& [imported, importer] : imports) {
                std::vector<std::pair<std::string, std::vector<NodeId>>>
                    exported;
                for (const auto& [symbol, definitions] : global_definitions_)
                    if (symbol.module == imported && !symbol.name.empty() &&
                        symbol.name.front() != '_')
                        exported.emplace_back(symbol.name, definitions);
                for (const auto& [name, definitions] : exported) {
                    const QualifiedSymbol imported_symbol{importer, name};
                    auto& destination = global_definitions_[imported_symbol];
                    const auto inputs = global_inputs_.find(imported_symbol);
                    const auto module_binding = module_bindings_.find(importer);
                    const auto field = pta_.internField(name);
                    for (const auto definition : definitions) {
                        if (std::find(destination.begin(), destination.end(),
                                      definition) != destination.end())
                            continue;
                        destination.push_back(definition);
                        changed = true;
                        if (inputs != global_inputs_.end())
                            for (const auto input : inputs->second)
                                pta_.addCopy(definition, input);
                        if (module_binding != module_bindings_.end())
                            pta_.addFieldStore(
                                definition, module_binding->second, field);
                    }
                }
            }
        }
        pending_star_imports_.clear();
        pending_star_imports_.shrink_to_fit();
    }

    void finalizeGlobalInputs() {
        for (const auto& [symbol, inputs] : global_inputs_)
            if (global_definitions_.find(symbol) == global_definitions_.end())
                for (const auto input : inputs) pta_.addUnknown(input);
        globals_finalized_ = true;
    }

    void initializeModules() {
        for (const auto& code : package_.codeObjects()) {
            if (code.parent == 0U) {
                analyzed_module_names_.insert(code.module_name);
                ensureModule(code.module_name);
            }
            // Imported modules outside the analyzed package still need a
            // stable object identity. This lets later PTA refinement qualify
            // external attributes by their actual receiver module.
            for (const auto& instruction : code.cfg.program()) {
                if (instruction.opcode !=
                        bytecode::SemanticOpcode::ImportModule ||
                    (instruction.import_level &&
                     *instruction.import_level != 0U) ||
                    instruction.symbol.empty())
                    continue;
                if (instruction.import_fromlist) {
                    ensureModule(instruction.symbol);
                    continue;
                }
                const auto separator = instruction.symbol.find('.');
                ensureModule(
                    separator == std::string::npos
                        ? instruction.symbol
                        : instruction.symbol.substr(0U, separator));
            }
        }
        for (const auto& [name, object] : module_objects_by_name_) {
            auto separator = name.rfind('.');
            if (separator == std::string::npos) continue;
            const auto parent_name = name.substr(0, separator);
            const auto child_name = name.substr(separator + 1U);
            const auto parent = ensureModule(parent_name);
            pta_.addFieldAddress(parent, pta_.internField(child_name), object);
        }
    }

    ObjectId ensureModule(const std::string& name) {
        const auto found = module_objects_by_name_.find(name);
        if (found != module_objects_by_name_.end()) return found->second;
        const auto object = pta_.newObject();
        modeled_receiver_objects_.insert(object);
        const auto binding = pta_.newValue();
        pta_.addAddressOf(binding, object);
        module_objects_by_name_.emplace(name, object);
        module_name_by_object_.emplace(object, name);
        module_bindings_.emplace(name, binding);
        module_objects_.exact[name].push_back(object);
        const auto separator = name.rfind('.');
        const auto suffix = separator == std::string::npos
            ? name : name.substr(separator + 1U);
        module_objects_.suffix[suffix].push_back(object);
        extra_object_origins_.push_back(
            {object, PTAObjectOriginKind::Module, 0U, 0U});
        if (separator != std::string::npos) ensureModule(name.substr(0, separator));
        return object;
    }

    void registerCreatedCallables(const CodeObjectAnalysis& code,
                                  const PTAConstraintResult& generated,
                                  PTAContextId context) {
        const auto& program = code.cfg.program();
        for (std::size_t instruction_index = 0;
             instruction_index < program.size(); ++instruction_index) {
            if (program[instruction_index].opcode !=
                bytecode::SemanticOpcode::CreateFunction)
                continue;
            const auto child = createdCodeObject(code, instruction_index);
            const auto object = generated.allocated_objects[instruction_index];
            if (child == 0U || object == 0U) continue;
            extra_object_origins_.push_back(
                {object, PTAObjectOriginKind::Callable, child, 0U, context});

            const auto& child_code = package_.codeObject(child);
            for (std::size_t slot = 0; slot < child_code.free_names.size();
                 ++slot) {
                const auto binding = generated.lexical_cell_bindings.find(
                    child_code.free_names[slot]);
                if (binding == generated.lexical_cell_bindings.end())
                    throw std::logic_error(
                        "created closure references an unavailable lexical cell");
                pta_.addFieldStore(binding->second,
                                   generated.value_nodes[instruction_index],
                                   captureField(slot));
            }
            if (isClassBody(child_code)) {
                const auto call_index = classConstructionCall(code, instruction_index);
                if (call_index == program.size() ||
                    generated.allocated_objects[call_index] == 0U)
                    continue;
                const auto class_object = generated.allocated_objects[call_index];
                modeled_receiver_objects_.insert(class_object);
                pta_.addAddressOf(generated.value_nodes[call_index], class_object);
                auto model = class_models_.find(child);
                if (model == class_models_.end()) {
                    const auto class_binding = pta_.newValue();
                    pta_.addAddressOf(class_binding, class_object);
                    const auto preseeded =
                        preseeded_class_instances_.find(child);
                    const auto instance_object = preseeded ==
                            preseeded_class_instances_.end()
                        ? pta_.newObject() : preseeded->second;
                    modeled_receiver_objects_.insert(instance_object);
                    const auto instance_binding = pta_.newValue();
                    pta_.addAddressOf(instance_binding, instance_object);
                    pta_.addFieldStore(
                        instance_binding, class_binding,
                        pta_.internInternalField(kPTAClassInstanceFieldName));
                    model = class_models_.emplace(child, ClassModel{
                        {class_object},
                        class_binding,
                        instance_object,
                        instance_binding,
                        {},
                        {},
                        {},
                        {},
                        {},
                        {},
                        {},
                        {},
                        {},
                    }).first;
                    if (preseeded == preseeded_class_instances_.end())
                        extra_object_origins_.push_back(
                            {instance_object,
                             PTAObjectOriginKind::ClassInstance,
                             child, 0U});
                } else {
                    model->second.class_objects.push_back(class_object);
                    pta_.addAddressOf(model->second.class_binding, class_object);
                    const auto constructor =
                        constructor_targets_by_class_body_.find(child);
                    if (model->second.metaclass_body == 0U &&
                        constructor != constructor_targets_by_class_body_.end())
                        builder_.assignCallable(class_object,
                                                constructor->second);
                }
                class_body_by_object_.insert_or_assign(class_object, child);
                protocol_classes_.insert_or_assign(model->second.instance_object,
                                                    model->second.class_binding);
                discoverBaseClasses(
                    model->second, generated, call_index);
                discoverMetaclass(
                    code, model->second, generated, call_index);
                if (const auto meta = class_models_.find(model->second.metaclass_body);
                    meta != class_models_.end())
                    protocol_classes_.insert_or_assign(class_object, meta->second.class_binding);
                if (model->second.metaclass_body != 0U) {
                    const auto metaclass_target =
                        call_targets_by_class_body_.find(
                            model->second.metaclass_body);
                    if (metaclass_target !=
                        call_targets_by_class_body_.end())
                        builder_.assignCallable(
                            class_object, metaclass_target->second);
                }
                const auto body = activate(child, 0U);
                if (collect_observations_)
                    eager_code_executions_.push_back(
                        {code.id, instruction_index, context, child, 0U});
                inheritBaseDefinitions(class_models_.at(child));
                if (body.capture_environment != 0U)
                    pta_.addAddressOf(body.capture_environment, object);
                if (eager_class_bodies_.insert(child).second)
                    builder_.addCallSites(body.call_sites);
                continue;
            }

            const auto [function, inserted] = function_ids_.emplace(
                child, next_function_id_);
            if (inserted) ++next_function_id_;
            const cg::CallableTarget target{function->second, child};
            builder_.registerCallable(object, target);
            function_targets_.emplace(object, target);
            function_values_[child].push_back(generated.value_nodes[instruction_index]);
            if (collect_observations_)
                callable_objects_.push_back({
                    object, target.function, target.code, code.id,
                    instruction_index, context,
                });
            method_may_return_not_implemented_.insert_or_assign(
                object, python::mayReturnNotImplemented(
                            child_code.cfg.program()));
            method_may_miss_known_attribute_.insert_or_assign(
                object, python::mayMissKnownAttribute(
                            child_code.cfg.program()));

            const auto owner = class_models_.find(code.id);
            if (owner == class_models_.end()) continue;
            receiver_objects_by_code_[child] = owner->second.instance_object;
            if (child_code.name == kCallSpecialMethodName) {
                owner->second.instance_call_target = target;
                call_targets_by_class_body_.insert_or_assign(code.id, target);
                metaclass_body_by_call_code_.insert_or_assign(child, code.id);
                builder_.assignCallable(
                    owner->second.instance_object, target);
                for (const auto& entry :
                     owner->second.allocated_instance_bindings)
                    builder_.assignCallable(entry.first, target);
            }
            if (child_code.name == kInitSpecialMethodName) {
                owner->second.own_constructor_target = target;
                owner->second.resolved_constructor_target = target;
                if (owner->second.metaclass_body == 0U)
                    for (const auto class_object : owner->second.class_objects)
                        builder_.assignCallable(class_object, target);
                constructor_class_bodies_[child] = code.id;
                constructor_targets_by_class_body_[code.id] = target;
            }
        }
    }

    std::vector<ArgumentBinding> bindings(const cg::OnTheFlyCallSite& site,
                                          cg::CallableTarget target) {
        const auto& caller = package_.codeObject(site.site.caller);
        const auto& callee = package_.codeObject(target.code);
        if (site.instruction_index >= caller.cfg.program().size())
            throw std::logic_error("PTA call-site instruction index is out of range");
        auto call = caller.cfg.program()[site.instruction_index];
        if (runtime_site_ids_.count(site.site.id)) {
            call = {};
            call.opcode = bytecode::SemanticOpcode::Call;
            call.operand = site.actual_arguments.size();
        }
        const auto external_callback = external_callback_instructions_.find(site.site.id);
        if (external_callback != external_callback_instructions_.end())
            call = external_callback->second;
        auto formal_names = parameterNames(callee);
        auto positional_count = static_cast<std::size_t>(callee.argument_count);
        auto positional_only_count =
            static_cast<std::size_t>(callee.positional_only_argument_count);
        std::size_t formal_offset = 0;

        const auto receiver = receiver_objects_by_code_.find(target.code);
        const bool has_protocol_receiver =
            call.opcode == bytecode::SemanticOpcode::Call &&
            site.actual_arguments.size() > call.operand;
        // A builtin such as str(obj) invokes obj.__str__ with obj as self.
        // That receiver is already an explicit argument of the builtin call.
        const bool builtin_receiver = std::any_of(
            pta_.pointsTo(site.site.callee_value).begin(),
            pta_.pointsTo(site.site.callee_value).end(), [&](ObjectId object) {
                const auto builtin = builtin_method_by_callable_object_.find(object);
                if (builtin == builtin_method_by_callable_object_.end()) return false;
                for (std::uint16_t index = 0U; index < static_cast<std::uint16_t>(
                         bytecode::PythonSpecialMethod::Count); ++index) {
                    const auto method = static_cast<bytecode::PythonSpecialMethod>(index);
                    if (bytecode::containsPythonMethod(builtin->second.candidate_methods, method) &&
                        bytecode::specialMethodName(method) == callee.name)
                        return true;
                }
                return false;
            });
        bool carries_receiver = has_protocol_receiver || builtin_receiver;
        const bool is_static = static_method_codes_.count(target.code) != 0U;
        bool has_bound_method = false;
        for (const auto object : pta_.pointsTo(site.site.callee_value)) {
            const auto method = bound_methods_.find(object);
            has_bound_method |= method != bound_methods_.end() &&
                method->second.target.code == target.code;
        }
        // LOAD_METHOD also loads attributes of modules. Its receiver slot
        // belongs to the lookup, but a module function takes only the explicit
        // arguments. Keep the native stack layout and omit that slot here.
        std::size_t actual_offset =
            has_protocol_receiver && (receiver == receiver_objects_by_code_.end() || is_static)
                ? 1U : 0U;
        if (builtin_receiver) {
            actual_offset = (has_protocol_receiver ? 1U : 0U) + 1U;
            carries_receiver = false;
        }
        if (has_bound_method && has_protocol_receiver) {
            // The native receiver slot may contain instances of several
            // classes. Bound-method objects retain the receiver for each
            // resolved target; materializeAttributeAccesses connects those
            // pairs, including receivers discovered after the call edge.
            actual_offset = 1U;
            carries_receiver = false;
        }
        if (has_protocol_receiver && !has_bound_method &&
            class_method_codes_.count(target.code) == 0U)
            for (const auto value : site.actual_arguments.front())
                for (const auto object : pta_.pointsTo(value))
                    if (class_body_by_object_.count(object) != 0U)
                        actual_offset = 1U; // Class.f(obj, ...) is an unbound function call.
#ifndef CPYGRAPH_ABLATE_BOUND_METHOD
        if (receiver != receiver_objects_by_code_.end() && !is_static) {
            const auto constructor = constructor_class_bodies_.find(target.code);
            const auto constructor_model = constructor ==
                    constructor_class_bodies_.end()
                ? class_models_.end() : class_models_.find(constructor->second);
            const bool constructs_instance =
                constructor_model != class_models_.end() &&
                std::any_of(
                    constructor_model->second.class_objects.begin(),
                    constructor_model->second.class_objects.end(),
                    [&](ObjectId class_object) {
                        return pta_.pointsTo(site.site.callee_value).count(
                                   class_object) != 0U;
                    });
            if (constructs_instance) {
                const auto allocation = call_result_allocations_.find(
                    site.call_result);
                const auto instance_object =
                    hasSensitivity(sensitivity_.attributes(target.code),
                                   PTASensitivity::Context) &&
                            allocation != call_result_allocations_.end()
                        ? allocation->second
                        : constructor_model->second.instance_object;
                pta_.addAddressOf(site.call_result, instance_object);
                carries_receiver = false;
                if (has_protocol_receiver) actual_offset = 1U;
            }

            if (!carries_receiver && !formal_names.empty() &&
                (constructs_instance || has_bound_method || builtin_receiver ||
                 call.opcode != bytecode::SemanticOpcode::Call)) {
                formal_names.erase(formal_names.begin());
                formal_offset = 1U;
                if (positional_count != 0U) --positional_count;
                if (positional_only_count != 0U) --positional_only_count;
            }
        }
#else
        static_cast<void>(receiver);
#endif

        auto result = bindArguments(
            call, site.actual_arguments.size() - actual_offset, formal_names, positional_count,
            positional_only_count, callee.keyword_only_argument_count,
            callee.has_var_arguments, callee.has_var_keywords);
        for (auto& binding : result) {
            binding.first += actual_offset;
            binding.second += formal_offset;
        }

        const auto target_context = target_contexts_.find(
            SiteTargetKey{site.site.id, target.code});
        if (target_context == target_contexts_.end())
            throw std::logic_error(
                "call target has no selected PTA context");
        const auto activation = activations_.find(
            ActivationKey{target.code, target_context->second});
        if (activation == activations_.end())
            throw std::logic_error(
                "call target has no activated PTA body");
        const auto attribute = attribute_reads_.find(site.site.id);
        const auto attribute_write = attribute_writes_.find(site.site.id);
        const python::AttributeAccess* access = attribute != attribute_reads_.end()
            ? &attribute->second : attribute_write != attribute_writes_.end()
            ? &attribute_write->second : nullptr;
        if (access != nullptr) {
            // Attribute hooks and property getters consume the same receiver
            // request for both bytecode attribute reads and getattr calls.
            // Do not bind getattr's optional default as a hook argument.
            result.clear();
            const auto& formals = activation->second.formal_parameters;
            // Receiver/target pairs are wired by the shared attribute service,
            // including newly discovered receivers after the edge exists.
            const auto name_index = module_attribute_calls_.count({site.site.id, target.code}) ? 0U : 1U;
            if (formals.size() > name_index &&
                (callee.name == "__getattribute__" || callee.name == "__getattr__" ||
                 callee.name == "__setattr__")) {
                for (const auto value : access->name_values)
                    pta_.addCopy(value, formals[name_index]);
                if (access->literal_name != 0U) {
                    const auto name = pta_.newObject();
                    pta_.bindFieldKey(name, access->literal_name);
                    pta_.addAddressOf(formals[name_index], name);
                }
            }
            if (access->kind == python::AttributeAccessKind::Write && callee.name != "__set__") {
                const auto value_index = callee.name == "__setattr__" ? 2U : 1U;
                if (formals.size() > value_index)
                    for (const auto value : access->stored_values)
                        pta_.addCopy(value, formals[value_index]);
            }
        }
        const ActivationKey activation_key{target.code, target_context->second};
        const auto constructed =
            constructed_class_by_activation_.find(activation_key);
        if (constructed != constructed_class_by_activation_.end())
            wireMetaclassConstructor(
                activation_key, activation->second, constructed->second);
        std::unordered_set<std::size_t> bound_formals;
        for (const auto& binding : result)
            bound_formals.insert(binding.second);
        const auto positional_formals =
            static_cast<std::size_t>(callee.argument_count);
        bool has_missing_positional = false;
        for (std::size_t formal = formal_offset;
             formal < positional_formals; ++formal)
            has_missing_positional |= bound_formals.count(formal) == 0U;
        if (has_missing_positional && access == nullptr) {
            const auto attributes = pta_.newValue();
            const auto defaults = pta_.newValue();
            pta_.addFieldLoad(
                site.site.callee_value,
                pta_.internField(kPTAFunctionAttributeFieldName), attributes);
            pta_.addCopy(attributes, defaults);
            pta_.addFieldLoad(attributes, kSummaryFieldId, defaults);
            for (std::size_t formal = formal_offset;
                 formal < positional_formals &&
                 formal < activation->second.formal_parameters.size();
                 ++formal)
                if (bound_formals.count(formal) == 0U)
                    pta_.addCopy(
                        defaults,
                        activation->second.formal_parameters[formal]);
        }
        if (collect_observations_) {
            const auto observed = std::find_if(
                call_activations_.begin(), call_activations_.end(),
                [&](const auto& candidate) {
                    return candidate.site == site.site.id &&
                           candidate.caller == site.site.caller &&
                           candidate.instruction_index ==
                               site.instruction_index &&
                           candidate.caller_context == site.caller_context &&
                           candidate.target == target.code &&
                           candidate.context == target_context->second;
                });
            if (observed == call_activations_.end())
                throw std::logic_error(
                    "resolved call binding has no activation observation");
            observed->bindings = result;
        }
        return result;
    }

    const PackageAnalysis& package_;
    std::unordered_map<std::uint64_t, std::vector<NodeId>> local_field_values_;
    SensitivityPolicy sensitivity_;
    AndersenPointerAnalysis pta_;
    cg::OnTheFlyCallGraphBuilder builder_;
    std::deque<ConstraintInstance> constraints_;
    std::unordered_map<ActivationKey, cg::CallableBodySummary,
                       ActivationKeyHash> activations_;
    std::unordered_map<CallContextKey, PTAContextId,
                       CallContextKeyHash> call_contexts_;
    std::unordered_map<PTAContextId, CallString> context_call_strings_;
    std::unordered_map<SiteTargetKey, PTAContextId, SiteTargetKeyHash>
        target_contexts_;
    std::unordered_set<std::uint64_t> materialized_call_fallback_sites_;
    std::set<std::pair<std::uint64_t, ObjectId>> materialized_callee_objects_;
    std::unordered_set<std::uint64_t> modeled_call_results_;
    python::RuntimeModels runtime_models_;
    bool has_runtime_models_{false};
    std::unordered_map<std::uint64_t, python::ProtocolMethodSelection>
        materialized_protocol_methods_;
    std::unordered_map<std::uint64_t, bytecode::PythonMethodSet>
        original_protocol_methods_;
    std::vector<PackageCallActivationObservation> call_activations_;
    std::vector<PackageEagerCodeExecutionObservation>
        eager_code_executions_;
    std::vector<PackageCallableObjectObservation> callable_objects_;
    ModuleObjectIndex module_objects_;
    std::unordered_map<std::string, ObjectId> module_objects_by_name_;
    std::unordered_map<ObjectId, std::string> module_name_by_object_;
    std::unordered_set<std::string> analyzed_module_names_;
    std::unordered_map<std::string, NodeId> module_bindings_;
    ValuesBySymbol global_definitions_;
    ValuesBySymbol global_inputs_;
    std::vector<std::pair<std::string, NodeId>> pending_star_imports_;
    struct ListMethod { ObjectId receiver; std::string name; };
    std::unordered_set<ObjectId> list_objects_;
    std::unordered_set<ObjectId> sequence_objects_;
    std::set<std::tuple<NodeId, ObjectId, FieldId>> runtime_subscript_loads_;
    std::set<std::tuple<std::uint64_t, ObjectId, bool>> runtime_subscript_stores_;
    std::set<std::pair<NodeId, ObjectId>> runtime_slices_;
    std::unordered_map<NodeId, ObjectId> runtime_slice_objects_;
    std::unordered_map<ObjectId, std::uint32_t> sequence_sizes_;
    std::unordered_map<ObjectId, ListMethod> list_methods_;
    std::set<std::pair<NodeId, ObjectId>> list_method_values_;
    std::set<std::pair<std::uint64_t, ObjectId>> applied_list_methods_;
    std::unordered_map<CodeObjectId, std::vector<NodeId>> function_values_;
    std::set<std::pair<CodeObjectId, NodeId>> entry_default_values_;
    std::set<std::pair<CodeObjectId, ObjectId>> wired_entry_default_objects_;
    std::vector<std::pair<CodeObjectId, NodeId>> pending_entry_defaults_;
    std::unordered_map<CodeObjectId, FunctionId> function_ids_;
    std::unordered_map<CodeObjectId, ClassModel> class_models_;
    std::unordered_map<ObjectId, CodeObjectId> class_body_by_object_;
    std::unordered_map<ObjectId, CodeObjectId>
        super_owner_by_callable_object_;
    std::unordered_map<CodeObjectId, cg::CallableTarget>
        call_targets_by_class_body_;
    std::unordered_map<CodeObjectId, CodeObjectId>
        metaclass_body_by_call_code_;
    std::unordered_map<ActivationKey, CodeObjectId, ActivationKeyHash>
        constructed_class_by_activation_;
    std::unordered_map<ActivationKey, ObjectId, ActivationKeyHash>
        metaclass_constructor_dispatch_objects_;
    std::unordered_set<ObjectId> materialized_super_proxies_;
    std::unordered_set<ObjectId> identity_decorator_objects_;
    std::unordered_set<ObjectId> static_decorator_objects_;
    std::unordered_set<ObjectId> class_decorator_objects_;
    std::unordered_set<CodeObjectId> static_method_codes_;
    std::unordered_set<CodeObjectId> class_method_codes_;
    std::map<std::pair<NodeId, ObjectId>, NodeId> runtime_receiver_values_;
    std::unordered_map<ObjectId, std::string> runtime_builtins_;
    std::unordered_set<ObjectId> default_setattr_objects_;
    std::deque<cg::OnTheFlyCallSite> runtime_calls_;
    std::unordered_set<std::uint64_t> runtime_site_ids_;
    std::map<std::tuple<std::uint64_t, std::string, ObjectId>, std::size_t> runtime_call_keys_;
    std::set<std::pair<std::uint64_t, ObjectId>> runtime_initialized_;
    struct RuntimeIteration { cg::OnTheFlyCallSite origin; NodeId input, iterator, element; };
    struct RuntimeConversion {
        cg::OnTheFlyCallSite origin;
        NodeId input, result;
        std::string method;
        std::vector<NodeId> format_spec;
    };
    std::unordered_set<ObjectId> nonempty_string_objects_;
    std::unordered_set<std::uint64_t> runtime_conversion_sites_;
    std::deque<RuntimeIteration> runtime_iterations_;
    std::deque<RuntimeConversion> runtime_conversions_;
    std::unordered_set<ObjectId> getattr_callable_objects_;
    std::unordered_set<ObjectId> setattr_callable_objects_;
    std::unordered_map<ObjectId, cg::CallableTarget> function_targets_;
    struct BoundMethod { ObjectId function; ObjectId receiver; cg::CallableTarget target; };
    std::map<std::pair<ObjectId, ObjectId>, ObjectId> bound_method_objects_;
    std::unordered_map<ObjectId, BoundMethod> bound_methods_;
    std::set<std::tuple<std::uint64_t, ObjectId, PTAContextId>> wired_bound_receivers_;
    std::unordered_map<NodeId, std::string> native_string_prefixes_;
    std::set<std::pair<CodeObjectId, PTAContextId>> prefix_instances_;
    std::unordered_map<std::uint64_t, python::AttributeAccess> attribute_reads_;
    std::unordered_map<std::uint64_t, python::AttributeAccess> attribute_writes_;
    std::set<std::tuple<NodeId, NodeId, FieldId>> attribute_field_stores_;
    std::set<std::pair<NodeId, NodeId>> attribute_unknown_copies_;
    std::unordered_map<std::uint64_t, NodeId> attribute_callees_;
    std::unordered_map<NodeId, std::uint64_t> attribute_sites_by_callee_;
    using AttributeReceiverCall = std::tuple<std::uint64_t, CodeObjectId, ObjectId>;
    std::set<AttributeReceiverCall> attribute_receiver_calls_;
    std::set<AttributeReceiverCall> wired_attribute_receivers_;
    std::set<std::pair<std::uint64_t, CodeObjectId>> module_attribute_calls_;
    std::set<std::pair<NodeId, ObjectId>> attribute_read_values_;
    std::unordered_set<std::uint64_t> attribute_defaults_;
    using DescriptorCall = std::tuple<std::uint64_t, CodeObjectId, ObjectId, ObjectId>;
    std::set<DescriptorCall> descriptor_calls_;
    std::set<DescriptorCall> wired_descriptors_;
    std::set<std::tuple<ObjectId, FieldId, ObjectId>> bound_function_fields_;
    std::unordered_set<ObjectId> property_constructor_objects_;
    std::unordered_map<ObjectId, PropertyModel> property_models_;
    std::unordered_map<ObjectId, ObjectId> property_by_setter_callable_;
    std::vector<std::pair<std::uint64_t, NodeId>>
        materialized_property_dispatches_;
    std::unordered_set<std::uint64_t> deferred_property_setter_sites_;
    std::unordered_map<ObjectId, NodeId> protocol_classes_;
    std::unordered_map<std::string, ObjectId> builtin_objects_;
    std::set<std::pair<ObjectId, FieldId>> builtin_module_fields_;
    std::unordered_map<ObjectId, python::ProtocolDispatch>
        builtin_method_by_callable_object_;
    struct ObjectFieldHash {
        std::size_t operator()(
            const std::pair<ObjectId, FieldId>& key) const noexcept {
            const auto object = std::hash<ObjectId>{}(key.first);
            const auto field = std::hash<FieldId>{}(key.second);
            return object ^ (field + (object << 6U) + (object >> 2U));
        }
    };
    std::unordered_map<std::pair<ObjectId, FieldId>, ObjectId, ObjectFieldHash>
        list_callable_objects_;
    std::unordered_map<std::pair<ObjectId, FieldId>, ObjectId,
                       ObjectFieldHash>
        external_callable_objects_;
    std::unordered_map<ObjectId, bytecode::PythonExternalCallee>
        external_callee_by_callable_object_;
    std::unordered_map<ObjectId, std::string>
        qualified_target_by_callable_object_;
    std::unordered_set<std::string> requested_external_targets_;
    std::unique_ptr<python::ExternalSummaryCache> external_summaries_;
    std::set<std::pair<std::uint64_t, std::string>> external_summary_sites_;
    std::unordered_map<std::uint64_t, bytecode::SemanticInstruction>
        external_callback_instructions_;
    std::unordered_map<ObjectId, bool>
        method_may_return_not_implemented_;
    std::unordered_map<ObjectId, bool> method_may_miss_known_attribute_;
    std::unordered_set<ObjectId> modeled_receiver_objects_;
    std::unordered_map<CodeObjectId, ObjectId>
        preseeded_class_instances_;
    std::unordered_map<CodeObjectId, ObjectId> receiver_objects_by_code_;
    std::unordered_map<ActivationKey, ObjectId, ActivationKeyHash>
        receiver_objects_by_activation_;
    std::unordered_map<NodeId, ObjectId> call_result_allocations_;
    std::unordered_map<CodeObjectId, CodeObjectId> constructor_class_bodies_;
    std::unordered_map<CodeObjectId, cg::CallableTarget>
        constructor_targets_by_class_body_;
    std::unordered_set<CodeObjectId> eager_class_bodies_;
    std::unordered_set<CodeObjectId> external_entry_points_;
    std::unordered_set<CodeObjectId> entry_receiver_codes_;
    std::vector<PTAObjectOrigin> extra_object_origins_;
    bool globals_finalized_{false};
    bool collect_observations_{false};
    FunctionId next_function_id_{kFirstFunctionId};
    PTAContextId next_context_id_{kFirstPTAContextId};
};

}  // namespace

PackageCallGraphResult OnTheFlyCallGraphAnalyzer::analyze(
    const PackageAnalysis& package,
    const std::vector<CodeObjectId>& entry_points,
    PackageAnalysisObservations* observations,
    const PTASensitivityConfiguration& sensitivity,
    const ExternalCallConfiguration& external_calls) const {
    return Coordinator(package, sensitivity, external_calls)
        .build(entry_points, observations);
}

}  // namespace cpygraph::package
