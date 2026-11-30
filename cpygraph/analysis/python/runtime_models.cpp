#include "analysis/python/runtime_models.h"
#include "analysis/python/stdlib.h"

#include <algorithm>
#include <deque>
#include <map>
#include <tuple>
#include <unordered_set>

namespace cpygraph::python {

struct RuntimeModels::Impl {
    struct StdlibCall {
        cg::OnTheFlyCallSite origin;
        python::StdlibEffect effect;
        NodeId input, auxiliary;
        NodeId memo_input;
        ObjectId fresh_memo;
    };
    std::deque<StdlibCall> stdlib_calls_;
    std::unordered_set<ObjectId> none_objects_;
    std::set<std::pair<std::uint64_t, ObjectId>> stdlib_sites_;
    std::set<std::pair<std::uint64_t, ObjectId>> stdlib_marked_;
    std::map<std::pair<std::uint64_t, ObjectId>, NodeId> stdlib_receivers_;
    struct CopyMemo { NodeId input, result; ObjectId object; };
    std::map<std::pair<std::uint64_t, ObjectId>, CopyMemo> copy_memo_;
    std::unordered_map<ObjectId, ObjectId> copy_origins_;
    std::unordered_set<ObjectId> copy_atomic_objects_;
    std::set<std::pair<NodeId, NodeId>> copy_links_;
    std::set<std::pair<ObjectId, FieldId>> copied_state_;
    std::set<std::tuple<ObjectId, FieldId, NodeId>> copy_fields_;
    std::map<std::pair<std::uint64_t, ObjectId>, NodeId> marker_calls_;

    bool apply(AndersenPointerAnalysis& pta_, RuntimeModelHost& host, const RuntimeHeap& facts) {
        using E = StdlibEffect;
        bool changed = false;
        for (const auto& call : stdlib_calls_) {
            if (call.memo_input != 0U)
                for (const auto object : pta_.pointsTo(call.memo_input)) {
                    const auto memo = none_objects_.count(object) ? call.fresh_memo : object;
                    if (!pta_.pointsTo(call.auxiliary).count(memo)) {
                        pta_.addAddressOf(call.auxiliary, memo);
                        changed = true;
                    }
                }
            const auto receivers = pta_.pointsTo(call.input);
            for (const auto receiver : receivers) {
                if (receiver == pta_.unknownObject()) continue;
                const auto info = host.objectInfo(receiver);
                if (call.effect != E::AbstractMethod &&
                    (info.function || info.class_object)) {
                    // An explicit memo can override the result (including an
                    // atomic function on older supported releases).
                    if (call.effect == E::DeepCopy && call.memo_input != 0U) continue;
                    if (!pta_.pointsTo(call.origin.call_result).count(receiver)) {
                        pta_.addAddressOf(call.origin.call_result, receiver);
                        changed = true;
                    }
                    continue;
                }
                if (call.effect == E::AbstractMethod && info.function) {
                    if (stdlib_marked_.insert({call.origin.site.id, receiver}).second) {
                        const auto node = pta_.newValue();
                        pta_.addAddressOf(node, receiver);
                        pta_.addFieldStore(call.auxiliary, node, pta_.internField("__isabstractmethod__"));
                        changed = true;
                    }
                    continue;
                }
                const auto key = std::make_pair(call.origin.site.id, receiver);
                auto value = stdlib_receivers_.find(key);
                if (value == stdlib_receivers_.end()) {
                    const auto node = pta_.newValue();
                    pta_.addAddressOf(node, receiver);
                    value = stdlib_receivers_.emplace(key, node).first;
                    changed = true;
                }
                const auto method = call.effect == E::AbstractMethod ? "__setattr__" :
                    call.effect == E::ShallowCopy ? "__copy__" : "__deepcopy__";
                // Shallow copy looks up __copy__ on the class; deep copy uses
                // ordinary getattr. Only ordinary instance-method lookup is
                // covered here; overriding hooks/descriptors retain fallback.
                if (call.effect == E::DeepCopy &&
                    (!host.specialMethods(receiver, pta_.internField("__getattribute__"), facts).empty() ||
                     !host.specialMethods(receiver, pta_.internField("__getattr__"), facts).empty())) continue;
                const auto field = pta_.internField(method);
                const auto targets = host.specialMethods(receiver, field, facts);
                bool ordinary = true;
                for (const auto target : targets) {
                    ordinary &= host.objectInfo(target).ordinary_method;
                }
                if (call.effect == E::DeepCopy) {
                    const auto first = std::lower_bound(facts.begin(), facts.end(),
                        std::make_pair(receiver, field), [](const auto& fact, const auto& key) {
                            return std::tie(fact.base, fact.field) < std::tie(key.first, key.second);
                        });
                    for (auto fact = first; fact != facts.end() &&
                         fact->base == receiver && fact->field == field; ++fact)
                        ordinary &= std::find(targets.begin(), targets.end(), fact->object) != targets.end();
                }
                if (!ordinary || targets.empty()) continue;
                if (call.effect != E::AbstractMethod) {
                    changed = host.invokeMethod(call.origin, value->second, method,
                        call.origin.call_result, facts, call.effect == E::DeepCopy
                            ? std::vector<NodeId>{call.auxiliary} : std::vector<NodeId>{}) || changed;
                } else {
                    const auto role = std::string("stdlib abstract marker");
                    auto found = marker_calls_.find(key);
                    if (found == marker_calls_.end()) {
                        const auto name = pta_.newValue(), name_object = pta_.newObject();
                        pta_.addAddressOf(name, name_object);
                        pta_.bindFieldKey(name_object, pta_.internField("__isabstractmethod__"));
                        const auto result = pta_.newValue(), callee = pta_.newValue();
                        host.invoke(call.origin, role, receiver, callee,
                            {{value->second}, {name}, {call.auxiliary}}, result);
                        found = marker_calls_.emplace(key, callee).first;
                        changed = true;
                    }
                    const auto callee = found->second;
                    for (const auto target : targets) if (!pta_.pointsTo(callee).count(target)) {
                        pta_.addAddressOf(callee, target);
                        changed = true;
                    }
                }
            }
        }
        return reconstruct(pta_, host, facts) || changed;
    }

    bool reconstruct(AndersenPointerAnalysis& pta_, RuntimeModelHost& host,
                     const RuntimeHeap& facts) {
        using E = python::StdlibEffect;
        if (stdlib_calls_.empty()) return false;
        bool changed = false;
        // Class-provided attributes stay shared. Only attributes written on
        // the source instance are recursively copied into its new state.
        auto written = host.instanceFields();
        // Index iteration permits newly discovered nested copies. Every
        // allocation is memoized by call site and original allocation identity;
        // re-copying a model-created object cannot create an unbounded chain.
        const auto enqueue = [&](const StdlibCall& parent, ObjectId object) {
            const auto origin = copy_origins_.find(object);
            const auto original = origin == copy_origins_.end() ? object : origin->second;
            const auto key = std::make_pair(parent.origin.site.id, original);
            auto entry = copy_memo_.find(key);
            if (entry == copy_memo_.end()) {
                const auto input = pta_.newValue(), result = pta_.newValue();
                auto child = parent;
                child.input = input;
                child.origin.call_result = result;
                entry = copy_memo_.emplace(key, CopyMemo{input, result, 0U}).first;
                stdlib_calls_.push_back(std::move(child));
                changed = true;
            }
            if (!pta_.pointsTo(entry->second.input).count(object)) {
                pta_.addAddressOf(entry->second.input, object);
                changed = true;
            }
            return entry;
        };
        for (std::size_t i = 0; i < stdlib_calls_.size(); ++i) {
            const auto call = stdlib_calls_[i];
            if (call.effect != E::DeepCopy) continue;
            // Supplied memos can override arbitrary objects; reconstruct only
            // the default-memo path (including explicit None).
            if (call.memo_input) {
                const auto& objects = pta_.pointsTo(call.memo_input);
                if (objects.empty() || std::any_of(objects.begin(), objects.end(),
                    [&](auto object) { return !none_objects_.count(object); })) continue;
            }
            const auto receivers = pta_.pointsTo(call.input);
            for (const auto receiver : receivers) {
                const auto info = host.objectInfo(receiver);
                if (copy_atomic_objects_.count(receiver) || info.function || info.class_object) {
                    if (!pta_.pointsTo(call.origin.call_result).count(receiver)) {
                        pta_.addAddressOf(call.origin.call_result, receiver);
                        changed = true;
                    }
                    continue;
                }
                if (receiver == pta_.unknownObject()) {
                    if (!pta_.pointsTo(call.origin.call_result).count(receiver)) {
                        pta_.addUnknown(call.origin.call_result);
                        changed = true;
                    }
                    continue;
                }
                bool custom = false;
                for (const auto* hook : {"__deepcopy__", "__reduce__", "__reduce_ex__",
                         "__new__", "__getnewargs__", "__getnewargs_ex__", "__getstate__",
                         "__setstate__", "__getattribute__", "__getattr__"})
                    custom |= !host.specialMethods(receiver, pta_.internField(hook), facts).empty();
                if (custom || (!info.instance && !info.list)) {
                    if (!pta_.pointsTo(call.origin.call_result).count(pta_.unknownObject())) {
                        pta_.addUnknown(call.origin.call_result);
                        changed = true;
                    }
                    continue;
                }
                const auto entry = enqueue(call, receiver);
                auto& memo = entry->second;
                if (!memo.object) {
                    memo.object = pta_.newObject();
                    copy_origins_.emplace(memo.object, entry->first.second);
                    pta_.addAddressOf(memo.result, memo.object);
                    host.initializeObject(memo.object, receiver, call.origin);
                    changed = true;
                }
                if (copy_links_.insert({memo.result, call.origin.call_result}).second) {
                    pta_.addCopy(memo.result, call.origin.call_result);
                    changed = true;
                }
                const auto begin = std::lower_bound(facts.begin(), facts.end(), receiver,
                    [](const auto& fact, ObjectId value) { return fact.base < value; });
                for (auto fact = begin; fact != facts.end() && fact->base == receiver; ++fact) {
                    if (pta_.debugField(fact->field).substr(0, 9) == "$cpygraph") continue;
                    if (info.instance && !copied_state_.count({receiver, fact->field}) &&
                        !written[receiver].count(fact->field) && !written[receiver].count(0U)) continue;
                    const auto child = enqueue(call, fact->object);
                    if (!copy_fields_.insert({memo.object, fact->field, child->second.result}).second) continue;
                    const auto target = pta_.newValue();
                    pta_.addAddressOf(target, memo.object);
                    pta_.addFieldStore(child->second.result, target, fact->field);
                    if (!info.instance) pta_.addStore(child->second.result, target);
                    copied_state_.insert({memo.object, fact->field});
                    changed = true;
                }
            }
        }
        return changed;
    }

};

RuntimeModels::RuntimeModels() : impl_(std::make_unique<Impl>()) {}
RuntimeModels::~RuntimeModels() = default;
bool RuntimeModels::supports(std::string_view target) { return stdlibEffect(target).has_value(); }

void RuntimeModels::observeLiteral(ObjectId object, const bytecode::SemanticInstruction& instruction) {
    if (instruction.constant_kind == bytecode::PythonConstantKind::None)
        impl_->none_objects_.insert(object);
    if (instruction.constant_string || instruction.constant_integer ||
        instruction.constant_kind == bytecode::PythonConstantKind::None ||
        instruction.constant_kind == bytecode::PythonConstantKind::Boolean ||
        instruction.constant_kind == bytecode::PythonConstantKind::NotImplemented)
        impl_->copy_atomic_objects_.insert(object);
}

bool RuntimeModels::observeCall(std::string_view target, ObjectId callable,
    const bytecode::SemanticInstruction& instruction,
    const cg::OnTheFlyCallSite& origin, std::size_t offset,
    AndersenPointerAnalysis& pta_) {
    const auto effect = stdlibEffect(target);
    if (!effect || !impl_->stdlib_sites_.insert({origin.site.id, callable}).second) return false;
    if (offset > origin.actual_arguments.size()) return false;
    const auto bound = stdlibArguments(*effect, instruction, origin.actual_arguments.size() - offset);
    if (!bound) return false;
    const auto input = pta_.newValue();
    for (const auto value : origin.actual_arguments[offset + bound->object]) pta_.addCopy(value, input);
    const auto auxiliary = pta_.newValue();
    const auto fresh_memo = pta_.newObject();
    NodeId memo_input = 0;
    if (bound->memo != StdlibArguments::absent) {
        memo_input = pta_.newValue();
        for (const auto value : origin.actual_arguments[offset + bound->memo]) pta_.addCopy(value, memo_input);
    } else pta_.addAddressOf(auxiliary, fresh_memo);
    impl_->stdlib_calls_.push_back({origin, *effect, input, auxiliary, memo_input, fresh_memo});
    if (*effect == StdlibEffect::AbstractMethod) pta_.addCopy(input, origin.call_result);
    return true;
}

bool RuntimeModels::propagate(AndersenPointerAnalysis& analysis, RuntimeModelHost& host,
                              const RuntimeHeap& heap) {
    if (impl_->stdlib_calls_.empty()) return false;
    return impl_->apply(analysis, host, heap);
}

}  // namespace cpygraph::python
