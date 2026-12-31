#pragma once

#include "ux/core/io.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ux::win32 {

using Win32Fn = int (*)(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

struct Entry {
    std::string_view name;
    Win32Fn fn;
    bool normalize_crlf = false; // Strictly true only for pbpaste / xclip -o (clipboard CF_UNICODETEXT)
};

std::size_t registered_count() noexcept;
const Entry* find_translator(std::string_view name) noexcept;
int run_translator(std::string_view name, const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

} // namespace ux::win32
