#pragma once

#include "analysis/cg/on_the_fly.h"
#include "analysis/pta/andersen.h"
#include "bytecode/semantic_ir.h"

#include <memory>
#include <set>
#include <string_view>
#include <unordered_map>

namespace cpygraph::python {

using RuntimeHeap = std::vector<AndersenPointerAnalysis::FieldFactView>;
using InstanceFields = std::unordered_map<ObjectId, std::set<FieldId>>;

struct RuntimeObjectInfo {
    bool function{}, class_object{}, ordinary_method{}, instance{}, list{};
};

// Shared semantic operations, independent of any library function. Models add
// constraints and request calls; the coordinator alone activates package bodies
// and owns graph identities. A model cannot directly insert graph edges.
class RuntimeModelHost {
public:
    virtual ~RuntimeModelHost() = default;
    virtual RuntimeObjectInfo objectInfo(ObjectId object) const = 0;
    virtual std::vector<ObjectId> specialMethods(
        ObjectId receiver, FieldId field, const RuntimeHeap& heap) = 0;
    virtual InstanceFields instanceFields() const = 0;
    virtual void initializeObject(ObjectId object, ObjectId exemplar,
                                  const cg::OnTheFlyCallSite& origin) = 0;
    virtual bool invokeMethod(const cg::OnTheFlyCallSite& origin, NodeId receiver,
        const std::string& method, NodeId result, const RuntimeHeap& heap,
        const std::vector<NodeId>& extra) = 0;
    virtual void invoke(const cg::OnTheFlyCallSite& origin, const std::string& role,
        ObjectId receiver, NodeId callee, std::vector<std::vector<NodeId>> arguments,
        NodeId result) = 0;
};

// Per-analysis model state and memoization. New library identities, signatures,
// and effects belong in this layer, not in product construction or the solver.
// All effects are additive; unmodeled behavior retains the caller's fallback.
class RuntimeModels {
public:
    RuntimeModels();
    ~RuntimeModels();
    RuntimeModels(const RuntimeModels&) = delete;
    RuntimeModels& operator=(const RuntimeModels&) = delete;

    static bool supports(std::string_view target);
    void observeLiteral(ObjectId object, const bytecode::SemanticInstruction& instruction);
    bool observeCall(std::string_view target, ObjectId callable,
        const bytecode::SemanticInstruction& instruction,
        const cg::OnTheFlyCallSite& origin, std::size_t argument_offset,
        AndersenPointerAnalysis& analysis);
    bool propagate(AndersenPointerAnalysis& analysis, RuntimeModelHost& host,
                   const RuntimeHeap& heap);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cpygraph::python
