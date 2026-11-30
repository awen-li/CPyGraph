#pragma once

#include "analysis/pta/pointer_analysis.h"
#include "bytecode/semantic_ir.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace cpygraph::python {

// Explicit, immutable-for-one-run native artifact catalogue. Loading an entry
// never imports or executes its module. The selected function is normalized
// separately; its code identity is never added to the analyzed package.
struct ExternalBytecodeFunction {
    std::string qualified_target;
    std::filesystem::path bytecode_path;
    std::string code_qualname;
};

struct ExternalSummaryCall {
    NodeId callee{};
    std::vector<std::vector<NodeId>> arguments;
    NodeId result{};
    bytecode::SemanticInstruction instruction;
};

struct ExternalSummaryStatistics {
    std::size_t loaded_artifacts{};
    std::size_t derived_functions{};
    std::size_t instantiated_calls{};
};

// Experimental partial effect templates reuse the semantic PTA builder.
// Local constraints are cached independently of actual arguments, then freshly
// instantiated at each package call boundary. Missing global initialization,
// closures, descriptors, and native effects remain unresolved: these templates
// must not replace the original call's unresolved coverage or fallback.
class ExternalSummaryCache {
public:
    ExternalSummaryCache(std::string python_version,
                         std::vector<ExternalBytecodeFunction> catalogue);
    ~ExternalSummaryCache();
    ExternalSummaryCache(const ExternalSummaryCache&) = delete;
    ExternalSummaryCache& operator=(const ExternalSummaryCache&) = delete;

    std::vector<ExternalSummaryCall> instantiate(
        const std::string& target, PointerAnalysis& analysis,
        const bytecode::SemanticInstruction& call,
        const std::vector<std::vector<NodeId>>& arguments, NodeId result);
    ExternalSummaryStatistics statistics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cpygraph::python
