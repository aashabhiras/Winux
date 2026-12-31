#pragma once

#include "ux/core/io.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ux::builtins {

using BuiltinFn = int (*)(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

std::size_t registered_count() noexcept;
BuiltinFn find_builtin(std::string_view name) noexcept;
int run_builtin(std::string_view name, const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

// Shared path helper (resolves relative to ctx.cwd without touching process-global CWD)
std::wstring resolve_path(const std::wstring& cwd, const std::wstring& arg);

} // namespace ux::builtins
