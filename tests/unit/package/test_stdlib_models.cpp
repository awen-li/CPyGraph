#include "api/package.h"
#include "analysis/python/stdlib.h"
#include "test_support.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <unistd.h>

int main() {
    using namespace cpygraph;
    auto temporary = (std::filesystem::temp_directory_path() / "cpygraph-stdlib-XXXXXX").string();
    require(::mkdtemp(temporary.data()) != nullptr, "create fixture directory");
    const std::filesystem::path root(temporary);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{root};
    const auto source = root / "app.py";
    std::ofstream(source) << R"PY(
import abc
import copy
from abc import abstractmethod as mark
from copy import deepcopy as duplicate
def decorated_callback(): pass
@mark
def decorated(): decorated_callback()
def use_decorator(): decorated()
def copied_function(): pass
def shallow_function():
    copy.copy(copied_function)()
def deep_function():
    duplicate(x=copied_function)()
def shallow_result(): pass
def deep_result(): pass
def memo_callback(): pass
def original_instance(): pass
class Hooks:
    def __call__(self): original_instance()
    def __copy__(self): return shallow_result
    def __deepcopy__(self, memo):
        memo['callback']()
        return deep_result
def shallow(): copy.copy(Hooks())()
def deep(): copy.deepcopy(memo={'callback': memo_callback}, x=Hooks())()
def mark_callback(): pass
class Marked:
    def __setattr__(self, name, value): mark_callback()
def mark_object(): abc.abstractmethod(Marked())
def empty_memo_result(): pass
class DefaultMemo:
    def __deepcopy__(self, memo):
        memo['callback'] = empty_memo_result
        return memo['callback']
def explicit_none(): copy.deepcopy(DefaultMemo(), memo=None)()
def unsupported_result(): pass
class Unsupported:
    def __call__(self): unsupported_result()
    def __reduce_ex__(self, protocol): return (Unsupported, ())
def unsupported(): copy.deepcopy(Unsupported())()
def original_callback(): pass
def replacement_callback(): pass
def shared_callback(): pass
class Plain:
    shared = [shared_callback]
    def method(self): return self.action
def reconstructed():
    original = Plain()
    original.action = original_callback
    original.loop = original
    original.items = [original]
    duplicate = copy.deepcopy(original)
    duplicate.action = replacement_callback
    original.action()
    duplicate.method()()
    duplicate.loop.method()()
    duplicate.items[0].method()()
    duplicate.shared[0]()
def shadow_result(): pass
class LocalCopy:
    def deepcopy(self, x): return shadow_result
def shadowed():
    copy = LocalCopy()
    copy.deepcopy(copied_function)()
use_decorator()
shallow_function()
deep_function()
shallow()
deep()
mark_object()
explicit_none()
unsupported()
reconstructed()
shadowed()
raise RuntimeError('analysis must not execute this module')
)PY";
    const auto compiled = package::PackageCompiler().compile(source);
    const auto native = root / "app.pyc";
    std::filesystem::copy_file(compiled.modules().front().bytecode_path, native);
    std::filesystem::remove(source);
    const auto program = package::PackageAnalyzer().analyze(package::PackageLoader().loadBytecode(native));
    package::PackageAnalysisObservations observations;
    const auto result = package::OnTheFlyCallGraphAnalyzer().analyze(program, {}, &observations);
    std::set<std::pair<std::string, std::string>> edges;
    for (const auto& edge : result.graph.edges()) if (edge.target)
        edges.emplace(program.codeObject(edge.caller).name, program.codeObject(edge.target->code).name);
    for (const auto& edge : std::set<std::pair<std::string, std::string>>{
             {"use_decorator", "decorated"}, {"decorated", "decorated_callback"},
             {"shallow_function", "copied_function"}, {"deep_function", "copied_function"},
             {"shallow", "__copy__"},
             {"shallow", "shallow_result"}, {"deep", "__deepcopy__"},
             {"deep", "deep_result"}, {"__deepcopy__", "memo_callback"},
             {"mark_object", "__setattr__"}, {"__setattr__", "mark_callback"},
             {"explicit_none", "empty_memo_result"},
             {"reconstructed", "method"}, {"reconstructed", "original_callback"},
             {"reconstructed", "replacement_callback"}, {"reconstructed", "shared_callback"},
             {"shadowed", "shadow_result"}})
        require(edges.count(edge), ("missing stdlib effect: " + edge.first + " -> " + edge.second).c_str());
    require(!edges.count({"deep", "__call__"}) && !edges.count({"shallow", "__call__"}),
        "copy hooks return their result, not the input instance");
    require(!edges.count({"deep", "shallow_result"}) && !edges.count({"shallow", "deep_result"}),
        "shallow and deep copy hooks remain distinct");
    require(!edges.count({"deep", "memo_callback"}), "memo does not become the copy result");
    require(!edges.count({"unsupported", "__call__"}), "unsupported reconstruction is not identity");
    require(!edges.count({"shadowed", "copied_function"}), "attribute spelling does not select a stdlib model");
    require(result.external_summary_statistics.loaded_artifacts == 0, "embedded models loaded dependency bytecode");
    require(result.call_graph_coverage != package::SoundnessCoverage::ConcreteOnly,
        "partial models must retain unresolved coverage");
    FieldId marker = 0;
    for (const auto& field : observations.field_names)
        if (field.name == "__isabstractmethod__") marker = field.field;
    require(marker != 0, "abstract marker field exists");
    bool marked_function = false;
    for (const auto& callable : observations.callable_objects)
        if (program.codeObject(callable.code).name == "decorated")
            for (const auto& field : observations.fields)
                marked_function |= field.base == callable.object && field.field == marker;
    require(marked_function, "abstractmethod writes the marker to the original function");
    bytecode::SemanticInstruction call;
    call.keyword_arguments = true;
    call.keyword_names = {"memo", "x"};
    const auto binding = python::stdlibArguments(python::StdlibEffect::DeepCopy, call, 2);
    require(binding && binding->object == 1 && binding->memo == 0, "bind reversed keywords");
    call.keyword_names = {"x"};
    require(!python::stdlibArguments(python::StdlibEffect::DeepCopy, call, 2), "reject duplicate x");
    call.expanded_arguments = true;
    require(!python::stdlibArguments(python::StdlibEffect::DeepCopy, call, 1), "expanded arguments remain unresolved");
}
