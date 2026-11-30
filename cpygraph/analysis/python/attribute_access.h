#pragma once

#include "analysis/pta/pointer_analysis.h"

#include <cstdint>
#include <vector>

namespace cpygraph::python {

enum class AttributeAccessKind { Read, Write };

// A Python attribute access, independent of bytecode/getattr/setattr syntax.
// A literal field and runtime name values are alternative name sources.
// Field zero is reserved for an unresolved name, never a collection element.
struct AttributeAccess {
    std::uint64_t site{};
    std::vector<NodeId> receivers;
    FieldId literal_name{};
    std::vector<NodeId> name_values;
    NodeId result{};
    std::vector<NodeId> defaults;
    AttributeAccessKind kind{AttributeAccessKind::Read};
    std::vector<NodeId> stored_values;
};

struct AttributeNames {
    std::vector<FieldId> fields;
    bool unresolved{false};
};

}  // namespace cpygraph::python
