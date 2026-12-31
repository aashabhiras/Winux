#include "internal.hpp"

#include <shellapi.h>

#include <cstring>
#include <string>

namespace ux::win32::detail {

int cmd_open(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 2) {
        write_err(ctx, "xdg-open: missing file or URL\n");
        return 1;
    }
    int rc = 0;
    for (std::size_t i = 1; i < args.size(); ++i) {
        HINSTANCE r = ShellExecuteW(nullptr, L"open", args[i].c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(r) <= 32) {
            write_err(ctx, "xdg-open: failed to open '" + w2u8(args[i]) + "'\n");
            rc = 1;
        }
    }
    return rc;
}

int cmd_pbcopy(const std::vector<std::wstring>&, ux::core::IoCtx& ctx) {
    std::string data;
    if (ctx.in) {
        std::uint8_t buf[65536];
        while (true) {
            auto r = ctx.in->read(buf);
            if (r.bytes > 0) data.append(reinterpret_cast<const char*>(buf), r.bytes);
            if (r.err == ux::core::IoErr::Eof) break;
            if (r.err != ux::core::IoErr::Ok) return 1;
        }
    }
    std::wstring wide = u82w(data);
    if (!OpenClipboard(nullptr)) return 1;
    EmptyClipboard();
    const SIZE_T bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) { CloseClipboard(); return 1; }
    void* ptr = GlobalLock(mem);
    if (ptr) {
        std::memcpy(ptr, wide.c_str(), bytes);
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem)) {
            GlobalFree(mem);
            CloseClipboard();
            return 1;
        }
    } else {
        GlobalFree(mem);
    }
    CloseClipboard();
    return 0;
}

int cmd_pbpaste(const std::vector<std::wstring>&, ux::core::IoCtx& ctx) {
    if (!OpenClipboard(nullptr)) return 1;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (!h) { CloseClipboard(); return 0; }
    const auto* wptr = static_cast<const wchar_t*>(GlobalLock(h));
    if (wptr) {
        std::string utf8 = w2u8(wptr);
        GlobalUnlock(h);
        // Note: CRLF normalization happens opt-in at pipeline writer layer when normalize_crlf=true,
        // or directly here for single-command invocations.
        std::string clean;
        clean.reserve(utf8.size());
        for (std::size_t i = 0; i < utf8.size(); ++i) {
            if (utf8[i] == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') continue;
            clean.push_back(utf8[i]);
        }
        write_out(ctx, clean);
    }
    CloseClipboard();
    return 0;
}

int cmd_xclip(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool output = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == L"-o") output = true;
    }
    return output ? cmd_pbpaste(args, ctx) : cmd_pbcopy(args, ctx);
}

} // namespace ux::win32::detail
