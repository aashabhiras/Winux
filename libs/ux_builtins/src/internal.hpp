#pragma once

#include "ux/builtins/registry.hpp"
#include "ux/core/exit.hpp"
#include "ux/core/path.hpp"
#include "ux/core/utf.hpp"

#include <windows.h>

#include <string>
#include <string_view>
#include <vector>

namespace ux::builtins::detail {

struct UniqueHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit UniqueHandle(HANDLE handle = INVALID_HANDLE_VALUE) noexcept : h(handle) {}
    ~UniqueHandle() { if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h(o.h) { o.h = INVALID_HANDLE_VALUE; }
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) {
            if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
            h = o.h;
            o.h = INVALID_HANDLE_VALUE;
        }
        return *this;
    }
    bool valid() const noexcept { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};

struct UniqueFindHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit UniqueFindHandle(HANDLE handle = INVALID_HANDLE_VALUE) noexcept : h(handle) {}
    ~UniqueFindHandle() { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
    UniqueFindHandle(const UniqueFindHandle&) = delete;
    UniqueFindHandle& operator=(const UniqueFindHandle&) = delete;
    bool valid() const noexcept { return h != INVALID_HANDLE_VALUE; }
};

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

inline std::wstring long_path(const std::wstring& win_path) {
    if (win_path.size() <= 248 || win_path.starts_with(L"\\\\?\\")) {
        return win_path;
    }
    auto u8 = ux::core::wide_to_utf8(win_path);
    if (!u8) return win_path;
    auto lp = ux::core::ensure_long_path_prefix(*u8);
    return ux::core::utf8_to_wide(lp).value_or(win_path);
}

inline bool read_all_from_reader(ux::core::IReader* r, std::string& out, ux::core::IoCtx& ctx) {
    if (!r) return true;
    std::uint8_t buf[65536];
    while (true) {
        if (ctx.is_cancelled()) return false;
        auto res = r->read(buf);
        if (res.bytes > 0) {
            out.append(reinterpret_cast<const char*>(buf), res.bytes);
        }
        if (res.err == ux::core::IoErr::Eof) break;
        if (res.err != ux::core::IoErr::Ok) return false;
    }
    return true;
}

// Text builtins
int cmd_echo(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_cat(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_head(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_tail(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_wc(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_grep(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

// Filesystem builtins
int cmd_pwd(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_ls(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_cp(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_mv(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_rm(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_mkdir(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_touch(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_which(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_find(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_chmod(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

// Micro-builtins (zero-RPC fast path)
int cmd_true(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_false(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_whoami(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_hostname(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_nproc(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_basename(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_dirname(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_seq(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_expr(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_tr(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_date(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

// Pipe/hash builtins (zero-RPC fast path)
int cmd_cut(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_sort(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_uniq(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_tee(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_sha256sum(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);
int cmd_printf(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx);

} // namespace ux::builtins::detail
