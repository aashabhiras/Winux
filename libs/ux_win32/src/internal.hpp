#pragma once

#include "ux/win32/registry.hpp"
#include "ux/core/utf.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <string>
#include <string_view>
#include <vector>

namespace ux::win32::detail {

inline void write_out(ux::core::IoCtx& ctx, std::string_view s) {
    if (ctx.out) ctx.out->write_str(s);
}

inline void write_err(ux::core::IoCtx& ctx, std::string_view s) {
    if (ctx.err) ctx.err->write_str(s);
}

inline std::string w2u8(std::wstring_view w) {
    return ux::core::wide_to_utf8(w).value_or(std::string());
}

inline std::wstring u82w(std::string_view s) {
    return ux::core::utf8_to_wide(s).value_or(std::wstring());
}

inline std::string fmt_human_bytes(std::uint64_t bytes) {
    static constexpr const char* kUnits[] = {"B", "K", "M", "G", "T", "P"};
    double v = static_cast<double>(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 5) { v /= 1024.0; ++u; }
    char buf[32];
    if (u == 0) std::snprintf(buf, sizeof(buf), "%lluB", static_cast<unsigned long long>(bytes));
    else std::snprintf(buf, sizeof(buf), "%.1f%s", v, kUnits[u]);
    return buf;
}

int cmd_ps(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_kill(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_df(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_free(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_uptime(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_uname(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_ip(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_ss(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_open(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_pbcopy(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_pbpaste(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_xclip(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

} // namespace ux::win32::detail
