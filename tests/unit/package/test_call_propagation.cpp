#include "api/package.h"
#include "test_support.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <unordered_map>
#include <unistd.h>

namespace {
class Fixture {
public:
    Fixture() : root(std::filesystem::temp_directory_path() /
        ("cpygraph-call-propagation-" + std::to_string(::getpid()))) {
        std::filesystem::create_directories(root);
    }
    ~Fixture() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::filesystem::path root;
};
}

int main() {
    Fixture fixture;
    std::ofstream(fixture.root / "helper.py") << R"PY(
def apply_module_callback(callback, token):
    callback()
)PY";
    const auto source = fixture.root / "probe.py";
    std::ofstream(source) << R"PY(
import helper
def module_callback(): pass
helper.apply_module_callback(module_callback, None)
def positional(): pass
def keyword(): pass
def annotation(): pass
def entry(required: annotation, callback=positional, *, option=keyword):
    callback()
    option()
    required()

def appended(): pass
def extended(): pass
def inserted(): pass
def untouched(): pass
class Custom:
    def append(self, value): pass
    def __iter__(self): return iter([])
def mutations():
    values = []
    push = values.append
    push(appended)
    values.extend([extended])
    values.insert(0, inserted)
    for callback in values:
        callback()
    other = Custom()
    other.append(untouched)
    for callback in other:
        callback()
mutations()

def enumerated_first(): pass
def enumerated_second(): pass
def inspect_enumerated_index(index):
    index()
def enumerate_callbacks():
    for index, callback in enumerate([enumerated_first, enumerated_second]):
        callback()
        inspect_enumerated_index(index)
enumerate_callbacks()

def yielded(): pass
def attribute_callback(): pass
class Bag:
    def __init__(self):
        self.extra = attribute_callback
    def __iter__(self):
        yield yielded
    def unrelated_method(self): pass
def iterate_bag():
    for callback in Bag():
        callback()
iterate_bag()

def item_callback(): pass
class Indexed:
    extra = attribute_callback
    def __getitem__(self, key):
        return item_callback
    def unrelated_index_method(self): pass
def access_item(key):
    callback = Indexed()[key]
    callback()
access_item(None)

class Base:
    def inherited(self):
        return self.overridden()
    def overridden(self):
        return positional
class Derived(Base):
    def overridden(self):
        return keyword
def inherited_dispatch():
    Derived().inherited()
inherited_dispatch()

class RepresentationBase:
    def __repr__(self):
        return self.label()
    def __str__(self):
        return self.label()
    def label(self): return 'base'
class RepresentationDerived(RepresentationBase):
    def label(self): return 'derived'
def builtin_receiver_dispatch():
    repr(RepresentationDerived())
    str(RepresentationDerived())
builtin_receiver_dispatch()

def created_from_class(): pass
def wrong_instance_call(): pass
class Factory:
    def __init__(self): created_from_class()
    def __call__(self): wrong_instance_call()
    @classmethod
    def external_create(cls): return cls()
)PY";
    const auto compiled = cpygraph::package::PackageCompiler().compile(fixture.root);
    const auto loaded = cpygraph::package::PackageLoader().load(compiled);
    const auto package = cpygraph::package::PackageAnalyzer().analyze(loaded);
    cpygraph::CodeObjectId entry = 0;
    cpygraph::CodeObjectId factory_entry = 0;
    std::unordered_map<cpygraph::CodeObjectId, std::string> names;
    for (const auto& code : package.codeObjects()) {
        names.emplace(code.id, code.name);
        if (code.name == "entry") entry = code.id;
        if (code.name == "external_create") factory_entry = code.id;
    }
    require(entry != 0, "explicit entry exists");
    const auto result = cpygraph::package::GraphBuilder().callGraph(package, {entry, factory_entry});
    std::set<std::pair<std::string, std::string>> edges;
    for (const auto& edge : result.graph.edges())
        if (edge.target) edges.emplace(names.at(edge.caller), names.at(edge.target->code));
    require(edges.count({"apply_module_callback", "module_callback"}) != 0,
            "module attribute call does not prepend the module to explicit arguments");
    require(edges.count({"entry", "positional"}) != 0,
            "external entry receives positional callback default");
    require(edges.count({"entry", "keyword"}) != 0,
            "external entry receives keyword-only callback default");
    require(edges.count({"entry", "annotation"}) == 0,
            "annotation does not become an entry argument");
    require(edges.count({"external_create", "__init__"}) != 0 &&
                edges.count({"external_create", "__call__"}) == 0,
            "an explicit class-method root receives its class, not an instance");
    for (const auto* callback : {"appended", "extended", "inserted"})
        require(edges.count({"mutations", callback}) != 0,
                "list mutator propagates element identity into iteration");
    require(edges.count({"mutations", "untouched"}) == 0,
            "custom append method does not receive built-in list semantics");
    for (const auto* callback : {"enumerated_first", "enumerated_second"}) {
        require(edges.count({"enumerate_callbacks", callback}) != 0,
                "enumerate retains the element in the second tuple position");
        require(edges.count({"inspect_enumerated_index", callback}) == 0,
                "enumerate does not put callbacks in the index position");
    }
    require(edges.count({"iterate_bag", "yielded"}) != 0,
            "iteration propagates the yielded callback");
    require(edges.count({"iterate_bag", "attribute_callback"}) == 0 &&
                edges.count({"iterate_bag", "unrelated_method"}) == 0,
            "iteration does not treat arbitrary object attributes as elements");
    require(edges.count({"access_item", "__getitem__"}) != 0 &&
                edges.count({"access_item", "item_callback"}) != 0,
            "subscription dispatches __getitem__ and propagates its result");
    require(edges.count({"access_item", "attribute_callback"}) == 0 &&
                edges.count({"access_item", "unrelated_index_method"}) == 0,
            "unknown subscript does not read arbitrary named attributes");
    cpygraph::CodeObjectId inherited = 0, derived_override = 0;
    for (const auto& code : package.codeObjects()) {
        if (code.name == "inherited" && code.parent != 0U &&
            package.codeObject(code.parent).name == "Base")
            inherited = code.id;
        if (code.name == "overridden" && code.parent != 0U &&
            package.codeObject(code.parent).name == "Derived")
            derived_override = code.id;
    }
    bool resolves_override = false;
    for (const auto& edge : result.graph.edges())
        if (edge.caller == inherited && edge.target &&
            edge.target->code == derived_override)
            resolves_override = true;
    require(resolves_override,
            "inherited method retains the derived receiver for virtual dispatch");
    cpygraph::CodeObjectId repr_code = 0, str_code = 0, derived_label = 0;
    for (const auto& code : package.codeObjects()) {
        if (code.parent == 0U) continue;
        const auto& owner = package.codeObject(code.parent).name;
        if (owner == "RepresentationBase" && code.name == "__repr__") repr_code = code.id;
        if (owner == "RepresentationBase" && code.name == "__str__") str_code = code.id;
        if (owner == "RepresentationDerived" && code.name == "label") derived_label = code.id;
    }
    for (const auto caller : {repr_code, str_code}) {
        bool found = false;
        for (const auto& edge : result.graph.edges())
            if (edge.caller == caller && edge.target && edge.target->code == derived_label)
                found = true;
        require(found, "builtin conversion passes the actual receiver to inherited special methods");
    }
    return 0;
}
