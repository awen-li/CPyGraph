#include "api/package.h"
#include "analysis/python/external_summary.h"
#include "test_support.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <unistd.h>

namespace {
struct Fixture {
    std::filesystem::path root;
    Fixture() {
        auto name = (std::filesystem::temp_directory_path() / "cpygraph-external-summary-XXXXXX").string();
        const auto created = ::mkdtemp(name.data());
        if (!created) throw std::runtime_error("cannot create external-summary fixture");
        root = created;
    }
    ~Fixture() { std::error_code error; std::filesystem::remove_all(root, error); }
};
using Edges = std::set<std::pair<std::string, std::string>>;
Edges edges(const cpygraph::package::PackageAnalysis& program,
            const cpygraph::package::PackageCallGraphResult& result) {
    Edges out;
    for (const auto& edge : result.graph.edges()) {
        require(program.codeObject(edge.caller).module_name == "app", "external caller leaked into package");
        if (edge.target) {
            require(program.codeObject(edge.target->code).module_name == "app", "external body entered package");
            out.emplace(program.codeObject(edge.caller).name, program.codeObject(edge.target->code).name);
        }
    }
    return out;
}
}

int main(int argc, char** argv) {
    using namespace cpygraph;
    Fixture fixture;
    const auto library_source = fixture.root / "helper.py";
    std::ofstream(library_source) << R"PY(
def relay(callback): return callback
def invoke(callback, value): return callback(value)
def store(box, value): box.callback = value
def read(box): return box.callback
def keyword(callback, value): return callback(item=value)
def unused(): raise RuntimeError('must not be normalized')
raise RuntimeError('external bytecode must never execute')
)PY";
    const auto compiled_library = package::PackageCompiler().compile(library_source);
    const auto native_library = fixture.root / "helper.pyc";
    std::filesystem::copy_file(compiled_library.modules().front().bytecode_path, native_library);
    std::filesystem::remove(library_source);
    const auto app_source = fixture.root / "app.py";
    std::ofstream(app_source) << R"PY(
import helper
from abc import abstractmethod
def first(): pass
def second(): pass
def stored(): pass
def through_return(): pass
def keyword_result(): pass
def consume(value): return value
def consume_keyword(*, item): return item
def direct(): pass
@abstractmethod
def decorated(): first()
def use_decorator(): decorated()
def left(): helper.relay(first)()
def right(): helper.relay(second)()
class Box: pass
def heap():
    box = Box()
    helper.store(box, stored)
    helper.read(box)()
def callback_result(): helper.invoke(consume, through_return)()
def keywords(): helper.keyword(value=keyword_result, callback=consume_keyword)()
direct()
left()
right()
heap()
callback_result()
keywords()
use_decorator()
)PY";
    const auto compiled_app = package::PackageCompiler().compile(app_source);
    const auto native_app = fixture.root / "app.pyc";
    std::filesystem::copy_file(compiled_app.modules().front().bytecode_path, native_app);
    std::filesystem::remove(app_source);
    auto loaded = package::PackageLoader().loadBytecode(native_app);
    const auto program = package::PackageAnalyzer().analyze(loaded);
    package::ExternalCallConfiguration config;
    for (const auto& name : {"relay", "invoke", "store", "read", "keyword"}) {
        const auto target = "helper." + std::string(name);
        config.qualified_targets.push_back(target);
        config.bytecode_summaries.push_back({target, native_library, name});
    }
    // Merely cataloguing a dependency must not open it.
    config.bytecode_summaries.push_back({"unused.missing", fixture.root / "absent.pyc", "missing"});
    const bool real_stdlib = argc == 2;
    if (real_stdlib)
        config.bytecode_summaries.push_back({"abc.abstractmethod", argv[1], "abstractmethod"});
    auto observation_only = config;
    observation_only.bytecode_summaries.clear();
    const auto baseline = package::OnTheFlyCallGraphAnalyzer().analyze(program, {}, nullptr, {}, observation_only);
    require(baseline.external_summary_statistics.loaded_artifacts == 0, "feature off loaded dependency");
    const auto original = edges(program, baseline);
    const auto result = package::OnTheFlyCallGraphAnalyzer().analyze(program, {}, nullptr, {}, config);
    const auto modeled = edges(program, result);
    for (const auto& edge : original) require(modeled.count(edge), "summary removed a previously resolved call");
    for (const auto& edge : Edges{{"left", "first"}, {"right", "second"}, {"heap", "stored"},
             {"callback_result", "consume"}, {"callback_result", "through_return"},
             {"keywords", "consume_keyword"}, {"keywords", "keyword_result"}})
        require(modeled.count(edge), ("missing summarized flow " + edge.first + " -> " + edge.second).c_str());
    require(!modeled.count({"left", "second"}) && !modeled.count({"right", "first"}),
        "cached summary leaked actual arguments between calls");
    if (real_stdlib) {
        require(modeled.count({"use_decorator", "decorated"}), "real abc decorator lost function identity");
        require(modeled.count({"decorated", "first"}), "real abc decorator lost downstream callback");
    }
    require(result.external_summary_statistics.loaded_artifacts == 1U + real_stdlib, "artifact parsed more than once");
    require(result.external_summary_statistics.derived_functions == 5U + real_stdlib, "function summary was not reused");
    require(result.external_summary_statistics.instantiated_calls == 6U + real_stdlib, "call template instantiated repeatedly");
    require(result.call_graph_coverage != package::SoundnessCoverage::ConcreteOnly,
        "partial summary incorrectly removed unresolved coverage");
    // Cache ownership is one run: repeat analysis must not retain old NodeIds.
    const auto repeated = package::OnTheFlyCallGraphAnalyzer().analyze(program, {}, nullptr, {}, config);
    require(edges(program, repeated) == modeled, "summary state leaked between analysis runs");
    const auto stats = result.external_summary_statistics;
    std::cout << "External summaries: " << stats.loaded_artifacts << " native loads, "
              << stats.derived_functions << " derivations, " << stats.instantiated_calls
              << " call instantiations; boundary checks passed\n";
}
