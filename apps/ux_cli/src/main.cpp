#include "pipeline.hpp"
#include "repl_line.hpp"
#include "vt_proxy.hpp"

#include "ux/builtins/registry.hpp"
#include "ux/core/exit.hpp"
#include "ux/core/lexer.hpp"
#include "ux/core/path.hpp"
#include "ux/core/router.hpp"
#include "ux/core/utf.hpp"
#include "ux/core/version.hpp"
#include "ux/win32/registry.hpp"

#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

constexpr std::string_view kDefaultDistro = "kali-linux";
std::atomic<bool> g_cancelled{false};

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT) {
        g_cancelled.store(true, std::memory_order_relaxed);
        return TRUE;
    }
    return FALSE;
}

struct ShellState {
    ux::cli::PipelineEnv penv;
    std::unordered_map<std::string, std::string> aliases;
    std::string prev_cwd;
    ux::core::PathKind prev_cwd_kind = ux::core::PathKind::Ntfs;
    bool has_prev_cwd = false;
    bool should_exit = false;
    bool is_repl = false;
    int last_exit = 0;
};

struct ConsoleCpGuard {
    UINT orig_out = GetConsoleOutputCP();
    UINT orig_in = GetConsoleCP();
    ConsoleCpGuard() {
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCP(CP_UTF8);
    }
    ~ConsoleCpGuard() {
        if (orig_out) SetConsoleOutputCP(orig_out);
        if (orig_in) SetConsoleCP(orig_in);
    }
};

std::string query_current_dir_utf8() {
    DWORD needed = GetCurrentDirectoryW(0, nullptr);
    if (needed == 0) return "C:\\";
    std::wstring buf(needed, L'\0');
    DWORD len = GetCurrentDirectoryW(needed, buf.data());
    if (len == 0) return "C:\\";
    buf.resize(len);
    return ux::core::wide_to_utf8(buf).value_or("C:\\");
}

void print_wt_profile() {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::string exe = (len > 0 && len < MAX_PATH)
        ? ux::core::wide_to_utf8(std::wstring(buf, len) + L"\\ux\\bin\\ux.exe").value_or("ux.exe")
        : "ux.exe";
    std::string escaped;
    for (char c : exe) {
        if (c == '\\') escaped += "\\\\";
        else escaped.push_back(c);
    }
    std::cout << "{\n"
              << "  \"name\": \"ux (Hybrid NTFS + Kali WSL2)\",\n"
              << "  \"commandline\": \"" << escaped << "\",\n"
              << "  \"startingDirectory\": \"%USERPROFILE%\"\n"
              << "}\n";
}

int run_wsl_bash_c(std::string_view raw_line, const ux::cli::PipelineEnv& penv, bool allow_stdin = true) {
    ux::core::SimpleCommand cmd;
    cmd.argv.push_back(ux::core::Word{"bash", false, false, false});
    cmd.argv.push_back(ux::core::Word{"-c", false, false, false});
    std::string script = penv.pipefail
        ? ("set -o pipefail; " + std::string(raw_line))
        : std::string(raw_line);
    cmd.argv.push_back(ux::core::Word{std::move(script), true, false, false});
    ux::cli::WinHandleReader root_in(GetStdHandle(STD_INPUT_HANDLE), false);
    ux::cli::WinHandleWriter root_out(GetStdHandle(STD_OUTPUT_HANDLE), false);
    ux::cli::WinHandleWriter root_err(GetStdHandle(STD_ERROR_HANDLE), false);
    return ux::cli::run_wsl_stage(cmd, penv, kDefaultDistro, allow_stdin ? &root_in : nullptr, &root_out, &root_err, &g_cancelled);
}

int handle_shell_builtin(const ux::core::SimpleCommand& cmd, ShellState& state, bool& handled) {
    handled = false;
    if (cmd.argv.empty()) return 0;
    const auto& name = cmd.argv[0].text;

    if (name == "cd") {
        handled = true;
        auto win_home_utf8 = []() -> std::string {
            wchar_t home[MAX_PATH] = {};
            DWORD hlen = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
            return (hlen > 0 && hlen < MAX_PATH)
                ? ux::core::wide_to_utf8(std::wstring(home, hlen)).value_or("C:\\")
                : "C:\\";
        };

        std::string target;
        bool print_new = false;
        if (cmd.argv.size() < 2) {
            target = win_home_utf8();
        } else {
            target = cmd.argv[1].text;
            if (target == "-") {
                if (!state.has_prev_cwd) {
                    std::cerr << "ux: cd: OLDPWD not set\n";
                    return 1;
                }
                target = state.prev_cwd;
                print_new = true;
            } else if (target == "~") {
                target = win_home_utf8();
            } else if (target.starts_with("~/") || target.starts_with("~\\")) {
                target = win_home_utf8() + target.substr(1);
            }
        }
        auto kind = ux::core::classify_path(target, state.penv.cwd_kind);
        if (kind == ux::core::PathKind::Ntfs) {
            std::wstring cwd_w = ux::core::utf8_to_wide(state.penv.cwd).value_or(L"C:\\");
            std::wstring target_w = ux::core::utf8_to_wide(target).value_or(L"");
            std::wstring resolved = ux::builtins::resolve_path(cwd_w, target_w);
            DWORD attrs = GetFileAttributesW(resolved.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                std::cerr << "ux: cd: " << target << ": No such file or directory\n";
                return 1;
            }
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                std::cerr << "ux: cd: " << target << ": Not a directory\n";
                return 1;
            }
            std::string new_cwd;
            wchar_t full[MAX_PATH * 2] = {};
            DWORD flen = GetFullPathNameW(resolved.c_str(), MAX_PATH * 2, full, nullptr);
            if (flen > 0 && flen < MAX_PATH * 2) {
                new_cwd = ux::core::wide_to_utf8(std::wstring(full, flen)).value_or(target);
            } else {
                new_cwd = ux::core::wide_to_utf8(resolved).value_or(target);
            }
            state.prev_cwd = state.penv.cwd;
            state.prev_cwd_kind = state.penv.cwd_kind;
            state.has_prev_cwd = true;
            state.penv.cwd = std::move(new_cwd);
            state.penv.cwd_kind = ux::core::PathKind::Ntfs;
            state.penv.env["OLDPWD"] = state.prev_cwd;
            if (print_new) std::cout << state.penv.cwd << "\n";
            return 0;
        }
        // WSL / ext4 directory: verify via test -d so invalid cd never silently succeeds.
        ux::core::SimpleCommand test_cmd;
        test_cmd.argv.push_back(ux::core::Word{"test", false, false, false});
        test_cmd.argv.push_back(ux::core::Word{"-d", false, false, false});
        test_cmd.argv.push_back(ux::core::Word{target, true, false, false});
        int trc = ux::cli::run_wsl_stage(test_cmd, state.penv, kDefaultDistro, nullptr, nullptr, nullptr, &g_cancelled);
        if (trc != 0) {
            std::cerr << "ux: cd: " << target << ": No such directory\n";
            return 1;
        }
        state.prev_cwd = state.penv.cwd;
        state.prev_cwd_kind = state.penv.cwd_kind;
        state.has_prev_cwd = true;
        state.penv.cwd_kind = kind;
        state.penv.cwd = target;
        state.penv.env["OLDPWD"] = state.prev_cwd;
        if (print_new) std::cout << state.penv.cwd << "\n";
        return 0;
    }
    if (name == "export") {
        handled = true;
        for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
            const auto& arg = cmd.argv[i].text;
            const auto eq = arg.find('=');
            if (eq != std::string::npos && eq > 0) {
                std::string k = arg.substr(0, eq);
                std::string v = arg.substr(eq + 1);
                state.penv.env[k] = v;
                state.penv.exported_delta[k] = v;
            }
        }
        return 0;
    }
    if (name == "unset") {
        handled = true;
        for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
            state.penv.env.erase(cmd.argv[i].text);
            state.penv.exported_delta.erase(cmd.argv[i].text);
        }
        return 0;
    }
    if (name == "alias") {
        handled = true;
        if (cmd.argv.size() == 1) {
            for (const auto& [k, v] : state.aliases) {
                std::cout << "alias " << k << "='" << v << "'\n";
            }
            return 0;
        }
        for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
            const auto& arg = cmd.argv[i].text;
            const auto eq = arg.find('=');
            if (eq != std::string::npos && eq > 0) {
                state.aliases[arg.substr(0, eq)] = arg.substr(eq + 1);
            }
        }
        return 0;
    }
    if (name == "set") {
        handled = true;
        for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
            const auto& a = cmd.argv[i].text;
            if ((a == "-o" || a == "+o") && i + 1 < cmd.argv.size() && cmd.argv[i + 1].text == "pipefail") {
                state.penv.pipefail = (a == "-o");
                ++i;
            }
        }
        return 0;
    }
    if (name == "exit") {
        handled = true;
        state.should_exit = true;
        if (cmd.argv.size() >= 2) {
            return static_cast<int>(std::strtol(cmd.argv[1].text.c_str(), nullptr, 10));
        }
        return state.last_exit;
    }
    return 0;
}

int execute_line(std::string_view line, ShellState& state, bool allow_stdin = true) {
    if (line.empty()) return 0;
    g_cancelled.store(false, std::memory_order_relaxed);

    state.penv.env["?"] = std::to_string(state.last_exit);
    auto lex = ux::core::lex_command_line(line, state.penv.env);

    if (lex.use_bash_fallback) {
        int rc = run_wsl_bash_c(line, state.penv, allow_stdin);
        state.last_exit = rc;
        return rc;
    }
    if (lex.commands.empty()) return 0;

    // If a chain (;, &&, ||) references $? or mutates state (cd/export/unset/alias/set/exit),
    // re-split raw segments lazily so later stages see live cwd_kind, redirects, env, aliases, and pipefail.
    const bool has_chain_op = [&]() {
        for (const auto& c : lex.commands) {
            if (c.has_next && c.next_op != ux::core::OpKind::Pipe) return true;
        }
        return false;
    }();
    const bool needs_lazy_chain = [&]() {
        if (!has_chain_op) return false;
        if (line.find("$?") != std::string_view::npos) return true;
        for (const auto& c : lex.commands) {
            if (!c.argv.empty() &&
                (c.argv[0].text == "cd" || c.argv[0].text == "export" ||
                 c.argv[0].text == "unset" || c.argv[0].text == "alias" ||
                 c.argv[0].text == "set" || c.argv[0].text == "exit")) {
                return true;
            }
        }
        return false;
    }();
    if (needs_lazy_chain) {
        // Walk top-level unquoted ';', '&&', '||' segments lazily (preserving '|' inside each segment).
        std::vector<std::pair<std::string_view, ux::core::OpKind>> segs;
        bool in_sq = false, in_dq = false;
        std::size_t start = 0;
        for (std::size_t i = 0; i < line.size(); ++i) {
            char c = line[i];
            if (in_sq) { if (c == '\'') in_sq = false; continue; }
            if (c == '\\' && i + 1 < line.size()) { ++i; continue; }
            if (in_dq) { if (c == '"') in_dq = false; continue; }
            if (c == '\'') { in_sq = true; continue; }
            if (c == '"') { in_dq = true; continue; }
            if (c == ';') {
                segs.emplace_back(line.substr(start, i - start), ux::core::OpKind::Semi);
                start = i + 1;
            } else if (c == '&' && i + 1 < line.size() && line[i + 1] == '&') {
                segs.emplace_back(line.substr(start, i - start), ux::core::OpKind::And);
                ++i; start = i + 1;
            } else if (c == '|' && i + 1 < line.size() && line[i + 1] == '|') {
                segs.emplace_back(line.substr(start, i - start), ux::core::OpKind::Or);
                ++i; start = i + 1;
            }
        }
        if (start < line.size()) segs.emplace_back(line.substr(start), ux::core::OpKind::Semi);

        auto seg_is_wsl_batchable = [&](std::string_view seg, bool allow_cd) -> bool {
            // Trim leading whitespace
            std::size_t p = seg.find_first_not_of(" \t");
            if (p == std::string_view::npos) return false;
            std::string_view trimmed = seg.substr(p);
            auto sl = ux::core::lex_command_line(trimmed, state.penv.env);
            if (sl.use_bash_fallback || sl.commands.empty()) return true;
            for (const auto& c : sl.commands) {
                if (c.argv.empty()) continue;
                const std::string& nm = c.argv[0].text;
                if (nm == "alias" || nm == "export" || nm == "unset" || nm == "set" || nm == "exit") return false;
                if (nm == "cd") {
                    if (!allow_cd) return false;
                    if (c.argv.size() < 2) return false;
                    const std::string& t = c.argv[1].text;
                    if (t == "-" || t == "~" || t.starts_with("~/") || t.starts_with("~\\")) return false;
                    if (ux::core::classify_path(t, state.penv.cwd_kind) != ux::core::PathKind::WslExt4) return false;
                }
                if (nm == "ps") {
                    for (std::size_t k = 1; k < c.argv.size(); ++k) {
                        if (c.argv[k].text == "--host") return false;
                    }
                }
                // Keep Win32-only translators out of bash -c batching
                if (nm == "xdg-open" || nm == "open" || nm == "pbcopy" || nm == "pbpaste" || nm == "xclip") return false;
                if (nm == "which") return false;
                // Avoid batching arguments containing Windows drive paths (e.g. C:\...)
                for (std::size_t k = 1; k < c.argv.size(); ++k) {
                    const std::string& a = c.argv[k].text;
                    if (a.size() >= 3 && std::isalpha(static_cast<unsigned char>(a[0])) &&
                        a[1] == ':' && (a[2] == '\\' || a[2] == '/')) return false;
                }
                for (const auto& r : c.redirects) {
                    const std::string& rt = r.target.text;
                    if (rt.size() >= 3 && std::isalpha(static_cast<unsigned char>(rt[0])) &&
                        rt[1] == ':' && (rt[2] == '\\' || rt[2] == '/')) return false;
                }
            }
            return true;
        };

        auto op_str = [](ux::core::OpKind op) -> std::string_view {
            if (op == ux::core::OpKind::And) return " && ";
            if (op == ux::core::OpKind::Or) return " || ";
            return " ; ";
        };

        int rc = 0;
        bool run_next = true;
        for (std::size_t s = 0; s < segs.size(); ++s) {
            if (run_next) {
                // Fast path #1: batch consecutive ext4/WSL-safe segments into a single bash -c RPC call.
                const bool in_ext4 = (state.penv.cwd_kind == ux::core::PathKind::WslExt4);
                const bool allow_cd_batch = (!state.is_repl && in_ext4);
                if (in_ext4 && state.aliases.empty() && s + 1 < segs.size() &&
                    seg_is_wsl_batchable(segs[s].first, allow_cd_batch)) {
                    std::size_t end_s = s;
                    while (end_s + 1 < segs.size() &&
                           seg_is_wsl_batchable(segs[end_s + 1].first, allow_cd_batch)) {
                        ++end_s;
                    }
                    if (end_s > s) {
                        std::string batch;
                        for (std::size_t k = s; k <= end_s; ++k) {
                            if (k > s) batch += op_str(segs[k - 1].second);
                            batch += segs[k].first;
                        }
                        rc = run_wsl_bash_c(batch, state.penv, allow_stdin);
                        state.last_exit = rc;
                        s = end_s;
                        if (s + 1 < segs.size()) {
                            if (segs[s].second == ux::core::OpKind::And) run_next = (rc == 0);
                            else if (segs[s].second == ux::core::OpKind::Or) run_next = (rc != 0);
                            else run_next = true;
                        }
                        continue;
                    }
                }
                // Also handle one-shot chains that start in NTFS but jump straight into ext4 (e.g. rm -rf /tmp/x && cd /tmp/x && ...)
                if (!state.is_repl && state.aliases.empty() && !in_ext4 && s + 1 < segs.size()) {
                    std::size_t p = segs[s].first.find_first_not_of(" \t");
                    if (p != std::string_view::npos) {
                        auto sl = ux::core::lex_command_line(segs[s].first.substr(p), state.penv.env);
                        bool targets_ext4 = !sl.use_bash_fallback && !sl.commands.empty();
                        if (targets_ext4) {
                            bool saw_ext4_path = false;
                            for (const auto& c : sl.commands) {
                                for (std::size_t k = 1; k < c.argv.size(); ++k) {
                                    const auto& a = c.argv[k].text;
                                    if (!a.empty() && a[0] == '/' &&
                                        ux::core::classify_path(a, state.penv.cwd_kind) == ux::core::PathKind::WslExt4) {
                                        saw_ext4_path = true;
                                    }
                                }
                            }
                            targets_ext4 = saw_ext4_path && seg_is_wsl_batchable(segs[s].first, true);
                        }
                        if (targets_ext4) {
                            std::size_t end_s = s;
                            while (end_s + 1 < segs.size() && seg_is_wsl_batchable(segs[end_s + 1].first, true)) {
                                ++end_s;
                            }
                            if (end_s > s) {
                                std::string batch;
                                for (std::size_t k = s; k <= end_s; ++k) {
                                    if (k > s) batch += op_str(segs[k - 1].second);
                                    batch += segs[k].first;
                                }
                                rc = run_wsl_bash_c(batch, state.penv, allow_stdin);
                                state.last_exit = rc;
                                s = end_s;
                                if (s + 1 < segs.size()) {
                                    if (segs[s].second == ux::core::OpKind::And) run_next = (rc == 0);
                                    else if (segs[s].second == ux::core::OpKind::Or) run_next = (rc != 0);
                                    else run_next = true;
                                }
                                continue;
                            }
                        }
                    }
                }

                rc = execute_line(segs[s].first, state, allow_stdin);
                state.last_exit = rc;
                if (state.should_exit) return rc;
            }
            if (s + 1 < segs.size()) {
                if (segs[s].second == ux::core::OpKind::And) run_next = (rc == 0);
                else if (segs[s].second == ux::core::OpKind::Or) run_next = (rc != 0);
                else run_next = true;
            }
        }
        return rc;
    }

    // Unquoted globs targeting ext4/WSL paths (e.g. cat /tmp/ux_spl/p_*) must be expanded by bash.
    const bool has_ext4_glob = [&]() {
        for (const auto& c : lex.commands) {
            for (std::size_t i = 1; i < c.argv.size(); ++i) {
                if (c.argv[i].has_unquoted_glob &&
                    ux::core::classify_path(c.argv[i].text, state.penv.cwd_kind) != ux::core::PathKind::Ntfs) {
                    return true;
                }
            }
        }
        return false;
    }();
    if (has_ext4_glob) {
        int rc = run_wsl_bash_c(line, state.penv, allow_stdin);
        state.last_exit = rc;
        return rc;
    }

    // Keep NTFS and /dev/null redirects native; fall back to bash -c only for ext4 redirect targets.
    if (!ux::cli::redirects_are_ntfs_safe(lex.commands, state.penv)) {
        int rc = run_wsl_bash_c(line, state.penv, allow_stdin);
        state.last_exit = rc;
        return rc;
    }

    ux::cli::WinHandleReader root_in(GetStdHandle(STD_INPUT_HANDLE), false);
    ux::core::IReader* eff_root_in = allow_stdin ? &root_in : nullptr;
    ux::cli::WinHandleWriter root_out(GetStdHandle(STD_OUTPUT_HANDLE), false);
    ux::cli::WinHandleWriter root_err(GetStdHandle(STD_ERROR_HANDLE), false);

    int rc = 0;
    bool run_next = true;
    std::size_t idx = 0;
    while (idx < lex.commands.size()) {
        std::vector<ux::core::SimpleCommand> pipeline;
        ux::core::OpKind end_op = ux::core::OpKind::Semi;
        bool has_next = false;

        while (idx < lex.commands.size()) {
            const auto& cmd = lex.commands[idx++];
            pipeline.push_back(cmd);
            if (!cmd.has_next || cmd.next_op != ux::core::OpKind::Pipe) {
                has_next = cmd.has_next;
                end_op = cmd.next_op;
                break;
            }
        }

        if (run_next) {
            // Single-level alias expansion on the first word of each pipeline stage.
            if (!state.aliases.empty()) {
                for (auto& pcmd : pipeline) {
                    if (!pcmd.argv.empty() && !pcmd.argv[0].single_quoted && !pcmd.argv[0].double_quoted) {
                        auto it = state.aliases.find(pcmd.argv[0].text);
                        if (it != state.aliases.end()) {
                            auto alex = ux::core::lex_command_line(it->second, state.penv.env);
                            if (!alex.use_bash_fallback && alex.commands.size() == 1 && !alex.commands[0].argv.empty()) {
                                auto new_argv = alex.commands[0].argv;
                                new_argv.insert(new_argv.end(), pcmd.argv.begin() + 1, pcmd.argv.end());
                                pcmd.argv = std::move(new_argv);
                            }
                        }
                    }
                }
            }
            if (pipeline.size() == 1) {
                bool handled = false;
                rc = handle_shell_builtin(pipeline[0], state, handled);
                if (!handled) {
                    rc = ux::cli::run_pipeline(pipeline, state.penv, eff_root_in, &root_out, &root_err, &g_cancelled);
                }
            } else {
                rc = ux::cli::run_pipeline(pipeline, state.penv, eff_root_in, &root_out, &root_err, &g_cancelled);
            }
            if (g_cancelled.load(std::memory_order_relaxed)) rc = 130;
            state.last_exit = rc;
        }

        if (has_next) {
            if (end_op == ux::core::OpKind::And) run_next = (rc == 0);
            else if (end_op == ux::core::OpKind::Or) run_next = (rc != 0);
            else run_next = true;
        }
    }
    return rc;
}

} // namespace

int main() {
    ConsoleCpGuard cp_guard;
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    // Read true UTF-16 command-line args via GetCommandLineW/CommandLineToArgvW
    // so non-ASCII Unicode paths (e.g. "café résumé.txt") are never CP1252-mangled.
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    std::vector<std::string> args;
    if (wargv) {
        args.reserve(static_cast<std::size_t>(wargc));
        for (int i = 0; i < wargc; ++i) {
            args.push_back(ux::core::wide_to_utf8(wargv[i]).value_or(""));
        }
        LocalFree(wargv);
    }

    ShellState state;
    state.penv.default_distro = std::string(kDefaultDistro);
    state.penv.cwd = query_current_dir_utf8();
    state.penv.cwd_kind = ux::core::classify_path(state.penv.cwd, ux::core::PathKind::Ntfs);

    // Seed opt-in adapter env flags from the Windows process environment (never copy raw PATH/HOME).
    if (wchar_t np[8] = {}; GetEnvironmentVariableW(L"UX_NO_PATHCONV", np, 8) > 0) {
        if (auto u8 = ux::core::wide_to_utf8(np)) state.penv.env["UX_NO_PATHCONV"] = *u8;
    }

    if (args.size() >= 2 && args[1] == "--version") {
        std::cout << "ux " << ux::core::version()
                  << " (builtins=" << ux::builtins::registered_count()
                  << ", win32=" << ux::win32::registered_count()
                  << ", rpc=v" << ux::core::rpc::kAgentVersion << ")\n";
        return 0;
    }

    if (args.size() >= 2 && args[1] == "--print-wt-profile") {
        print_wt_profile();
        return 0;
    }

    if (args.size() >= 2 && args[1] == "--status") {
        std::cout << "ux " << ux::core::version() << "\n"
                  << "default_distro: " << kDefaultDistro << "\n"
                  << "tier1_builtins: " << ux::builtins::registered_count() << "\n"
                  << "tier2_translators: " << ux::win32::registered_count() << "\n";
        if (auto st = ux::cli::read_agent_state()) {
            bool alive = ux::cli::ping_agent(*st);
            std::cout << "wsl_agent: " << (alive ? "WARM" : "STALE")
                      << " (" << (st->use_vsock ? "vsock:" : "127.0.0.1:") << st->port
                      << ", distro=" << st->distro << ")\n";
        } else {
            std::cout << "wsl_agent: STOPPED (no agent.state)\n";
        }
        return 0;
    }

    if (args.size() >= 2 && args[1] == "--restart-agent") {
        DeleteFileW(ux::cli::agent_state_path().c_str());
        if (auto st = ux::cli::spawn_wsl_agent(std::string(kDefaultDistro))) {
            std::cout << "wsl_agent restarted (127.0.0.1:" << st->port << ", distro=" << st->distro << ")\n";
            return 0;
        }
        std::cerr << "error: failed to start ux-agent\n";
        return 1;
    }

    std::size_t arg_idx = 1;
    while (arg_idx < args.size()) {
        if (args[arg_idx] == "-w" || args[arg_idx] == "--win") {
            state.penv.force_mode = ux::cli::ForceMode::ForceWindows;
            ++arg_idx;
        } else if (args[arg_idx] == "-l" || args[arg_idx] == "--linux") {
            state.penv.force_mode = ux::cli::ForceMode::ForceLinux;
            ++arg_idx;
        } else {
            break;
        }
    }

    if (args.size() > arg_idx + 1 && args[arg_idx] == "-c") {
        return execute_line(args[arg_idx + 1], state);
    }

    if (args.size() > arg_idx) {
        std::string joined;
        for (std::size_t i = arg_idx; i < args.size(); ++i) {
            if (i > arg_idx) joined.push_back(' ');
            joined += args[i];
        }
        return execute_line(joined, state);
    }

    DWORD stdin_mode = 0;
    const bool stdin_is_tty = (GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &stdin_mode) != 0);
    // Ensure VT processing is enabled on stdout for ANSI cursor movement in the interactive REPL.
    if (stdin_is_tty) {
        HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD out_mode = 0;
        if (GetConsoleMode(h_out, &out_mode)) {
            SetConsoleMode(h_out, out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
    state.is_repl = true;
    std::vector<std::string> history;
    if (stdin_is_tty) ux::cli::load_repl_history(history);
    std::string line;
    int exit_rc = state.last_exit;
    while (true) {
        const std::string prompt = "ux:" + state.penv.cwd + "$ ";
        if (stdin_is_tty) {
            if (!ux::cli::read_repl_line_tty(prompt, state.penv.cwd, history, line)) {
                exit_rc = state.last_exit;
                break;
            }
        } else {
            std::cout << prompt << std::flush;
            if (!std::getline(std::cin, line)) {
                exit_rc = state.last_exit;
                break;
            }
        }
        const int rc = execute_line(line, state, stdin_is_tty);
        if (state.should_exit) {
            exit_rc = rc;
            break;
        }
    }
    if (stdin_is_tty) ux::cli::save_repl_history(history);
    return exit_rc;
}
