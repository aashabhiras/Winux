#pragma once

#include "ux/builtins/registry.hpp"
#include "ux/core/exit.hpp"
#include "ux/core/io.hpp"
#include "ux/core/lexer.hpp"
#include "ux/core/path.hpp"
#include "ux/core/router.hpp"
#include "ux/core/utf.hpp"
#include "ux/win32/registry.hpp"
#include "wsl_client.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ux::cli {

class WinHandleReader final : public ux::core::IReader {
public:
    explicit WinHandleReader(HANDLE h, bool own = false) noexcept : h_(h), own_(own) {}
    ~WinHandleReader() override { close(); }
    WinHandleReader(const WinHandleReader&) = delete;
    WinHandleReader& operator=(const WinHandleReader&) = delete;

    ux::core::IoResult read(std::span<std::uint8_t> dst) override {
        if (h_ == INVALID_HANDLE_VALUE || h_ == nullptr) return {0, ux::core::IoErr::Eof};
        DWORD got = 0;
        if (!ReadFile(h_, dst.data(), static_cast<DWORD>(dst.size()), &got, nullptr)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) return {0, ux::core::IoErr::Eof};
            return {0, ux::core::IoErr::IoFailure};
        }
        if (got == 0) return {0, ux::core::IoErr::Eof};
        return {got, ux::core::IoErr::Ok};
    }

    void close() override {
        if (own_ && h_ != INVALID_HANDLE_VALUE && h_ != nullptr) {
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
        }
    }
private:
    HANDLE h_;
    bool own_;
};

class WinHandleWriter final : public ux::core::IWriter {
public:
    explicit WinHandleWriter(HANDLE h, bool own = false) noexcept : h_(h), own_(own) {}
    ~WinHandleWriter() override { close(); }
    WinHandleWriter(const WinHandleWriter&) = delete;
    WinHandleWriter& operator=(const WinHandleWriter&) = delete;

    ux::core::IoResult write(std::span<const std::uint8_t> src) override {
        if (h_ == INVALID_HANDLE_VALUE || h_ == nullptr || src.empty()) return {0, ux::core::IoErr::Ok};
        DWORD sent = 0;
        if (!WriteFile(h_, src.data(), static_cast<DWORD>(src.size()), &sent, nullptr)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_NO_DATA) return {sent, ux::core::IoErr::BrokenPipe};
            return {sent, ux::core::IoErr::IoFailure};
        }
        return {sent, ux::core::IoErr::Ok};
    }

    void close() override {
        if (own_ && h_ != INVALID_HANDLE_VALUE && h_ != nullptr) {
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
        }
    }

    bool is_tty() const noexcept override {
        DWORD mode = 0;
        return h_ != INVALID_HANDLE_VALUE && h_ != nullptr && GetConsoleMode(h_, &mode) != 0;
    }
private:
    HANDLE h_;
    bool own_;
};

inline std::wstring quote_win_arg(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring_view::npos) {
        return std::wstring(arg);
    }
    std::wstring out;
    out.push_back(L'"');
    std::size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(ch);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

inline std::vector<std::wstring> expand_globs_ntfs(const std::wstring& cwd, const ux::core::SimpleCommand& cmd) {
    std::vector<std::wstring> out;
    for (std::size_t i = 0; i < cmd.argv.size(); ++i) {
        const auto& w = cmd.argv[i];
        auto wide = ux::core::utf8_to_wide(w.text).value_or(L"");
        if (i == 0 || !w.has_unquoted_glob) {
            out.push_back(std::move(wide));
            continue;
        }
        std::wstring resolved = ux::builtins::resolve_path(cwd, wide);
        auto sep = resolved.find_last_of(L"\\/");
        std::wstring dir = (sep == std::wstring::npos) ? L"" : resolved.substr(0, sep + 1);
        WIN32_FIND_DATAW fd{};
        HANDLE fh = FindFirstFileExW(resolved.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (fh == INVALID_HANDLE_VALUE) {
            out.push_back(std::move(wide));
            continue;
        }
        std::vector<std::wstring> matches;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            matches.push_back(dir + fd.cFileName);
        } while (FindNextFileW(fh, &fd));
        FindClose(fh);
        if (matches.empty()) {
            out.push_back(std::move(wide));
        } else {
            std::sort(matches.begin(), matches.end());
            for (auto& m : matches) out.push_back(std::move(m));
        }
    }
    return out;
}

enum class ForceMode {
    Auto,
    ForceWindows,
    ForceLinux,
};

struct PipelineEnv {
    std::string cwd;
    ux::core::PathKind cwd_kind = ux::core::PathKind::Ntfs;
    std::unordered_map<std::string, std::string> env;
    std::unordered_map<std::string, std::string> exported_delta;
    std::string default_distro = "kali-linux";
    bool pipefail = false;
    bool use_wsl_agent = true;
    ForceMode force_mode = ForceMode::Auto;
};

// Launches a Windows executable directly via Win32 CreateProcessW (zero WSL2 hop, zero cmd/powershell spawn).
inline int run_win_exe_stage(
    const ux::core::SimpleCommand& cmd,
    const PipelineEnv& penv,
    ux::core::IReader* in_stream,
    ux::core::IWriter* out_stream,
    ux::core::IWriter* err_stream,
    std::atomic<bool>* cancelled) {
    if (cmd.argv.empty()) return 0;
    const bool no_pathconv = [&]() {
        auto it = penv.env.find("UX_NO_PATHCONV");
        return it != penv.env.end() && it->second == "1";
    }();

    std::string exe_arg = no_pathconv ? cmd.argv[0].text
                                      : ux::core::translate_arg_for_win(cmd.argv[0].text, cmd.argv[0].single_quoted, false);
    std::wstring exe_w = ux::core::utf8_to_wide(exe_arg).value_or(L"");
    std::wstring resolved_exe;

    if (exe_w.find_first_of(L"\\/") != std::wstring::npos) {
        std::wstring cwd_w = (penv.cwd_kind == ux::core::PathKind::Ntfs)
            ? ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\")
            : L"C:\\";
        std::wstring cand = ux::builtins::resolve_path(cwd_w, exe_w);
        if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
            resolved_exe = cand;
        }
    } else {
        wchar_t found_buf[MAX_PATH] = {};
        DWORD n = SearchPathW(nullptr, exe_w.c_str(), nullptr, MAX_PATH, found_buf, nullptr);
        if (n == 0 || n >= MAX_PATH) {
            n = SearchPathW(nullptr, exe_w.c_str(), L".exe", MAX_PATH, found_buf, nullptr);
        }
        if (n == 0 || n >= MAX_PATH) {
            n = SearchPathW(nullptr, exe_w.c_str(), L".com", MAX_PATH, found_buf, nullptr);
        }
        if (n > 0 && n < MAX_PATH) {
            resolved_exe.assign(found_buf, n);
        }
    }

    if (resolved_exe.empty()) {
        if (err_stream) err_stream->write_str("ux: " + cmd.argv[0].text + ": command not found on Windows PATH\n");
        return 127;
    }

    std::wstring cmdline = quote_win_arg(resolved_exe);
    for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
        cmdline.push_back(L' ');
        std::string a = ux::core::translate_arg_for_win(cmd.argv[i].text, cmd.argv[i].single_quoted, no_pathconv);
        cmdline += quote_win_arg(ux::core::utf8_to_wide(a).value_or(L""));
    }

    std::wstring cwd_w = (penv.cwd_kind == ux::core::PathKind::Ntfs)
        ? ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\")
        : L"C:\\";

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE in_r = nullptr, in_w = nullptr;
    HANDLE out_r = nullptr, out_w = nullptr;
    HANDLE err_r = nullptr, err_w = nullptr;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) ||
        !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        if (in_r) CloseHandle(in_r);
        if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r);
        if (err_w) CloseHandle(err_w);
        return 1;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(resolved_exe.c_str(), cmdline.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, cwd_w.c_str(), &si, &pi)) {
        DWORD err = GetLastError();
        CloseHandle(in_r); CloseHandle(in_w);
        CloseHandle(out_r); CloseHandle(out_w);
        CloseHandle(err_r); CloseHandle(err_w);
        if (err_stream) err_stream->write_str("ux: failed to launch '" + cmd.argv[0].text + "'\n");
        return ux::core::map_exec_error(err);
    }
    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);

    struct WinInState {
        std::atomic<bool> done{false};
        std::atomic<bool> exited{false};
        std::atomic<HANDLE> h{nullptr};
    };
    auto in_sh = std::make_shared<WinInState>();
    std::jthread in_pump([in_sh, in_stream, cancelled, in_w]() {
        HANDLE self = OpenThread(THREAD_TERMINATE | SYNCHRONIZE, FALSE, GetCurrentThreadId());
        in_sh->h.store(self, std::memory_order_release);
        WinHandleWriter child_in(in_w, true);
        if (in_stream) {
            std::uint8_t buf[65536];
            while (!in_sh->done.load(std::memory_order_relaxed) &&
                   (!cancelled || !cancelled->load(std::memory_order_relaxed))) {
                auto r = in_stream->read(buf);
                if (r.bytes > 0) {
                    if (in_sh->done.load(std::memory_order_relaxed)) break;
                    auto wr = child_in.write(std::span<const std::uint8_t>(buf, r.bytes));
                    if (wr.err != ux::core::IoErr::Ok) break;
                }
                if (r.err != ux::core::IoErr::Ok) break;
            }
        }
        child_in.close();
        in_sh->h.store(nullptr, std::memory_order_release);
        if (self) CloseHandle(self);
        in_sh->exited.store(true, std::memory_order_release);
    });
    std::jthread out_pump([&, out_r]() {
        WinHandleReader child_out(out_r, true);
        std::uint8_t buf[65536];
        while (true) {
            auto r = child_out.read(buf);
            if (r.bytes > 0 && out_stream) {
                auto wr = out_stream->write(std::span<const std::uint8_t>(buf, r.bytes));
                if (wr.err == ux::core::IoErr::BrokenPipe) break;
            }
            if (r.err != ux::core::IoErr::Ok) break;
        }
    });
    std::jthread err_pump([&, err_r]() {
        WinHandleReader child_err(err_r, true);
        std::uint8_t buf[65536];
        while (true) {
            auto r = child_err.read(buf);
            if (r.bytes > 0 && err_stream) err_stream->write(std::span<const std::uint8_t>(buf, r.bytes));
            if (r.err != ux::core::IoErr::Ok) break;
        }
    });

    WaitForSingleObject(pi.hProcess, INFINITE);
    in_sh->done.store(true, std::memory_order_release);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    out_pump.join();
    err_pump.join();
    if (in_stream) in_stream->close();
    for (int attempt = 0; attempt < 50 && !in_sh->exited.load(std::memory_order_acquire); ++attempt) {
        if (HANDLE ih = in_sh->h.load(std::memory_order_acquire)) {
            CancelSynchronousIo(ih);
        }
        Sleep(5);
    }
    if (in_sh->exited.load(std::memory_order_acquire) && in_pump.joinable()) {
        in_pump.join();
    } else if (in_pump.joinable()) {
        in_pump.detach();
    }
    return static_cast<int>(exit_code);
}

// Opt-in fast path #5 (UX_PYTHON_NATIVE=1): run native Windows python.exe for NTFS python3 calls.
// Default remains warm WSL2 python3 (faster once cached, exact LF line endings, Linux packages).
inline std::optional<int> try_run_native_python(
    const ux::core::SimpleCommand& cmd,
    const PipelineEnv& penv,
    ux::core::IReader* in_stream,
    ux::core::IWriter* out_stream,
    ux::core::IWriter* err_stream,
    std::atomic<bool>* cancelled) {
    if (cmd.argv.empty() || cmd.argv[0].text != "python3") return std::nullopt;
    if (penv.cwd_kind != ux::core::PathKind::Ntfs) return std::nullopt;
    auto it = penv.env.find("UX_PYTHON_NATIVE");
    const bool env_optin = (it != penv.env.end() && it->second == "1");
    wchar_t pn[8] = {};
    const bool proc_optin = (GetEnvironmentVariableW(L"UX_PYTHON_NATIVE", pn, 8) > 0 && std::wstring_view(pn) == L"1");
    if (!env_optin && !proc_optin) return std::nullopt;

    for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
        const auto& a = cmd.argv[i].text;
        if (!a.empty() && a[0] == '/' &&
            ux::core::classify_path(a, penv.cwd_kind) == ux::core::PathKind::WslExt4) {
            return std::nullopt;
        }
    }

    wchar_t py_path[MAX_PATH] = {};
    DWORD found = SearchPathW(nullptr, L"python.exe", nullptr, MAX_PATH, py_path, nullptr);
    if (found == 0 || found >= MAX_PATH) return std::nullopt;
    // Skip Microsoft Store execution alias stub in WindowsApps.
    std::wstring_view py_sv(py_path, found);
    if (py_sv.find(L"\\WindowsApps\\") != std::wstring_view::npos) return std::nullopt;

    std::wstring cmdline = quote_win_arg(py_sv);
    for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
        cmdline.push_back(L' ');
        std::string a = cmd.argv[i].text;
        if (auto win = ux::core::wsl_to_win_path(a)) a = *win;
        cmdline += quote_win_arg(ux::core::utf8_to_wide(a).value_or(L""));
    }

    std::wstring cwd_w = ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\");
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE in_r = nullptr, in_w = nullptr;
    HANDLE out_r = nullptr, out_w = nullptr;
    HANDLE err_r = nullptr, err_w = nullptr;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) ||
        !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        if (in_r) CloseHandle(in_r);
        if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r);
        if (err_w) CloseHandle(err_w);
        return std::nullopt;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, cwd_w.c_str(), &si, &pi)) {
        CloseHandle(in_r); CloseHandle(in_w);
        CloseHandle(out_r); CloseHandle(out_w);
        CloseHandle(err_r); CloseHandle(err_w);
        return std::nullopt;
    }
    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);

    struct PyInState {
        std::atomic<bool> done{false};
        std::atomic<HANDLE> h{nullptr};
    };
    auto py_sh = std::make_shared<PyInState>();
    std::jthread in_pump([py_sh, in_stream, cancelled, in_w]() {
        HANDLE self = OpenThread(THREAD_TERMINATE | SYNCHRONIZE, FALSE, GetCurrentThreadId());
        py_sh->h.store(self, std::memory_order_release);
        WinHandleWriter child_in(in_w, true);
        if (in_stream) {
            std::uint8_t buf[65536];
            while (!py_sh->done.load(std::memory_order_relaxed) &&
                   (!cancelled || !cancelled->load(std::memory_order_relaxed))) {
                auto r = in_stream->read(buf);
                if (r.bytes > 0) {
                    if (py_sh->done.load(std::memory_order_relaxed)) break;
                    auto wr = child_in.write(std::span<const std::uint8_t>(buf, r.bytes));
                    if (wr.err != ux::core::IoErr::Ok) break;
                }
                if (r.err != ux::core::IoErr::Ok) break;
            }
        }
        child_in.close();
        py_sh->h.store(nullptr, std::memory_order_release);
        if (self) CloseHandle(self);
    });
    std::jthread out_pump([&, out_r]() {
        WinHandleReader child_out(out_r, true);
        std::uint8_t buf[65536];
        while (true) {
            auto r = child_out.read(buf);
            if (r.bytes > 0 && out_stream) {
                auto wr = out_stream->write(std::span<const std::uint8_t>(buf, r.bytes));
                if (wr.err == ux::core::IoErr::BrokenPipe) break;
            }
            if (r.err != ux::core::IoErr::Ok) break;
        }
    });
    std::jthread err_pump([&, err_r]() {
        WinHandleReader child_err(err_r, true);
        std::uint8_t buf[65536];
        while (true) {
            auto r = child_err.read(buf);
            if (r.bytes > 0 && err_stream) err_stream->write(std::span<const std::uint8_t>(buf, r.bytes));
            if (r.err != ux::core::IoErr::Ok) break;
        }
    });

    WaitForSingleObject(pi.hProcess, INFINITE);
    py_sh->done.store(true, std::memory_order_relaxed);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    out_pump.join();
    err_pump.join();
    if (in_stream) in_stream->close();
    if (HANDLE ih = py_sh->h.load(std::memory_order_acquire)) CancelSynchronousIo(ih);
    if (in_pump.joinable()) in_pump.join();
    return static_cast<int>(exit_code);
}

// Fast path: execute `xargs [-0] <tier1-cmd> [args...]` natively on NTFS so `find -print0 | xargs -0 wc -l`
// never crosses the Hyper-V 9P bridge (10x+ faster than WSL2 xargs).
inline std::optional<int> try_run_native_xargs(
    const ux::core::SimpleCommand& cmd,
    const PipelineEnv& penv,
    ux::core::IReader* in_stream,
    ux::core::IWriter* out_stream,
    ux::core::IWriter* err_stream,
    std::atomic<bool>* cancelled) {
    if (cmd.argv.empty() || cmd.argv[0].text != "xargs") return std::nullopt;
    if (penv.cwd_kind != ux::core::PathKind::Ntfs) return std::nullopt;
    if (!in_stream) return std::nullopt;

    bool nul_delim = false;
    std::size_t idx = 1;
    while (idx < cmd.argv.size()) {
        const auto& a = cmd.argv[idx].text;
        if (a == "-0" || a == "--null") { nul_delim = true; ++idx; }
        else if (a.starts_with("-")) return std::nullopt; // unsupported xargs flag -> Tier 3
        else break;
    }
    if (idx >= cmd.argv.size()) return std::nullopt;
    const std::string target_cmd = cmd.argv[idx].text;
    if (ux::builtins::find_builtin(target_cmd) == nullptr) return std::nullopt;
    // Only batch safe file-list builtins whose args can be appended in one invocation.
    if (target_cmd != "wc" && target_cmd != "cat" && target_cmd != "head" &&
        target_cmd != "tail" && target_cmd != "rm" &&
        target_cmd != "sha256sum" && target_cmd != "grep" && target_cmd != "ls") {
        return std::nullopt;
    }

    // Read all tokens from stdin.
    std::string raw;
    std::uint8_t buf[65536];
    while (!cancelled || !cancelled->load(std::memory_order_relaxed)) {
        auto r = in_stream->read(buf);
        if (r.bytes > 0) raw.append(reinterpret_cast<const char*>(buf), r.bytes);
        if (r.err == ux::core::IoErr::Eof) break;
        if (r.err != ux::core::IoErr::Ok) return std::nullopt;
    }

    std::vector<std::wstring> wargs;
    for (std::size_t i = idx; i < cmd.argv.size(); ++i) {
        wargs.push_back(ux::core::utf8_to_wide(cmd.argv[i].text).value_or(L""));
    }
    if (nul_delim) {
        std::size_t p = 0;
        while (p < raw.size()) {
            auto z = raw.find('\0', p);
            std::size_t end = (z == std::string::npos) ? raw.size() : z;
            if (end > p) {
                wargs.push_back(ux::core::utf8_to_wide(std::string_view(raw.data() + p, end - p)).value_or(L""));
            }
            if (z == std::string::npos) break;
            p = z + 1;
        }
    } else {
        std::size_t p = 0;
        while (p < raw.size()) {
            while (p < raw.size() && (raw[p] == ' ' || raw[p] == '\t' || raw[p] == '\n' || raw[p] == '\r')) ++p;
            if (p >= raw.size()) break;
            std::size_t end = p;
            while (end < raw.size() && raw[end] != ' ' && raw[end] != '\t' && raw[end] != '\n' && raw[end] != '\r') ++end;
            wargs.push_back(ux::core::utf8_to_wide(std::string_view(raw.data() + p, end - p)).value_or(L""));
            p = end;
        }
    }

    ux::core::IoCtx ctx;
    ctx.in = nullptr;
    ctx.out = out_stream;
    ctx.err = err_stream;
    ctx.cwd = ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\");
    ctx.env = penv.env;
    ctx.cancelled = cancelled;
    ctx.color_enabled = out_stream && out_stream->is_tty();
    return ux::builtins::run_builtin(target_cmd, wargs, ctx);
}

inline bool is_native_xargs_stage(const ux::core::SimpleCommand& cmd, const PipelineEnv& penv) {
    if (cmd.argv.empty() || cmd.argv[0].text != "xargs") return false;
    if (penv.cwd_kind != ux::core::PathKind::Ntfs) return false;
    std::size_t idx = 1;
    while (idx < cmd.argv.size()) {
        const auto& a = cmd.argv[idx].text;
        if (a == "-0" || a == "--null") ++idx;
        else if (a.starts_with("-")) return false;
        else break;
    }
    if (idx >= cmd.argv.size()) return false;
    const std::string& t = cmd.argv[idx].text;
    return t == "wc" || t == "cat" || t == "head" || t == "tail" ||
           t == "rm" || t == "sha256sum" || t == "grep" || t == "ls";
}

// Runs a Tier 3 command: prefers persistent warm ux-agent, falls back to wsl.exe --exec.
inline int run_wsl_stage(
    const ux::core::SimpleCommand& cmd,
    const PipelineEnv& penv,
    std::string_view distro,
    ux::core::IReader* in_stream,
    ux::core::IWriter* out_stream,
    ux::core::IWriter* err_stream,
    std::atomic<bool>* cancelled) {
    if (auto x_rc = try_run_native_xargs(cmd, penv, in_stream, out_stream, err_stream, cancelled)) {
        return *x_rc;
    }
    if (auto py_rc = try_run_native_python(cmd, penv, in_stream, out_stream, err_stream, cancelled)) {
        return *py_rc;
    }
    const bool no_pathconv = [&]() {
        auto it = penv.env.find("UX_NO_PATHCONV");
        return it != penv.env.end() && it->second == "1";
    }();

    const std::string target_distro = distro.empty() ? penv.default_distro : std::string(distro);
    std::string wsl_cwd = penv.cwd;
    if (!penv.cwd.empty()) {
        if (penv.cwd_kind == ux::core::PathKind::Ntfs) {
            if (auto conv = ux::core::win_to_wsl_path(penv.cwd)) wsl_cwd = *conv;
        } else if (auto unc = ux::core::parse_wsl_unc(penv.cwd)) {
            wsl_cwd = unc->linux_path;
        }
    }

    std::vector<std::string> argv_translated;
    argv_translated.reserve(cmd.argv.size());
    const bool is_ps = (!cmd.argv.empty() && cmd.argv[0].text == "ps");
    bool stripped_ps_wsl = false;
    for (std::size_t i = 0; i < cmd.argv.size(); ++i) {
        const auto& w = cmd.argv[i];
        if (is_ps && i > 0 && w.text == "--wsl") {
            stripped_ps_wsl = true;
            continue;
        }
        argv_translated.push_back(i == 0 ? w.text
                                         : ux::core::translate_arg_for_wsl(w.text, w.single_quoted, no_pathconv));
    }
    if (stripped_ps_wsl && argv_translated.size() == 1) {
        argv_translated.push_back("aux");
    }

    // Fast path: persistent warm ux-agent for default distro (single TCP round-trip, no pre-Ping).
    if (penv.use_wsl_agent && target_distro == penv.default_distro) {
        auto try_agent = [&](const AgentState& agent) -> std::optional<int> {
            ux::core::rpc::ExecRequest req;
            DWORD in_mode = 0, out_mode = 0;
            const bool both_tty = (in_stream && out_stream && out_stream->is_tty() &&
                                   GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &in_mode) != 0 &&
                                   GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &out_mode) != 0);
            ConsoleModeGuard vt_guard;
            if (both_tty && vt_guard.enable_raw_vt()) {
                req.is_tty = true;
                auto [cols, rows] = query_console_viewport();
                req.cols = cols;
                req.rows = rows;
            } else {
                req.is_tty = false;
            }
            req.cwd = wsl_cwd;
            req.argv = argv_translated;
            for (const auto& [k, v] : penv.exported_delta) {
                req.env_delta.emplace_back(k, v);
            }
            return exec_via_wsl_agent(agent, req, in_stream, out_stream, err_stream, cancelled);
        };

        if (auto cached = ensure_wsl_agent_fast(target_distro)) {
            if (auto rc = try_agent(*cached)) return *rc;
            // Stale daemon: serialized check/respawn once and retry.
            if (auto fresh = ensure_wsl_agent(target_distro)) {
                if (auto rc = try_agent(*fresh)) return *rc;
            }
        }
    }

    // Fallback: direct wsl.exe --exec (used for non-default distros or if agent unavailable)
    std::wstring cmdline = L"wsl.exe -d ";
    cmdline += quote_win_arg(ux::core::utf8_to_wide(target_distro).value_or(L"kali-linux"));
    if (!wsl_cwd.empty()) {
        cmdline += L" --cd ";
        cmdline += quote_win_arg(ux::core::utf8_to_wide(wsl_cwd).value_or(L"/"));
    }
    cmdline += L" --exec";
    if (!penv.exported_delta.empty()) {
        cmdline += L" env";
        for (const auto& [k, v] : penv.exported_delta) {
            cmdline.push_back(L' ');
            cmdline += quote_win_arg(ux::core::utf8_to_wide(k + "=" + v).value_or(L""));
        }
    }
    for (const auto& a : argv_translated) {
        cmdline.push_back(L' ');
        cmdline += quote_win_arg(ux::core::utf8_to_wide(a).value_or(L""));
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE in_r = nullptr, in_w = nullptr;
    HANDLE out_r = nullptr, out_w = nullptr;
    HANDLE err_r = nullptr, err_w = nullptr;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) ||
        !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        if (in_r) CloseHandle(in_r);
        if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r);
        if (err_w) CloseHandle(err_w);
        return 1;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        DWORD err = GetLastError();
        CloseHandle(in_r);
        CloseHandle(in_w);
        CloseHandle(out_r);
        CloseHandle(out_w);
        CloseHandle(err_r);
        CloseHandle(err_w);
        return ux::core::map_exec_error(err);
    }

    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);

    std::jthread in_pump([&, in_w]() {
        WinHandleWriter child_in(in_w, true);
        if (in_stream) {
            std::uint8_t buf[65536];
            while (!cancelled || !cancelled->load(std::memory_order_relaxed)) {
                auto r = in_stream->read(buf);
                if (r.bytes > 0) {
                    auto wr = child_in.write(std::span<const std::uint8_t>(buf, r.bytes));
                    if (wr.err != ux::core::IoErr::Ok) break;
                }
                if (r.err != ux::core::IoErr::Ok) break;
            }
        }
        child_in.close();
    });

    std::jthread out_pump([&, out_r]() {
        WinHandleReader child_out(out_r, true);
        std::uint8_t buf[65536];
        while (true) {
            auto r = child_out.read(buf);
            if (r.bytes > 0 && out_stream) {
                auto wr = out_stream->write(std::span<const std::uint8_t>(buf, r.bytes));
                if (wr.err == ux::core::IoErr::BrokenPipe) break;
            }
            if (r.err != ux::core::IoErr::Ok) break;
        }
    });

    std::jthread err_pump([&, err_r]() {
        WinHandleReader child_err(err_r, true);
        std::uint8_t buf[65536];
        while (true) {
            auto r = child_err.read(buf);
            if (r.bytes > 0 && err_stream) {
                err_stream->write(std::span<const std::uint8_t>(buf, r.bytes));
            }
            if (r.err != ux::core::IoErr::Ok) break;
        }
    });

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    out_pump.join();
    err_pump.join();
    if (in_pump.joinable()) in_pump.join();
    return static_cast<int>(exit_code);
}

inline bool redirects_are_ntfs_safe(const std::vector<ux::core::SimpleCommand>& stages,
                                    const PipelineEnv& penv) {
    for (const auto& st : stages) {
        for (const auto& r : st.redirects) {
            if (r.target.text == "/dev/null" || r.target.text == "NUL" || r.target.text == "nul") {
                continue;
            }
            if (ux::core::classify_path(r.target.text, penv.cwd_kind) != ux::core::PathKind::Ntfs) {
                return false;
            }
        }
    }
    return true;
}

inline std::unique_ptr<WinHandleReader> open_redirect_in(const ux::core::Redirect& r,
                                                         const PipelineEnv& penv,
                                                         ux::core::IWriter* err_stream) {
    std::wstring path;
    if (r.target.text == "/dev/null" || r.target.text == "NUL" || r.target.text == "nul") {
        path = L"NUL";
    } else {
        std::wstring cwd_w = ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\");
        path = ux::builtins::resolve_path(cwd_w, ux::core::utf8_to_wide(r.target.text).value_or(L""));
    }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err_stream) err_stream->write_str("ux: cannot open '" + r.target.text + "' for reading\n");
        return nullptr;
    }
    return std::make_unique<WinHandleReader>(h, true);
}

inline std::unique_ptr<WinHandleWriter> open_redirect_out(const ux::core::Redirect& r,
                                                          const PipelineEnv& penv,
                                                          ux::core::IWriter* err_stream) {
    std::wstring path;
    const bool is_null = (r.target.text == "/dev/null" || r.target.text == "NUL" || r.target.text == "nul");
    if (is_null) {
        path = L"NUL";
    } else {
        std::wstring cwd_w = ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\");
        path = ux::builtins::resolve_path(cwd_w, ux::core::utf8_to_wide(r.target.text).value_or(L""));
    }
    const bool append = (r.kind == ux::core::OpKind::RedirApp);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr,
                           (is_null || append) ? OPEN_ALWAYS : CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err_stream) err_stream->write_str("ux: cannot open '" + r.target.text + "' for writing\n");
        return nullptr;
    }
    if (append && !is_null) {
        LARGE_INTEGER zero{};
        SetFilePointerEx(h, zero, nullptr, FILE_END);
    }
    return std::make_unique<WinHandleWriter>(h, true);
}

inline int run_pipeline(
    const std::vector<ux::core::SimpleCommand>& stages,
    const PipelineEnv& penv,
    ux::core::IReader* root_in,
    ux::core::IWriter* root_out,
    ux::core::IWriter* root_err,
    std::atomic<bool>* cancelled) {
    if (stages.empty()) return 0;

    const std::size_t n = stages.size();
    std::vector<std::unique_ptr<ux::core::RingBufferPipe>> pipes;
    pipes.reserve(n > 1 ? n - 1 : 0);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        pipes.push_back(std::make_unique<ux::core::RingBufferPipe>(64 * 1024));
    }

    std::vector<int> codes(n, 0);
    {
        std::vector<std::jthread> threads;
        threads.reserve(n);

        for (std::size_t i = 0; i < n; ++i) {
            ux::core::IReader* s_in = (i == 0) ? root_in : &pipes[i - 1]->reader();
            ux::core::IWriter* s_out = (i + 1 == n) ? root_out : &pipes[i]->writer();

            auto run_stage = [&, i, s_in, s_out]() {
                const auto& cmd = stages[i];
                std::unique_ptr<WinHandleReader> redir_in;
                std::unique_ptr<WinHandleWriter> redir_out;
                ux::core::IReader* eff_in = s_in;
                ux::core::IWriter* eff_out = s_out;
                bool redir_ok = true;

                for (const auto& r : cmd.redirects) {
                    if (r.kind == ux::core::OpKind::RedirIn) {
                        redir_in = open_redirect_in(r, penv, root_err);
                        if (!redir_in) { redir_ok = false; break; }
                        eff_in = redir_in.get();
                    } else if (r.kind == ux::core::OpKind::RedirOut || r.kind == ux::core::OpKind::RedirApp) {
                        redir_out = open_redirect_out(r, penv, root_err);
                        if (!redir_out) { redir_ok = false; break; }
                        eff_out = redir_out.get();
                    }
                }

                int rc = 1;
                if (redir_ok) {
                    if (penv.force_mode == ForceMode::ForceLinux) {
                        rc = run_wsl_stage(cmd, penv, penv.default_distro, eff_in, eff_out, root_err, cancelled);
                    } else if (penv.force_mode == ForceMode::ForceWindows) {
                        rc = run_win_exe_stage(cmd, penv, eff_in, eff_out, root_err, cancelled);
                    } else {
                        auto dec = ux::core::route_command(cmd, penv.cwd, penv.cwd_kind, penv.default_distro);
                        if (dec.tier == ux::core::Tier::Tier1Builtin) {
                        ux::core::IoCtx ctx;
                        ctx.in = eff_in;
                        ctx.out = eff_out;
                        ctx.err = root_err;
                        ctx.cwd = ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\");
                        ctx.env = penv.env;
                        if ((cmd.argv[0].text == "find" || cmd.argv[0].text == "sha256sum") && i + 1 < n) {
                            auto next_dec = ux::core::route_command(stages[i + 1], penv.cwd, penv.cwd_kind, penv.default_distro);
                            if (next_dec.tier == ux::core::Tier::Tier3Wsl && !is_native_xargs_stage(stages[i + 1], penv)) {
                                ctx.env["UX_EMIT_WSL_PATHS"] = "1";
                                if (cmd.argv[0].text == "find") ctx.env["UX_FIND_WSL_PATHS"] = "1";
                            }
                        }
                        ctx.cancelled = cancelled;
                        ctx.color_enabled = eff_out && eff_out->is_tty();
                        auto wargs = expand_globs_ntfs(ctx.cwd, cmd);
                        rc = ux::builtins::run_builtin(cmd.argv[0].text, wargs, ctx);
                        // For `which`, fall back per-argument to warm Tier 3 WSL2 when not found on Windows.
                        if (cmd.argv[0].text == "which" && rc != 0 && cmd.argv.size() >= 2) {
                            std::vector<std::string> missing;
                            bool show_all = false;
                            for (std::size_t k = 1; k < cmd.argv.size(); ++k) {
                                const auto& nm = cmd.argv[k].text;
                                if (nm == "-a") { show_all = true; continue; }
                                ux::core::MemoryWriter probe_out;
                                ux::core::IoCtx pctx = ctx;
                                pctx.out = &probe_out;
                                pctx.err = nullptr;
                                std::vector<std::wstring> pargs = {L"which"};
                                if (show_all) pargs.push_back(L"-a");
                                pargs.push_back(ux::core::utf8_to_wide(nm).value_or(L""));
                                if (ux::builtins::run_builtin("which", pargs, pctx) != 0) {
                                    missing.push_back(nm);
                                }
                            }
                            if (!missing.empty()) {
                                ux::core::SimpleCommand wcmd;
                                wcmd.argv.push_back(ux::core::Word{"which", false, false, false});
                                if (show_all) wcmd.argv.push_back(ux::core::Word{"-a", false, false, false});
                                for (const auto& m : missing) {
                                    wcmd.argv.push_back(ux::core::Word{m, true, false, false});
                                }
                                rc = run_wsl_stage(wcmd, penv, penv.default_distro, nullptr, eff_out, root_err, cancelled);
                            }
                        }
                    } else if (dec.tier == ux::core::Tier::Tier2Win32) {
                        ux::core::IoCtx ctx;
                        ctx.in = eff_in;
                        ctx.out = eff_out;
                        ctx.err = root_err;
                        ctx.cwd = ux::core::utf8_to_wide(penv.cwd).value_or(L"C:\\");
                        ctx.env = penv.env;
                        ctx.cancelled = cancelled;
                        ctx.color_enabled = eff_out && eff_out->is_tty();
                        auto wargs = expand_globs_ntfs(ctx.cwd, cmd);
                        rc = ux::win32::run_translator(cmd.argv[0].text, wargs, ctx);
                    } else if (dec.tier == ux::core::Tier::Tier2WinExe) {
                        rc = run_win_exe_stage(cmd, penv, eff_in, eff_out, root_err, cancelled);
                    } else {
                        rc = run_wsl_stage(cmd, penv, dec.target_distro, eff_in, eff_out, root_err, cancelled);
                    }
                    }
                }
                if (redir_out) redir_out->close();
                if (redir_in) redir_in->close();
                codes[i] = rc;
                if (i + 1 < n) pipes[i]->close_write();
                if (i > 0) pipes[i - 1]->close_read();
            };

            if (n == 1) {
                run_stage();
            } else {
                threads.emplace_back(run_stage);
            }
        }
    }

    if (penv.pipefail) {
        for (int c : codes) {
            if (c != 0) return c;
        }
        return 0;
    }
    return codes.back();
}

} // namespace ux::cli
