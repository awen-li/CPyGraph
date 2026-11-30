#include "analysis/python/external_summary.h"

#include "analysis/argument_binding.h"
#include "analysis/cfg/cfg_builder.h"
#include "analysis/pta/andersen.h"
#include "analysis/pta/semantic_pta.h"
#include "bytecode/adapters/adapter_factory.h"
#include "package/package.h"

#include <map>
#include <stdexcept>
#include <unordered_map>

namespace cpygraph::python {
namespace {

enum class Effect {
    Address, Copy, Load, Store, FieldAddress, FieldLoad, FieldStore,
    KeyedFieldLoad, KeyedElementLoad, FieldKey, Unknown
};
struct Constraint {
    Effect kind;
    std::uint64_t a{}, b{}, c{};
};
struct Field {
    enum Kind { Named, Internal, Index } kind;
    std::string name;
    std::int64_t index{};
};

// Record the existing builder's rules, without inspecting a package's facts.
// The private Andersen instance only supplies local IDs and field interning.
class Recorder final : public PointerAnalysis {
public:
    AndersenPointerAnalysis ids;
    std::vector<NodeId> values;
    std::vector<ObjectId> objects;
    std::map<FieldId, Field> fields;
    std::vector<Constraint> constraints;

    NodeId newValue() override { auto id = ids.newValue(); values.push_back(id); return id; }
    ObjectId newObject() override { auto id = ids.newObject(); objects.push_back(id); return id; }
    void addAddressOf(NodeId a, ObjectId b) override { add(Effect::Address, a, b); }
    void addCopy(NodeId a, NodeId b) override { add(Effect::Copy, a, b); }
    void addLoad(NodeId a, NodeId b) override { add(Effect::Load, a, b); }
    void addStore(NodeId a, NodeId b) override { add(Effect::Store, a, b); }
    FieldId internField(std::string_view name) override {
        auto id = ids.internField(name);
        fields.emplace(id, Field{Field::Named, std::string(name)});
        return id;
    }
    FieldId internInternalField(std::string_view name) override {
        auto id = ids.internInternalField(name);
        fields.emplace(id, Field{Field::Internal, std::string(name)});
        return id;
    }
    FieldId internIndexField(std::int64_t index) override {
        auto id = ids.internIndexField(index);
        fields.emplace(id, Field{Field::Index, {}, index});
        return id;
    }
    void bindFieldKey(ObjectId a, FieldId b) override { add(Effect::FieldKey, a, b); }
    std::string_view debugField(FieldId id) const noexcept override { return ids.debugField(id); }
    void addFieldAddress(ObjectId a, FieldId b, ObjectId c) override { add(Effect::FieldAddress, a, b, c); }
    void addFieldLoad(NodeId a, FieldId b, NodeId c) override { add(Effect::FieldLoad, a, b, c); }
    void addFieldStore(NodeId a, NodeId b, FieldId c) override { add(Effect::FieldStore, a, b, c); }
    void addKeyedFieldLoad(NodeId a, NodeId b, NodeId c) override { add(Effect::KeyedFieldLoad, a, b, c); }
    void addKeyedElementLoad(NodeId a, NodeId b, NodeId c) override { add(Effect::KeyedElementLoad, a, b, c); }
    void addUnknown(NodeId a) override { add(Effect::Unknown, a); }
    ObjectId unknownObject() const noexcept override { return ids.unknownObject(); }
    void solve() override { throw std::logic_error("summary extraction must not solve package facts"); }
    const PointsToSet& pointsTo(NodeId) const override {
        throw std::logic_error("summary extraction must not inspect package facts");
    }
private:
    void add(Effect kind, std::uint64_t a, std::uint64_t b = 0, std::uint64_t c = 0) {
        constraints.push_back({kind, a, b, c});
    }
};

struct Summary {
    Recorder recorded;
    PTAConstraintResult boundary;
    std::vector<std::string> parameters;
    std::vector<bytecode::SemanticInstruction> calls;
    std::uint32_t positional{}, positional_only{}, keyword_only{};
    bool varargs{}, varkw{};
};

void findFunction(const bytecode::LoadedCodeObject& code, const std::string& wanted,
                  const std::string& prefix,
                  std::vector<const bytecode::LoadedCodeObject*>& matches) {
    for (const auto& child : code.nested) {
        const auto name = prefix.empty() ? child.name : prefix + "." + child.name;
        if (name == wanted || child.qualname == wanted) matches.push_back(&child);
        findFunction(child, wanted, name, matches);
    }
}

}  // namespace

struct ExternalSummaryCache::Impl {
    std::string version;
    std::map<std::string, ExternalBytecodeFunction> catalogue;
    std::map<std::filesystem::path, package::LoadedPackage> artifacts;
    std::map<std::pair<std::filesystem::path, std::string>, std::unique_ptr<Summary>> summaries;
    ExternalSummaryStatistics stats;

    Summary* get(const std::string& target) {
        const auto entry = catalogue.find(target);
        if (entry == catalogue.end()) return nullptr;
        const auto& spec = entry->second;
        const auto key = std::make_pair(spec.bytecode_path, spec.code_qualname);
        const auto cached = summaries.find(key);
        if (cached != summaries.end()) return cached->second.get();
        auto artifact = artifacts.find(spec.bytecode_path);
        if (artifact == artifacts.end()) {
            auto loaded = package::PackageLoader().loadBytecode(spec.bytecode_path);
            if (loaded.pythonVersion() != version)
                throw std::invalid_argument("external summary bytecode version differs from package");
            artifact = artifacts.emplace(spec.bytecode_path, std::move(loaded)).first;
            ++stats.loaded_artifacts;
        }
        std::vector<const bytecode::LoadedCodeObject*> matches;
        findFunction(artifact->second.modules().front().code, spec.code_qualname, {}, matches);
        if (matches.size() != 1U)
            throw std::invalid_argument("external summary function is absent or ambiguous: " + target);
        const auto& code = *matches.front();
        auto summary = std::make_unique<Summary>();
        summary->positional = code.argument_count;
        summary->positional_only = code.positional_only_argument_count;
        summary->keyword_only = code.keyword_only_argument_count;
        summary->varargs = code.has_var_arguments;
        summary->varkw = code.has_var_keywords;
        const auto count = code.argument_count + code.keyword_only_argument_count +
            unsigned(code.has_var_arguments) + unsigned(code.has_var_keywords);
        if (count > code.metadata.locals.size()) throw std::invalid_argument("invalid external parameters");
        summary->parameters.assign(code.metadata.locals.begin(), code.metadata.locals.begin() + count);
        auto adapter = bytecode::AdapterFactory::create(version);
        auto graph = cfg::CFGBuilder().build(adapter->lift(code.bytecode, code.metadata),
            adapter->exceptionRegions(code.bytecode, code.metadata));
        SemanticPTAOptions options;
        options.seed_external_parameters = false;
        // Keep existing unknown/fallback behavior. The template contributes
        // additional effects, never a claim that unresolved behavior is gone.
        SemanticPTAConstraintBuilder builder(summary->recorded, nullptr, {}, false, 0, options);
        summary->boundary = builder.build(graph, 1, summary->parameters, code.metadata.free_names);
        for (auto index : summary->boundary.call_instruction_indices)
            summary->calls.push_back(graph.program().at(index));
        ++stats.derived_functions;
        return summaries.emplace(key, std::move(summary)).first->second.get();
    }
};

ExternalSummaryCache::ExternalSummaryCache(std::string version,
    std::vector<ExternalBytecodeFunction> catalogue) : impl_(std::make_unique<Impl>()) {
    impl_->version = std::move(version);
    for (auto& spec : catalogue) {
        // Lexical normalization does not open an unused artifact.
        spec.bytecode_path = std::filesystem::absolute(spec.bytecode_path).lexically_normal();
        if (spec.qualified_target.empty() || spec.code_qualname.empty() ||
            !impl_->catalogue.emplace(spec.qualified_target, spec).second)
            throw std::invalid_argument("empty or duplicate external summary target");
    }
}
ExternalSummaryCache::~ExternalSummaryCache() = default;
ExternalSummaryStatistics ExternalSummaryCache::statistics() const { return impl_->stats; }

std::vector<ExternalSummaryCall> ExternalSummaryCache::instantiate(
    const std::string& target, PointerAnalysis& analysis,
    const bytecode::SemanticInstruction& call,
    const std::vector<std::vector<NodeId>>& arguments, NodeId result) {
    const auto* summary = impl_->get(target);
    if (!summary) return {};
    const auto& recorded = summary->recorded;
    std::unordered_map<NodeId, NodeId> values;
    std::unordered_map<ObjectId, ObjectId> objects{{recorded.unknownObject(), analysis.unknownObject()}};
    std::unordered_map<FieldId, FieldId> fields{{0, 0}};
    for (auto id : recorded.values) values.emplace(id, analysis.newValue());
    for (auto id : recorded.objects) objects.emplace(id, analysis.newObject());
    for (const auto& [id, field] : recorded.fields)
        fields.emplace(id, field.kind == Field::Named ? analysis.internField(field.name) :
            field.kind == Field::Internal ? analysis.internInternalField(field.name) :
            analysis.internIndexField(field.index));
    for (const auto& e : recorded.constraints) {
        const auto v = [&](std::uint64_t id) { return values.at(id); };
        const auto o = [&](std::uint64_t id) { return objects.at(id); };
        const auto f = [&](std::uint64_t id) { return fields.at(id); };
        switch (e.kind) {
        case Effect::Address: analysis.addAddressOf(v(e.a), o(e.b)); break;
        case Effect::Copy: analysis.addCopy(v(e.a), v(e.b)); break;
        case Effect::Load: analysis.addLoad(v(e.a), v(e.b)); break;
        case Effect::Store: analysis.addStore(v(e.a), v(e.b)); break;
        case Effect::FieldAddress: analysis.addFieldAddress(o(e.a), f(e.b), o(e.c)); break;
        case Effect::FieldLoad: analysis.addFieldLoad(v(e.a), f(e.b), v(e.c)); break;
        case Effect::FieldStore: analysis.addFieldStore(v(e.a), v(e.b), f(e.c)); break;
        case Effect::KeyedFieldLoad: analysis.addKeyedFieldLoad(v(e.a), v(e.b), v(e.c)); break;
        case Effect::KeyedElementLoad: analysis.addKeyedElementLoad(v(e.a), v(e.b), v(e.c)); break;
        case Effect::FieldKey: analysis.bindFieldKey(o(e.a), f(e.b)); break;
        case Effect::Unknown: analysis.addUnknown(v(e.a)); break;
        }
    }
    const auto& boundary = summary->boundary;
    std::vector<bool> bound(boundary.formal_parameters.size(), false);
    for (const auto& [actual, formal] : bindArguments(call, arguments.size(), summary->parameters,
             summary->positional, summary->positional_only, summary->keyword_only,
             summary->varargs, summary->varkw)) {
        bound.at(formal) = true;
        for (auto value : arguments.at(actual))
            analysis.addCopy(value, values.at(boundary.formal_parameters.at(formal)));
    }
    // Defaults live on function objects, not on native code objects. Missing
    // arguments therefore stay unresolved rather than acquiring guessed values.
    for (std::size_t i = 0; i < bound.size(); ++i)
        if (!bound[i]) analysis.addUnknown(values.at(boundary.formal_parameters[i]));
    for (auto value : boundary.return_values) analysis.addCopy(values.at(value), result);
    std::vector<ExternalSummaryCall> calls;
    for (std::size_t i = 0; i < boundary.call_sites.size(); ++i) {
        auto args = boundary.call_arguments[i];
        for (auto& alternatives : args) for (auto& value : alternatives) value = values.at(value);
        calls.push_back({values.at(boundary.call_sites[i].callee_value), std::move(args),
            values.at(boundary.call_results[i]), summary->calls[i]});
    }
    ++impl_->stats.instantiated_calls;
    return calls;
}

}  // namespace cpygraph::python
