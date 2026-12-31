#include "internal.hpp"

#include <array>

namespace ux::win32 {
namespace {

constexpr std::array<Entry, 13> kTranslators = {{
    {"ps", detail::cmd_ps, false},
    {"kill", detail::cmd_kill, false},
    {"df", detail::cmd_df, false},
    {"free", detail::cmd_free, false},
    {"uptime", detail::cmd_uptime, false},
    {"uname", detail::cmd_uname, false},
    {"ip", detail::cmd_ip, false},
    {"ss", detail::cmd_ss, false},
    {"xdg-open", detail::cmd_open, false},
    {"open", detail::cmd_open, false},
    {"pbcopy", detail::cmd_pbcopy, false},
    {"pbpaste", detail::cmd_pbpaste, true},
    {"xclip", detail::cmd_xclip, true},
}};

} // namespace

std::size_t registered_count() noexcept {
    return kTranslators.size();
}

const Entry* find_translator(std::string_view name) noexcept {
    for (const auto& e : kTranslators) {
        if (e.name == name) return &e;
    }
    return nullptr;
}

int run_translator(std::string_view name, const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    const auto* e = find_translator(name);
    if (!e) return 127;
    return e->fn(args, ctx);
}

} // namespace ux::win32
