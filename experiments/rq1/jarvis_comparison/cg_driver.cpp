// Experiment-only driver: explicit named roots; production analysis rules unchanged.
#include "api/package.h"
#include "common/package_cli.h"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <unordered_map>
#include <string_view>
constexpr std::string_view kModuleCodeName = "<module>";
constexpr std::string_view kLambdaCodeName = "<lambda>";
bool isImplicitFrame(std::string_view name) {
    return name == "<listcomp>" || name == "<dictcomp>" ||
           name == "<setcomp>" || name == "<genexpr>";
}
class QualifiedNames {
public:
    explicit QualifiedNames(const cpygraph::package::PackageAnalysis& package)
        : package_(package) {
        std::unordered_map<cpygraph::CodeObjectId, std::size_t> lambda_counts;
        for (const auto& code : package.codeObjects()) {
            if (code.name == kModuleCodeName) {
                names_.emplace(code.id, code.module_name);
                continue;
            }
            auto component = code.name;
            if (code.name == kLambdaCodeName)
                component = "<lambda" +
                    std::to_string(++lambda_counts[code.parent]) + ">";
            names_.emplace(code.id, names_.at(code.parent) + "." + component);
        }
    }

    const std::string& name(cpygraph::CodeObjectId id) const {
        return names_.at(id);
    }

    cpygraph::CodeObjectId projectedCaller(cpygraph::CodeObjectId id) const {
        while (isImplicitFrame(package_.codeObject(id).name))
            id = package_.codeObject(id).parent;
        return id;
    }

    bool isImplicit(cpygraph::CodeObjectId id) const {
        return isImplicitFrame(package_.codeObject(id).name);
    }

private:
    const cpygraph::package::PackageAnalysis& package_;
    std::unordered_map<cpygraph::CodeObjectId, std::string> names_;
};

int main(int argc,char** argv) {
    if (argc < 3) return 2;
    try {
        bool source_root = false;
        auto attributes = cpygraph::PTASensitivity::None;
        cpygraph::package::ExternalCallConfiguration external;
        for (int i = 3; i < argc; ++i) {
            const std::string_view option(argv[i]);
            if (option == "--flow") attributes = cpygraph::PTASensitivity::Flow;
            else if (option == "--source-root") source_root = true;
            else if (option == "--external-summaries" && i + 1 < argc) {
                std::ifstream catalogue(argv[++i]);
                if (!catalogue) throw std::runtime_error("cannot read summary catalogue");
                std::string target, path, qualname;
                while (catalogue >> std::quoted(target) >> std::quoted(path) >> std::quoted(qualname))
                    external.bytecode_summaries.push_back({target, path, qualname});
                if (!catalogue.eof()) throw std::runtime_error("invalid summary catalogue");
            } else return 2;
        }
        const auto package = [&] {
            if (!source_root) return cpygraph::tools::loadPackageAnalysis(argv[1]);
            cpygraph::package::PackageCompilationOptions options;
            options.use_input_as_source_root = true;
            auto compiled = cpygraph::package::PackageCompiler().compileWithOptions(argv[1], options);
            auto loaded = cpygraph::package::PackageLoader().load(compiled);
            return cpygraph::package::PackageAnalyzer().analyze(loaded);
        }();
        const QualifiedNames names(package);
        std::set<std::string> requested;
        std::ifstream input(argv[2]);
        if (!input) throw std::runtime_error("cannot read root manifest");
        std::string line;
        while(std::getline(input,line)) if(!line.empty()) requested.insert(line);
        std::vector<cpygraph::CodeObjectId> roots;
        for(const auto& code:package.codeObjects())
            if(requested.count(names.name(code.id))) roots.push_back(code.id);
        for (auto id : roots) requested.erase(names.name(id));
        if(!requested.empty()) {
            for(const auto& name:requested) std::cerr << "unmapped root: " << name << '\n';
            return 3;
        }
        cpygraph::PTASensitivityConfiguration sensitivity;
        if (attributes != cpygraph::PTASensitivity::None) {
            sensitivity.level = cpygraph::PTASensitivityLevel::Selective;
            for (const auto& code : package.codeObjects())
                sensitivity.functions.push_back({code.id, attributes});
        }
        const auto result=cpygraph::package::OnTheFlyCallGraphAnalyzer().analyze(package, roots, nullptr, sensitivity, external);
        std::set<std::pair<std::string,std::string>> edges;
        for(const auto& edge:result.graph.edges())
            if(edge.target && !names.isImplicit(edge.target->code))
                edges.emplace(names.name(names.projectedCaller(edge.caller)),names.name(edge.target->code));
        std::cout << "{\"root_count\":" << roots.size()
                  << ",\"discovered_code_objects\":" << package.codeObjects().size()
                  << ",\"analyzed_code_objects\":" << result.analyzed_code_object_count
                  << ",\"external_summary_cache\":{\"loaded_artifacts\":"
                  << result.external_summary_statistics.loaded_artifacts
                  << ",\"derived_functions\":" << result.external_summary_statistics.derived_functions
                  << ",\"instantiated_calls\":" << result.external_summary_statistics.instantiated_calls << '}'
                  << ",\"edges\":[";
        bool first=true;
        for(const auto& [caller,callee]:edges) {
            if(!first)std::cout << ',';
            first=false;
            std::cout << '[' << std::quoted(caller) << ',' << std::quoted(callee) << ']';
        }
        std::cout << "]}\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
