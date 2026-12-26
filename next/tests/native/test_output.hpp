#pragma once

#include <cstdlib>
#include <filesystem>
#include <stdexcept>

// Native tests run from next/ to read the checked-in fixtures. Only the
// launcher owns the disposable output directory and retires it on exit.
inline std::filesystem::path wvd_test_output() {
    namespace fs = std::filesystem;
    const auto *value = _wgetenv(L"WVD_CLOSURE_ROOT");
    if (!value || !*value) throw std::runtime_error("WVD_CLOSURE_ROOT_REQUIRED");
    const fs::path root(value);
    const auto parent = fs::absolute(".local/tmp");
    if (!root.is_absolute() || root.parent_path() != parent ||
        root.filename() == "." || root.filename() == ".." || !fs::is_directory(root) ||
        fs::canonical(root) != root || fs::canonical(parent) != parent)
        throw std::runtime_error("TEST_OUTPUT_OUTSIDE_SCRATCH");
    return root;
}
