#pragma once

#include "bytecode/code_object_loader.h"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace cpygraph::package {

struct PackageCompilationOptions {
    // Treat the supplied directory itself as the source root.  This supports
    // monorepositories with several src/ trees while preserving the historic
    // single-package src-layout selection for callers that leave it false.
    bool use_input_as_source_root{false};
    // Optional predicate over a source path relative to the selected source
    // root. Returning false omits that module before compilation.
    std::function<bool(const std::filesystem::path&)> include_source;
    // Keep successfully compiled modules when another discovered source is
    // incompatible with the selected interpreter. The default remains
    // fail-fast for existing callers.
    bool continue_on_error{false};
};

struct CompilationFailure {
    std::filesystem::path source_path;
    int exit_status{};
};

struct CompiledModule {
    std::string name;
    std::filesystem::path source_path;
    std::filesystem::path bytecode_path;
    bool is_package{false};
};

// Owns the temporary bytecode files produced for one package. The files stay
// valid until this object is destroyed, making the compile/load boundary
// explicit without leaking build artifacts into the source tree.
class CompiledPackage {
public:
    CompiledPackage(CompiledPackage&& other) noexcept;
    CompiledPackage& operator=(CompiledPackage&& other) noexcept;
    ~CompiledPackage();

    CompiledPackage(const CompiledPackage&) = delete;
    CompiledPackage& operator=(const CompiledPackage&) = delete;

    const std::filesystem::path& sourceRoot() const noexcept { return source_root_; }
    const std::vector<CompiledModule>& modules() const noexcept { return modules_; }
    const std::vector<CompilationFailure>& failures() const noexcept {
        return failures_;
    }
    std::string_view pythonVersion() const noexcept { return python_version_; }

private:
    friend class PackageCompiler;
    CompiledPackage(std::filesystem::path source_root,
                    std::filesystem::path temporary_root,
                    std::vector<CompiledModule> modules,
                    std::vector<CompilationFailure> failures,
                    std::string python_version);

    void cleanup() noexcept;

    std::filesystem::path source_root_;
    std::filesystem::path temporary_root_;
    std::vector<CompiledModule> modules_;
    std::vector<CompilationFailure> failures_;
    std::string python_version_;
};

class PackageCompiler {
public:
    // An empty executable selects the interpreter CPyGraph was built with.
    explicit PackageCompiler(std::filesystem::path python_executable = {});

    CompiledPackage compile(
        const std::filesystem::path& package_path) const;
    CompiledPackage compileWithOptions(
        const std::filesystem::path& package_path,
        const PackageCompilationOptions& options) const;
    const std::filesystem::path& pythonExecutable() const noexcept {
        return python_executable_;
    }

private:
    std::filesystem::path python_executable_;
};

struct LoadedModule {
    std::string name;
    std::filesystem::path source_path;
    bool is_package{false};
    bytecode::LoadedCodeObject code;
};

class LoadedPackage {
public:
    LoadedPackage(std::filesystem::path source_root,
                  std::vector<LoadedModule> modules,
                  std::string python_version);

    const std::filesystem::path& sourceRoot() const noexcept { return source_root_; }
    const std::vector<LoadedModule>& modules() const noexcept { return modules_; }
    std::string_view pythonVersion() const noexcept { return python_version_; }

private:
    std::filesystem::path source_root_;
    std::vector<LoadedModule> modules_;
    std::string python_version_;
};

class PackageLoader {
public:
    LoadedPackage load(const CompiledPackage& package) const;
    // Decode one native .pyc artifact directly. No source discovery or
    // compilation occurs, and the file must match the linked CPython runtime.
    LoadedPackage loadBytecode(
        const std::filesystem::path& bytecode_path) const;
    // Load one source-free program with explicit import identities. Paths to
    // source files are diagnostic metadata and are never opened.
    LoadedPackage loadBytecode(const std::vector<CompiledModule>& modules,
                              const std::filesystem::path& source_root = {}) const;
};

}  // namespace cpygraph::package
