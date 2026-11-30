#include "api/package.h"
#include "test_support.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <unordered_map>
#include <unistd.h>

namespace {
using Edges = std::set<std::pair<std::string, std::string>>;

Edges analyze(const std::string& invocation, unsigned index,
              const std::string& definitions = {}, bool flow = false) {
    std::cerr << "Attribute case " << index << ": " << invocation << '\n';
    const auto root = std::filesystem::temp_directory_path() /
        ("cpygraph-attribute-access-" + std::to_string(::getpid()) + "-" + std::to_string(index));
    std::filesystem::create_directories(root);
    std::ofstream(root / "helper.py") << R"PY(
def module_call(action, token): action()
def unrelated_module_call(): pass
)PY";
    const auto source = root / "probe.py";
    std::ofstream(source) << R"PY(
def callback(): pass
def wrong_receiver(): pass
def fallback(): pass
class Base:
    def with_default(self, action=callback): action()
    def selected(self, action):
        self.pick()()
        action()
    def pick(self): return wrong_receiver
class Derived(Base):
    def pick(self): return callback
    def unrelated(self): pass
    @property
    def property_callback(self): return callback
class Other:
    def other_method(self): pass
def name(): return 'selected'
)PY" << definitions << "\ndef invoke():\n    obj = Derived()\n"
        << invocation << "\ninvoke()\n";
    const auto compiled = cpygraph::package::PackageCompiler().compile(root);
    // Analysis must work after the fixture's source has been removed.
    std::filesystem::remove(source);
    std::filesystem::remove(root / "helper.py");
    const auto loaded = cpygraph::package::PackageLoader().load(compiled);
    const auto package = cpygraph::package::PackageAnalyzer().analyze(loaded);
    cpygraph::PTASensitivityConfiguration sensitivity;
    if (flow) {
        sensitivity.level = cpygraph::PTASensitivityLevel::Selective;
        for (const auto& code : package.codeObjects())
            sensitivity.functions.push_back({code.id, cpygraph::PTASensitivity::Flow});
    }
    const auto graph = cpygraph::package::GraphBuilder().callGraph(package, {}, sensitivity);
    std::unordered_map<cpygraph::CodeObjectId, std::string> names;
    for (const auto& code : package.codeObjects()) {
        auto name = code.name;
        if (code.parent != 0U && package.codeObject(code.parent).name != "<module>")
            name = package.codeObject(code.parent).name + "." + name;
        names.emplace(code.id, name);
    }
    Edges edges;
    for (const auto& edge : graph.graph.edges())
        if (edge.target) edges.emplace(names.at(edge.caller), names.at(edge.target->code));
    std::filesystem::remove_all(root);
    return edges;
}
}

int main() {
    unsigned index = 0;
    for (const auto* invocation : {
            "    obj.selected(callback)",
            "    method = obj.selected\n    method(callback)",
            "    method = getattr(obj, 'selected')\n    method(callback)",
            "    method = getattr(obj, name(), fallback)\n    method(callback)"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"invoke", "Base.selected"}) != 0,
                "all attribute access forms resolve the same inherited method");
        require(edges.count({"Base.selected", "Derived.pick"}) != 0,
                "stored and dynamic bound methods retain the derived receiver");
        require(edges.count({"Base.selected", "callback"}) != 0,
                "bound invocation propagates explicit arguments and returns");
        require(edges.count({"invoke", "Derived.unrelated"}) == 0 &&
                    edges.count({"invoke", "Other.other_method"}) == 0,
                "a known attribute name excludes unrelated methods");
    }
    for (const auto* invocation : {
            "    obj.property_callback()",
            "    getattr(obj, 'property_callback')()"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"invoke", "Derived.property_callback"}) != 0 &&
                    edges.count({"invoke", "callback"}) != 0,
                "literal and dynamic attribute reads share property dispatch");
    }
    const auto missing = analyze("    getattr(obj, 'missing', fallback)()", ++index);
    require(missing.count({"invoke", "fallback"}) != 0,
            "getattr default flows when the requested field is absent");
    const auto dynamic = analyze("    getattr(obj, input())(callback)", ++index);
    require(dynamic.count({"invoke", "Base.selected"}) != 0 &&
                dynamic.count({"invoke", "Derived.unrelated"}) != 0 &&
                dynamic.count({"invoke", "Other.other_method"}) == 0,
            "an unresolved name ranges over receiver attributes, not the package");
    for (const auto* invocation : {
            "    import helper\n    helper.module_call(callback, None)",
            "    import helper\n    getattr(helper, 'module_call')(callback, None)"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"module_call", "callback"}) != 0 &&
                    edges.count({"invoke", "unrelated_module_call"}) == 0,
                "module attributes preserve explicit arguments without a bound receiver");
    }
    const std::string hooks = R"PY(
class Missing:
    def __getattr__(self, name): return callback
class Intercept:
    def __getattribute__(self, name): return callback
)PY";
    for (const auto* invocation : {
            "    Missing().dynamic()",
            "    getattr(Missing(), 'dynamic')()",
            "    Intercept().dynamic()",
            "    getattr(Intercept(), 'dynamic')()"}) {
        const auto edges = analyze(invocation, ++index, hooks);
        require(edges.count({"invoke", "callback"}) != 0,
                "literal and dynamic attribute reads propagate lookup-hook returns");
        require(edges.count({"invoke", "Other.other_method"}) == 0,
                "lookup hooks do not introduce unrelated receiver methods");
    }
    const auto written = analyze(
        "    obj.action = callback\n    getattr(obj, 'action')()", ++index);
    require(written.count({"invoke", "callback"}) != 0,
            "an instance field written before getattr reaches the shared read");
    const auto alias = analyze(
        "    method = obj.selected\n    box = [method]\n    box[0](callback)", ++index);
    require(alias.count({"Base.selected", "Derived.pick"}) != 0,
            "bound receivers survive storage in and loading from a collection");
    const std::string class_access = R"PY(
class Methods:
    @staticmethod
    def static(action, token): action()
    @classmethod
    def factory(cls, action): action()
)PY";
    for (const auto* invocation : {
            "    Methods.static(callback, None)",
            "    Methods().static(callback, None)",
            "    getattr(Methods(), 'static')(callback, None)"}) {
        const auto edges = analyze(invocation, ++index, class_access);
        require(edges.count({"Methods.static", "callback"}) != 0,
                "static methods do not receive an implicit instance or class argument");
    }
    for (const auto* invocation : {
            "    Methods.factory(callback)",
            "    getattr(Methods, 'factory')(callback)",
            "    method = Methods().factory\n    method(callback)"}) {
        const auto edges = analyze(invocation, ++index, class_access);
        require(edges.count({"Methods.factory", "callback"}) != 0,
                "class methods preserve the class binding across access forms");
    }
    for (const auto* invocation : {
            "    Base.selected(obj, callback)",
            "    method = Base.selected\n    method(obj, callback)"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"Base.selected", "Derived.pick"}) != 0 &&
                    edges.count({"Base.selected", "callback"}) != 0,
                "class access to an ordinary function preserves the explicit instance argument");
    }
    const std::string descriptor = R"PY(
class Descriptor:
    def __get__(self, instance, owner): return instance.pick()
class DescriptorOwner(Derived):
    value = Descriptor()
)PY";
    for (const auto* invocation : {
            "    DescriptorOwner().value()",
            "    getattr(DescriptorOwner(), 'value')()"}) {
        const auto edges = analyze(invocation, ++index, descriptor);
        require(edges.count({"invoke", "Descriptor.__get__"}) != 0 &&
                    edges.count({"Descriptor.__get__", "Derived.pick"}) != 0 &&
                    edges.count({"invoke", "callback"}) != 0,
                "attribute resolution supplies descriptor, instance, and getter return flow");
    }
    for (const auto* invocation : {
            "    method = obj.with_default\n    method()",
            "    getattr(obj, 'with_default')()"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"Base.with_default", "callback"}) != 0,
                "bound methods retain their underlying function defaults");
    }
    const auto mapping = analyze(
        "    values = {'selected': callback}\n    getattr(values, input(), fallback)()", ++index);
    require(mapping.count({"invoke", "callback"}) == 0 &&
                mapping.count({"invoke", "fallback"}) != 0,
            "unknown attribute names do not turn dictionary contents into attributes");
    for (const auto* invocation : {
            "    setattr(obj, 'payload', callback)\n    obj.payload()",
            "    setattr(obj, 'payload', callback)\n    getattr(obj, 'payload')()",
            "    setattr(obj, input(), callback)\n    getattr(obj, 'payload')()"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"invoke", "callback"}) != 0,
                "dynamic writes and direct/dynamic reads share receiver and name resolution");
    }
    const auto other_field = analyze(
        "    setattr(obj, 'payload', callback)\n    getattr(obj, 'other', fallback)()", ++index);
    require(other_field.count({"invoke", "callback"}) == 0 &&
                other_field.count({"invoke", "fallback"}) != 0,
            "a write to a known name does not populate another attribute");
    const auto other_receiver = analyze(
        "    import external\n    setattr(external.make(), input(), callback)\n"
        "    getattr(obj, 'missing', fallback)()", ++index);
    require(other_receiver.count({"invoke", "callback"}) == 0 &&
                other_receiver.count({"invoke", "fallback"}) != 0,
            "an unresolved write receiver does not establish concrete aliases to every object");
    const auto distinct_receiver = analyze(
        "    setattr(Other(), input(), callback)\n"
        "    getattr(obj, 'missing', fallback)()", ++index);
    require(distinct_receiver.count({"invoke", "callback"}) == 0 &&
                distinct_receiver.count({"invoke", "fallback"}) != 0,
            "an unknown attribute name does not erase the receiver identity");
    const auto shared_receiver = analyze(
        "    alias = obj\n    setattr(alias, input(), callback)\n"
        "    getattr(obj, 'payload')()", ++index);
    require(shared_receiver.count({"invoke", "callback"}) != 0,
            "unknown-name writes flow through a concrete receiver alias");
    const std::string polymorphic = R"PY(
class First:
    def action(self): return callback
    def run(self): self.action()()
class Second:
    def action(self): return wrong_receiver
    def run(self): self.action()()
)PY";
    for (const auto* invocation : {
            "    for item in [First(), Second()]:\n        item.run()",
            "    for method in [First().run, Second().run]:\n        method()"}) {
        const auto edges = analyze(invocation, ++index, polymorphic);
        require(edges.count({"invoke", "First.run"}) != 0 &&
                    edges.count({"invoke", "Second.run"}) != 0 &&
                    edges.count({"First.run", "First.action"}) != 0 &&
                    edges.count({"Second.run", "Second.action"}) != 0,
                "polymorphic calls retain both valid receiver-target pairs");
        require(edges.count({"First.run", "Second.action"}) == 0 &&
                    edges.count({"Second.run", "First.action"}) == 0,
                "a polymorphic call binds each method to its own receiver");
    }
    const std::string polymorphic_properties = R"PY(
class First:
    def action(self): return callback
    @property
    def value(self): return self.action()
class Second:
    def action(self): return wrong_receiver
    @property
    def value(self): return self.action()
)PY";
    for (const auto* invocation : {
            "    for item in [First(), Second()]:\n        item.value()",
            "    for item in [First(), Second()]:\n        getattr(item, 'value')()"}) {
        const auto edges = analyze(invocation, ++index, polymorphic_properties);
        require(edges.count({"First.value", "First.action"}) != 0 &&
                    edges.count({"Second.value", "Second.action"}) != 0 &&
                    edges.count({"invoke", "callback"}) != 0 &&
                    edges.count({"invoke", "wrong_receiver"}) != 0,
                "polymorphic property access preserves both getter results");
        require(edges.count({"First.value", "Second.action"}) == 0 &&
                    edges.count({"Second.value", "First.action"}) == 0,
                "each property getter receives its matching receiver");
    }
    const std::string polymorphic_hooks = R"PY(
class First:
    def action(self): return callback
    def __getattr__(self, name): return self.action()
class Second:
    def action(self): return wrong_receiver
    def __getattr__(self, name): return self.action()
)PY";
    for (const auto* invocation : {
            "    for item in [First(), Second()]:\n        item.missing()",
            "    for item in [First(), Second()]:\n        getattr(item, 'missing')()"}) {
        const auto edges = analyze(invocation, ++index, polymorphic_hooks);
        require(edges.count({"First.__getattr__", "First.action"}) != 0 &&
                    edges.count({"Second.__getattr__", "Second.action"}) != 0 &&
                    edges.count({"invoke", "callback"}) != 0 &&
                    edges.count({"invoke", "wrong_receiver"}) != 0,
                "polymorphic attribute hooks retain their receivers and returns");
        require(edges.count({"First.__getattr__", "Second.action"}) == 0 &&
                    edges.count({"Second.__getattr__", "First.action"}) == 0,
                "attribute hooks do not share unrelated receiver objects");
    }
    const std::string operator_results = R"PY(
class Result:
    def action(self): callback()
class Operand:
    def action(self): wrong_receiver()
    def __add__(self, other): return Result()
    def __eq__(self, other): return Result()
class SelfResult:
    def action(self): callback()
    def __add__(self, other): return self
    def __eq__(self, other): return self
)PY";
    for (const auto* invocation : {
            "    result = Operand() + Operand()\n    result.action()",
            "    result = Operand() == Operand()\n    result.action()"}) {
        const auto edges = analyze(invocation, ++index, operator_results);
        require(edges.count({"invoke", "Result.action"}) != 0 &&
                    edges.count({"invoke", "Operand.action"}) == 0,
                "attribute access on an operator result does not also read the operands");
    }
    for (const auto* invocation : {
            "    result = SelfResult() + SelfResult()\n    result.action()",
            "    result = SelfResult() == SelfResult()\n    result.action()"}) {
        const auto edges = analyze(invocation, ++index, operator_results);
        require(edges.count({"invoke", "SelfResult.action"}) != 0,
                "operator results retain their receiver when the method returns self");
    }
    const std::string runtime_protocols = R"PY(
class Truth:
    def __bool__(self):
        callback()
        return True
    def __len__(self):
        wrong_receiver()
        return 1
class Indexed:
    def __getitem__(self, key): return callback
class Iterator:
    def __next__(self): return callback
class Default:
    def __next__(self): return wrong_receiver
def replacement(key): return fallback
)PY";
    for (const auto* invocation : {
            "    bool(Truth())",
            "    predicate = bool\n    predicate(Truth())",
            "    import builtins\n    builtins.bool(Truth())",
            "    from builtins import bool as predicate\n    predicate(Truth())",
            "    if Truth():\n        pass"}) {
        const auto edges = analyze(invocation, ++index, runtime_protocols);
        require(edges.count({"invoke", "Truth.__bool__"}) != 0 &&
                    edges.count({"invoke", "Truth.__len__"}) == 0,
                "native and builtin truth tests share ordered type-based dispatch");
    }
    const auto implicit_item = analyze(
        "    item = Indexed()\n    item.__getitem__ = replacement\n    item[0]()",
        ++index, runtime_protocols);
    require(implicit_item.count({"invoke", "Indexed.__getitem__"}) != 0 &&
                implicit_item.count({"invoke", "callback"}) != 0 &&
                implicit_item.count({"invoke", "replacement"}) == 0,
            "implicit subscription looks up the type rather than an instance override");
    const auto explicit_item = analyze(
        "    item = Indexed()\n    item.__getitem__ = replacement\n    item.__getitem__(0)()",
        ++index, runtime_protocols);
    require(explicit_item.count({"invoke", "replacement"}) != 0,
            "explicit special-method attribute access retains ordinary lookup semantics");
    const auto next_default = analyze("    next(Iterator(), Default())()", ++index, runtime_protocols);
    require(next_default.count({"invoke", "Iterator.__next__"}) != 0 &&
                next_default.count({"invoke", "Default.__next__"}) == 0,
            "a builtin protocol model uses its receiver argument, not every argument");
    const auto shadowed = analyze("    bool(Truth())()", ++index,
        runtime_protocols + "\ndef bool(value): return fallback\n");
    require(shadowed.count({"invoke", "fallback"}) != 0 &&
                shadowed.count({"invoke", "Truth.__bool__"}) == 0,
            "a shadowed builtin keeps the package function's semantics");
    const auto module_hook = analyze("    import probe\n    probe.missing()", ++index,
        "def __getattr__(name): return callback\n");
    require(module_hook.count({"invoke", "__getattr__"}) != 0 &&
                module_hook.count({"invoke", "callback"}) != 0,
            "module missing-attribute lookup uses its namespace hook");
    for (const auto* invocation : {
            "    import builtins\n    builtins.getattr(obj, 'selected')(callback)",
            "    from builtins import getattr as read\n    read(obj, 'selected')(callback)"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"invoke", "Base.selected"}) != 0 &&
                    edges.count({"Base.selected", "Derived.pick"}) != 0,
                "qualified and imported getattr use the shared attribute model");
    }
    for (const auto* invocation : {
            "    import builtins\n    builtins.setattr(obj, 'payload', callback)\n    obj.payload()",
            "    from builtins import setattr as write\n    write(obj, 'payload', callback)\n    obj.payload()"}) {
        const auto edges = analyze(invocation, ++index);
        require(edges.count({"invoke", "callback"}) != 0,
                "qualified and imported setattr preserve argument roles");
    }
    const auto qualified_enumerate = analyze(
        "    import builtins\n    for index, action in builtins.enumerate([callback]):\n        action()", ++index);
    require(qualified_enumerate.count({"invoke", "callback"}) != 0,
            "qualified enumeration uses its iterable argument rather than the module receiver");
    const std::string setters = R"PY(
def setter_observed(): pass
class Writable:
    @property
    def value(self): return self.saved
    @value.setter
    def value(self, action):
        setter_observed()
        self.saved = action
class WriteDescriptor:
    def __set__(self, instance, action):
        setter_observed()
        instance.saved = action
class DescriptorWriter:
    value = WriteDescriptor()
)PY";
    for (const auto* invocation : {
            "    writer = Writable()\n    writer.value = callback\n    writer.value()",
            "    writer = Writable()\n    setattr(writer, 'value', callback)\n    writer.value()",
            "    writer = DescriptorWriter()\n    writer.value = callback\n    writer.saved()",
            "    writer = DescriptorWriter()\n    setattr(writer, 'value', callback)\n    writer.saved()"}) {
        const auto edges = analyze(invocation, ++index, setters);
        require((edges.count({"Writable.value", "setter_observed"}) != 0 ||
                    edges.count({"WriteDescriptor.__set__", "setter_observed"}) != 0) &&
                    edges.count({"invoke", "callback"}) != 0,
                "direct and dynamic writes invoke the setter and propagate its value");
    }
    const std::string class_identity = R"PY(
class Clone:
    def __init__(self): pass
    def copy(self): return self.__class__()
    def action(self): return callback
class OtherClone:
    def __init__(self): pass
    def action(self): return wrong_receiver
)PY";
    for (const auto* invocation : {
            "    Clone().copy().action()()",
            "    getattr(Clone(), '__class__')().action()()"}) {
        const auto edges = analyze(invocation, ++index, class_identity);
        require(edges.count({"invoke", "callback"}) != 0 &&
                    edges.count({"invoke", "wrong_receiver"}) == 0,
                "instance class access retains its constructor and return identity");
    }
    const auto class_default = analyze(
        "    getattr(Clone(), '__class__', OtherClone)().action()()", ++index, class_identity);
    require(class_default.count({"invoke", "callback"}) != 0,
            "a getattr default does not replace the known native class result");
    const auto class_override = analyze(
        "    Override().__class__().action()()", ++index, class_identity + R"PY(
class Override:
    @property
    def __class__(self): return Clone
)PY");
    require(class_override.count({"invoke", "callback"}) != 0 &&
                class_override.count({"invoke", "wrong_receiver"}) == 0,
            "an explicit class descriptor takes precedence over native class lookup");
    const std::string runtime_values = R"PY(
class RuntimeItem:
    def work(self): callback()
    def __str__(self): return 'item'
class RuntimeItems:
    def __iter__(self): yield RuntimeItem()
def convert(item):
    item.work()
    return item
class Representation:
    def __repr__(self): return 'repr'
)PY";
    for (const auto* invocation : {
            "    [RuntimeItem()].pop().work()",
            "    for item in list(RuntimeItems()): item.work()",
            "    for index, item in enumerate(RuntimeItems()): item.work()",
            "    for item in tuple(RuntimeItems()): item.work()",
            "    for item in list(map(convert, [RuntimeItem()])): item.work()"}) {
        const auto edges = analyze(invocation, ++index, runtime_values);
        require(edges.count({"RuntimeItem.work", "callback"}) != 0,
                "runtime collection operations preserve element flow");
        require(edges.count({"invoke", "wrong_receiver"}) == 0,
                "collection elements do not acquire unrelated receivers");
    }
    for (const auto* invocation : {
            "    str(RuntimeItem())",
            "    print(RuntimeItem())",
            "    f'{RuntimeItem()}'",
            "    ''.join(map(str, [RuntimeItem()]))"}) {
        const auto edges = analyze(invocation, ++index, runtime_values);
        require(edges.count({"invoke", "RuntimeItem.__str__"}) != 0,
                "runtime conversions resolve the value's special method");
    }
    const auto repr_fallback = analyze("    str(Representation())", ++index, runtime_values);
    require(repr_fallback.count({"invoke", "Representation.__repr__"}) != 0,
            "object str falls back to repr when str is not overridden");
    const auto delegated_write = analyze(
        "    writer = Delegating()\n    writer.value = callback\n    writer.value()", ++index, setters + R"PY(
class Delegating(Writable):
    def __setattr__(self, name, value):
        object.__setattr__(self, name, value)
)PY");
    require(delegated_write.count({"Delegating.__setattr__", "Writable.value"}) != 0 &&
                delegated_write.count({"invoke", "callback"}) != 0,
            "object setattr delegates to the property setter without repeating the override");
    const std::string runtime_callbacks = runtime_values + R"PY(
class Mapper:
    def convert(self, item): return item
class Cursor:
    def __iter__(self): return self
    def __next__(self): return RuntimeItem()
    def work(self): callback()
def pair(left, right):
    left.work()
    right.work()
    return left
class Alternate:
    def work(self): fallback()
class ConversionOrder:
    def __str__(self): callback(); return 'str'
    def __repr__(self): wrong_receiver(); return 'repr'
    def __format__(self, spec): fallback(); return 'formatted'
)PY";
    for (const auto* invocation : {
            "    for item in map(Mapper().convert, [RuntimeItem()]): item.work()",
            "    for item in list(Cursor()): item.work()",
            "    next(iter([RuntimeItem()])).work()",
            "    values = []\n    values.extend(Cursor())\n    values.pop().work()",
            "    import builtins\n    for item in builtins.map(convert, builtins.list(RuntimeItems())): item.work()"}) {
        const auto edges = analyze(invocation, ++index, runtime_callbacks);
        require(edges.count({"RuntimeItem.work", "callback"}) != 0,
                "iterator and callback boundaries carry elements with correct receivers");
    }
    const auto multi_map = analyze("    list(map(pair, [RuntimeItem()], [Alternate()]))", ++index, runtime_callbacks);
    require(multi_map.count({"pair", "RuntimeItem.work"}) && multi_map.count({"pair", "Alternate.work"}),
            "map binds an element from each iterable to the corresponding parameter");
    const auto str_order = analyze("    str(ConversionOrder())", ++index, runtime_callbacks);
    require(str_order.count({"ConversionOrder.__str__", "callback"}) &&
                !str_order.count({"ConversionOrder.__repr__", "wrong_receiver"}),
            "str uses an overridden str method before repr");
    const auto format_order = analyze("    f'{ConversionOrder()}'", ++index, runtime_callbacks);
    require(format_order.count({"ConversionOrder.__format__", "fallback"}) &&
                !format_order.count({"ConversionOrder.__str__", "callback"}),
            "format uses an overridden format method before str");
    const auto print_keyword = analyze("    print('literal', file=ConversionOrder())", ++index, runtime_callbacks);
    require(!print_keyword.count({"invoke", "ConversionOrder.__str__"}),
            "print does not convert its output stream to text");
    const auto shadow_map = analyze("    list(map(convert, [RuntimeItem()]))", ++index,
        runtime_values + "\ndef map(function, values): return []\n");
    require(!shadow_map.count({"invoke", "convert"}), "a shadowed map is not a runtime builtin");
    for (const auto* invocation : {"    f'{ConversionOrder()!r}'", "    f'{ConversionOrder()!a}'"}) {
        const auto edges = analyze(invocation, ++index, runtime_callbacks);
        require(edges.count({"invoke", "ConversionOrder.__repr__"}) &&
                    !edges.count({"invoke", "ConversionOrder.__format__"}) &&
                    !edges.count({"invoke", "ConversionOrder.__str__"}),
                "explicit repr and ascii conversions precede formatting");
    }
    const auto explicit_str = analyze("    f'{ConversionOrder()!s}'", ++index, runtime_callbacks);
    require(explicit_str.count({"invoke", "ConversionOrder.__str__"}) &&
                !explicit_str.count({"invoke", "ConversionOrder.__format__"}),
            "explicit str conversion formats the returned string");
    const auto invalid_format = analyze("    format(Representation(), 'nonempty')", ++index, runtime_callbacks);
    require(!invalid_format.count({"invoke", "Representation.__repr__"}),
            "default object formatting rejects a known nonempty format specification");
    require(!delegated_write.count({"Delegating.__setattr__", "Delegating.__setattr__"}),
            "object setattr bypasses the user's setattr override");
    const auto iterator_identity = analyze("    iter(Cursor()).work()", ++index, runtime_callbacks);
    require(iterator_identity.count({"invoke", "Cursor.work"}),
            "iter preserves the object returned by an overridden iter method");
    const auto delegated_iteration = analyze(
        "    for item in list(delegated()): item.work()", ++index,
        runtime_values + "\ndef delegated(): yield from RuntimeItems()\n");
    require(delegated_iteration.count({"RuntimeItem.work", "callback"}),
            "yield from forwards elements rather than the delegated iterator identity");
    const auto dynamic_pop = analyze("    getattr([RuntimeItem()], 'pop')().work()", ++index, runtime_values);
    require(dynamic_pop.count({"RuntimeItem.work", "callback"}),
            "dynamic and direct list method access share the same runtime model");
    for (const auto* invocation : {
            "    for item in [RuntimeItem()][:]: item.work()",
            "    for item in [RuntimeItem()][::2]: item.work()",
            "    list(RuntimeItems())[0].work()",
            "    list(RuntimeItems())[:].pop().work()"}) {
        const auto edges = analyze(invocation, ++index, runtime_values);
        require(edges.count({"RuntimeItem.work", "callback"}),
                "slice results remain containers and indexing exposes their elements");
    }
    const auto recursive_slice = analyze(
        "    for item in sliced([RuntimeItem(), RuntimeItem()]): item.work()", ++index,
        runtime_values + R"PY(
def sliced(items):
    if len(items) > 1: return sliced(items[1:])
    return items
)PY");
    require(recursive_slice.count({"RuntimeItem.work", "callback"}),
            "recursive slicing converges while retaining element flow");
    const std::string replacement = R"PY(
class Replacement:
    def __iter__(self): yield RuntimeItem()
    def work(self): wrong_receiver()
class Subscription:
    def __setitem__(self, key, value): value.work()
)PY";
    for (const auto* invocation : {
            "    items = []\n    items[:] = Replacement()\n    for item in items: item.work()",
            "    items = []\n    items[slice(None)] = Replacement()\n    for item in items: item.work()",
            "    items = []\n    items[::2] = Replacement()\n    for item in items: item.work()"}) {
        const auto edges = analyze(invocation, ++index, runtime_values + replacement);
        require(edges.count({"invoke", "Replacement.__iter__"}) &&
                    edges.count({"invoke", "RuntimeItem.work"}),
                "list slice replacement consumes the replacement iterable's elements");
        require(!edges.count({"invoke", "Replacement.work"}),
                "list slice replacement does not store the replacement container as an element");
    }
    const auto item_store = analyze(
        "    items = [None]\n    items[0] = Replacement()\n    items[0].work()", ++index,
        runtime_values + replacement);
    require(item_store.count({"invoke", "Replacement.work"}) &&
                !item_store.count({"invoke", "Replacement.__iter__"}),
            "integer assignment stores the value without iterating it");
    const auto custom_store = analyze(
        "    Subscription()[:] = Replacement()", ++index, runtime_values + replacement);
    require(custom_store.count({"Subscription.__setitem__", "Replacement.work"}) &&
                !custom_store.count({"invoke", "Replacement.__iter__"}),
            "custom setitem receives the original replacement object for a slice key");
    const auto slice_identity = analyze(
        "    values = list([RuntimeItem()])\n    inspect_slice(values)", ++index,
        runtime_values + R"PY(
def inspect_slice(values):
    sliced = values[:]
    sliced.work()
)PY");
    require(!slice_identity.count({"inspect_slice", "RuntimeItem.work"}),
            "a slice returns a container, not an element stored in its summary field");
    const std::string prefix_classes = R"PY(
def aliased(self): callback()
class Dispatch:
    dispatch_run = aliased
    def unrelated(self): wrong_receiver()
    @property
    def dispatch_property(self): return callback
    @dispatch_property.setter
    def dispatch_property(self, value): callback()
    @property
    def unrelated_property(self): return wrong_receiver
    @unrelated_property.setter
    def unrelated_property(self, value): wrong_receiver()
)PY";
    for (const auto* operation : {
            "    key = 'dispatch_{}'.format(input())",
            "    key = 'DISPATCH_{}'.format(input()).lower()"}) {
        const auto edges = analyze(std::string(operation) +
            "\n    getattr(Dispatch(), key, fallback)()", ++index, prefix_classes);
        require(edges.count({"invoke", "aliased"}) && edges.count({"invoke", "fallback"}),
                "computed names retain matching aliases and missing-name defaults");
        require(!edges.count({"invoke", "Dispatch.unrelated"}) &&
                    !edges.count({"invoke", "Dispatch.unrelated_property"}),
                "native string prefixes exclude incompatible methods and properties");
        require(edges.count({"invoke", "Dispatch.dispatch_property"}),
                "matching properties remain possible for computed names");
    }
    const auto property_write = analyze(
        "    key = 'dispatch_{}'.format(input())\n"
        "    setattr(Dispatch(), key, callback)", ++index, prefix_classes);
    require(property_write.count({"invoke", "Dispatch.dispatch_property"}) &&
                !property_write.count({"invoke", "Dispatch.unrelated_property"}),
            "computed-name stores use the same property-name restriction as reads");
    const auto restricted_write = analyze(
        "    key = 'cache_{}'.format(input())\n"
        "    setattr(obj, key, callback)\n"
        "    obj.unrelated()", ++index);
    require(restricted_write.count({"invoke", "Derived.unrelated"}) &&
                !restricted_write.count({"invoke", "callback"}),
            "computed setattr names cannot overwrite an incompatible attribute");
    const auto matching_write = analyze(
        "    key = 'cache_{}'.format(input())\n"
        "    setattr(obj, key, callback)\n"
        "    obj.cache_item()", ++index);
    require(matching_write.count({"invoke", "callback"}),
            "computed setattr retains values for a compatible attribute name");
    const auto unconstrained = analyze(
        "    key = 'dispatch_{}'.format(input())\n"
        "    if input(): key = input()\n"
        "    getattr(Dispatch(), key, fallback)()", ++index, prefix_classes);
    require(unconstrained.count({"invoke", "Dispatch.unrelated"}),
            "an unknown name alternative at a control-flow join remains unrestricted");
    const auto custom_format = analyze(
        "    key = Formatter().format(input())\n"
        "    getattr(Dispatch(), key, fallback)()", ++index, prefix_classes + R"PY(
class Formatter:
    def format(self, value): return 'unrelated'
)PY");
    require(custom_format.count({"invoke", "Dispatch.unrelated"}),
            "custom format methods do not inherit native string-prefix semantics");
    const auto returned_argument = analyze(
        "    keep(callback)()\n"
        "    other = keep(wrong_receiver)", ++index, R"PY(
def keep(value):
    value.tag = fallback
    fallback()
    return value
)PY");
    require(returned_argument.count({"invoke", "callback"}) &&
                !returned_argument.count({"invoke", "wrong_receiver"}) &&
                returned_argument.count({"keep", "fallback"}),
            "unchanged argument returns preserve caller identity and body effects");
    const auto keyword_return = analyze(
        "    keep(value=callback)()\n"
        "    other = keep(value=wrong_receiver)", ++index, R"PY(
def keep(value=callback): return value
)PY");
    require(keyword_return.count({"invoke", "callback"}) &&
                !keyword_return.count({"invoke", "wrong_receiver"}),
            "unchanged argument return follows keyword bindings");
    const auto default_return = analyze("    keep()()", ++index, R"PY(
def keep(value=callback): return value
)PY");
    require(default_return.count({"invoke", "callback"}),
            "omitted arguments preserve default return flow");
    const auto overwritten_return = analyze("    replace(callback)()", ++index, R"PY(
def replace(value):
    value = wrong_receiver
    return value
)PY");
    require(overwritten_return.count({"invoke", "wrong_receiver"}),
            "reassigned formals cannot use an unchanged-argument summary");
    const auto captured_return = analyze("    replace(callback)()", ++index, R"PY(
def replace(value):
    def change():
        nonlocal value
        value = wrong_receiver
    change()
    return value
)PY");
    require(captured_return.count({"invoke", "wrong_receiver"}),
            "cell mutation preserves ordinary return propagation");
    const auto alternate_return = analyze("    choose(callback)()", ++index, R"PY(
def choose(value):
    if input(): return value
    return wrong_receiver
)PY");
    require(alternate_return.count({"invoke", "callback"}) &&
                alternate_return.count({"invoke", "wrong_receiver"}),
            "alternative return expressions retain both possible targets");
    const std::string intercepted_properties = R"PY(
class Intercept:
    @property
    def value(self): return None
    @value.setter
    def value(self, value): value()
    def __setattr__(self, name, value): fallback()
class Delegate(Intercept):
    def __setattr__(self, name, value):
        object.__setattr__(self, name, value)
)PY";
    for (const auto* operation : {"    item.value = callback",
                                  "    setattr(item, 'value', callback)"}) {
        const auto intercepted = analyze(std::string("    item = Intercept()\n") +
            operation, ++index, intercepted_properties);
        require(intercepted.count({"invoke", "Intercept.__setattr__"}) &&
                    intercepted.count({"Intercept.__setattr__", "fallback"}) &&
                    !intercepted.count({"invoke", "Intercept.value"}) &&
                    !intercepted.count({"Intercept.value", "callback"}),
                "custom setattr intercepts writes before property dispatch");
        const auto delegated = analyze(std::string("    item = Delegate()\n") +
            operation, ++index, intercepted_properties);
        require(delegated.count({"invoke", "Delegate.__setattr__"}) &&
                    delegated.count({"Delegate.__setattr__", "Intercept.value"}) &&
                    delegated.count({"Intercept.value", "callback"}) &&
                    !delegated.count({"invoke", "Intercept.value"}),
                "inherited property setter is called at the explicit delegation site");
    }
    const auto default_setter = analyze(
        "    object.__setattr__(Intercept(), 'value', callback)", ++index,
        intercepted_properties);
    require(default_setter.count({"invoke", "Intercept.value"}) &&
                default_setter.count({"Intercept.value", "callback"}) &&
                !default_setter.count({"invoke", "Intercept.__setattr__"}),
            "explicit default store bypasses the custom setattr override");
    const auto mixed_setters = analyze(
        "    writer = setattr\n"
        "    if input(): writer = object.__setattr__\n"
        "    writer(Intercept(), 'value', callback)", ++index, intercepted_properties);
    require(mixed_setters.count({"invoke", "Intercept.value"}) &&
                mixed_setters.count({"invoke", "Intercept.__setattr__"}) &&
                mixed_setters.count({"Intercept.value", "callback"}),
            "mixed setter callees retain both normal and explicit default paths");
    const std::string intercepted_descriptor = R"PY(
class Descriptor:
    def __set__(self, receiver, value): value()
class Intercept:
    value = Descriptor()
    def __setattr__(self, name, value): fallback()
class Delegate(Intercept):
    def __setattr__(self, name, value):
        object.__setattr__(self, name, value)
)PY";
    const auto descriptor_intercept = analyze(
        "    Intercept().value = callback", ++index, intercepted_descriptor);
    require(descriptor_intercept.count({"invoke", "Intercept.__setattr__"}) &&
                !descriptor_intercept.count({"invoke", "Descriptor.__set__"}),
            "custom setattr also intercepts user-defined descriptors");
    const auto descriptor_delegate = analyze(
        "    Delegate().value = callback", ++index, intercepted_descriptor);
    require(descriptor_delegate.count({"Delegate.__setattr__", "Descriptor.__set__"}) &&
                descriptor_delegate.count({"Descriptor.__set__", "callback"}) &&
                !descriptor_delegate.count({"invoke", "Descriptor.__set__"}),
            "explicit delegation invokes the descriptor with the original value");
    // A recent ordinary field store refines only this read. Other receivers,
    // aliases, calls, and Python hooks must retain the existing heap semantics.
    const std::string plain_box = "class Box: pass\n";
    const auto overwritten = analyze(
        "    box = Box()\n    box.action = callback\n"
        "    box.action = fallback\n    box.action()", ++index, plain_box, true);
    require(overwritten.count({"invoke", "fallback"}) &&
                !overwritten.count({"invoke", "callback"}),
            "same-local field read uses the latest uninterrupted store");
    const auto separate_objects = analyze(
        "    left = Box()\n    right = Box()\n"
        "    left.action = callback\n    right.action = fallback\n    left.action()",
        ++index, plain_box, true);
    require(separate_objects.count({"invoke", "callback"}),
            "a different receiver's store cannot kill the first object's callback");
    const auto alias_store = analyze(
        "    box = Box()\n    alias = box\n    box.action = callback\n"
        "    alias.action = fallback\n    box.action()", ++index, plain_box, true);
    require(alias_store.count({"invoke", "fallback"}),
            "an intervening alias store prevents stale local forwarding");
    const auto call_store = analyze(
        "    box = Box()\n    box.action = callback\n    mutate(box)\n    box.action()",
        ++index, plain_box + "def mutate(box): box.action = fallback\n", true);
    require(call_store.count({"invoke", "fallback"}),
            "a call between store and read prevents local forwarding");
    const auto hook_store = analyze(
        "    box = Box()\n    box.action = fallback\n    box.action()", ++index,
        "class Box:\n    def __getattribute__(self, name): return callback\n", true);
    require(hook_store.count({"invoke", "callback"}),
            "custom attribute hooks are not replaced by a recent raw store");
    return 0;
}
