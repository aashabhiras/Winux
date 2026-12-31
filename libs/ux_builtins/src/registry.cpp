#include "internal.hpp"

#include <algorithm>
#include <array>

namespace ux::builtins {
namespace {

struct Entry {
    std::string_view name;
    BuiltinFn fn;
};

constexpr std::array<Entry, 33> kBuiltins = {{
    {"pwd", detail::cmd_pwd},
    {"echo", detail::cmd_echo},
    {"cat", detail::cmd_cat},
    {"head", detail::cmd_head},
    {"tail", detail::cmd_tail},
    {"wc", detail::cmd_wc},
    {"ls", detail::cmd_ls},
    {"cp", detail::cmd_cp},
    {"mv", detail::cmd_mv},
    {"rm", detail::cmd_rm},
    {"mkdir", detail::cmd_mkdir},
    {"touch", detail::cmd_touch},
    {"which", detail::cmd_which},
    {"grep", detail::cmd_grep},
    {"find", detail::cmd_find},
    {"chmod", detail::cmd_chmod},
    {"true", detail::cmd_true},
    {"false", detail::cmd_false},
    {"whoami", detail::cmd_whoami},
    {"hostname", detail::cmd_hostname},
    {"nproc", detail::cmd_nproc},
    {"basename", detail::cmd_basename},
    {"dirname", detail::cmd_dirname},
    {"seq", detail::cmd_seq},
    {"expr", detail::cmd_expr},
    {"tr", detail::cmd_tr},
    {"date", detail::cmd_date},
    {"cut", detail::cmd_cut},
    {"sort", detail::cmd_sort},
    {"uniq", detail::cmd_uniq},
    {"tee", detail::cmd_tee},
    {"sha256sum", detail::cmd_sha256sum},
    {"printf", detail::cmd_printf},
}};

} // namespace

std::size_t registered_count() noexcept {
    return kBuiltins.size();
}

BuiltinFn find_builtin(std::string_view name) noexcept {
    for (const auto& e : kBuiltins) {
        if (e.name == name) return e.fn;
    }
    return nullptr;
}

int run_builtin(std::string_view name, const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    auto fn = find_builtin(name);
    if (!fn) return 127;
    return fn(args, ctx);
}

std::wstring resolve_path(const std::wstring& cwd, const std::wstring& arg) {
    if (arg.empty()) return cwd;
    // Check /mnt/<drive>/... form
    auto u8 = ux::core::wide_to_utf8(arg);
    if (u8) {
        if (auto win = ux::core::wsl_to_win_path(*u8)) {
            auto w = ux::core::utf8_to_wide(*win);
            if (w) return *w;
        }
    }
    std::wstring norm = arg;
    std::replace(norm.begin(), norm.end(), L'/', L'\\');
    if (norm.size() >= 2 && norm[1] == L':') return norm;
    if (norm.starts_with(L"\\\\")) return norm;

    std::wstring base = cwd.empty() ? L"C:\\" : cwd;
    std::replace(base.begin(), base.end(), L'/', L'\\');
    if (!base.ends_with(L'\\')) base.push_back(L'\\');
    std::wstring combined = base + norm;

    // Normalize . and .. without touching process-global CWD
    DWORD needed = GetFullPathNameW(combined.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return combined;
    std::wstring full(needed, L'\0');
    DWORD len = GetFullPathNameW(combined.c_str(), needed, full.data(), nullptr);
    if (len == 0) return combined;
    full.resize(len);
    return full;
}

} // namespace ux::builtins
