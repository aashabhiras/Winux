#pragma once

#include "ux/core/utf.hpp"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace ux::cli {

inline std::vector<std::string> complete_token(std::string_view token, const std::string& cwd) {
    std::vector<std::string> matches;
    static constexpr std::string_view kCmds[] = {
        "cd", "export", "unset", "alias", "set", "exit",
        "pwd", "echo", "printf", "cat", "head", "tail", "wc", "ls",
        "cp", "mv", "rm", "mkdir", "touch", "which", "grep", "find", "chmod",
        "true", "false", "whoami", "hostname", "nproc", "basename", "dirname",
        "seq", "expr", "tr", "date", "cut", "sort", "uniq", "tee", "sha256sum",
        "ps", "kill", "df", "free", "uptime", "uname", "ip", "ss",
        "xdg-open", "open", "pbcopy", "pbpaste", "xclip",
    };

    const bool has_sep = (token.find_first_of("\\/") != std::string_view::npos);
    if (!has_sep) {
        for (std::string_view c : kCmds) {
            if (c.starts_with(token)) matches.emplace_back(c);
        }
    }

    // Complete filenames in cwd (or parent dir if token has a slash)
    std::string dir_prefix;
    std::string name_prefix(token);
    std::string search_dir = cwd;
    if (has_sep) {
        auto sep = token.find_last_of("\\/");
        dir_prefix = std::string(token.substr(0, sep + 1));
        name_prefix = std::string(token.substr(sep + 1));
        search_dir = dir_prefix;
        if (search_dir.size() == 2 && search_dir[1] == ':') search_dir.push_back('\\');
        if (!search_dir.empty() && search_dir[0] != '/' &&
            !(search_dir.size() >= 2 && search_dir[1] == ':')) {
            search_dir = cwd + (cwd.ends_with('\\') ? "" : "\\") + dir_prefix;
        }
    }

    std::wstring pat = ux::core::utf8_to_wide(search_dir).value_or(L"");
    if (!pat.empty() && !pat.ends_with(L'\\') && !pat.ends_with(L'/')) pat.push_back(L'\\');
    pat += ux::core::utf8_to_wide(name_prefix).value_or(L"");
    pat.push_back(L'*');

    WIN32_FIND_DATAW fd{};
    HANDLE fh = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::string entry = ux::core::wide_to_utf8(fd.cFileName).value_or("");
            std::string full = dir_prefix + entry;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) full.push_back('/');
            if (std::find(matches.begin(), matches.end(), full) == matches.end()) {
                matches.push_back(std::move(full));
            }
        } while (FindNextFileW(fh, &fd));
        FindClose(fh);
    }
    std::sort(matches.begin(), matches.end());
    return matches;
}

inline std::size_t utf8_prev(const std::string& s, std::size_t pos) noexcept {
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) --pos;
    return pos;
}

inline std::size_t utf8_next(const std::string& s, std::size_t pos) noexcept {
    if (pos >= s.size()) return s.size();
    ++pos;
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) ++pos;
    return pos;
}

inline std::size_t utf8_codepoint_count(std::string_view sv) noexcept {
    std::size_t n = 0;
    for (unsigned char c : sv) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

inline std::wstring repl_history_path() {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    std::wstring dir = std::wstring(buf, len) + L"\\ux";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\history";
}

inline void load_repl_history(std::vector<std::string>& history) {
    const std::wstring p = repl_history_path();
    if (p.empty()) return;
    std::ifstream in{std::filesystem::path(p)};
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) history.push_back(std::move(line));
    }
    if (history.size() > 500) history.erase(history.begin(), history.begin() + static_cast<std::ptrdiff_t>(history.size() - 500));
}

inline void save_repl_history(const std::vector<std::string>& history) {
    const std::wstring p = repl_history_path();
    if (p.empty()) return;
    std::ofstream out{std::filesystem::path(p), std::ios::trunc};
    if (!out) return;
    const std::size_t start = history.size() > 500 ? history.size() - 500 : 0;
    for (std::size_t i = start; i < history.size(); ++i) {
        out << history[i] << "\n";
    }
}

// Interactive TTY line editor with Up/Down history, Left/Right/Home/End, Backspace/Delete,
// Ctrl+C (clears line), Ctrl+D (EOF on empty line), and Tab completion.
inline bool read_repl_line_tty(
    const std::string& prompt,
    const std::string& cwd,
    std::vector<std::string>& history,
    std::string& out_line) {
    out_line.clear();
    HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD orig_mode = 0;
    if (!GetConsoleMode(h_in, &orig_mode)) {
        std::cout << prompt << std::flush;
        return static_cast<bool>(std::getline(std::cin, out_line));
    }

    // Raw console input so arrow keys, Tab, Backspace, Ctrl+C, Ctrl+D arrive immediately.
    SetConsoleMode(h_in, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    struct ModeRestore {
        HANDLE h;
        DWORD m;
        ~ModeRestore() { SetConsoleMode(h, m); }
    } restore{h_in, orig_mode};

    std::string buf;
    std::size_t cursor = 0;
    std::size_t hist_idx = history.size();
    std::string saved_current;
    wchar_t pending_high = 0;

    auto redraw = [&]() {
        std::cout << "\r\x1b[2K" << prompt << buf;
        const std::size_t back = utf8_codepoint_count(
            std::string_view(buf.data() + cursor, buf.size() - cursor));
        if (back > 0) std::cout << "\x1b[" << back << "D";
        std::cout << std::flush;
    };

    redraw();
    INPUT_RECORD rec{};
    DWORD read_n = 0;
    while (ReadConsoleInputW(h_in, &rec, 1, &read_n) && read_n == 1) {
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;
        const KEY_EVENT_RECORD& ke = rec.Event.KeyEvent;
        const WORD vk = ke.wVirtualKeyCode;
        const wchar_t ch = ke.uChar.UnicodeChar;
        const WORD repeats = ke.wRepeatCount > 0 ? ke.wRepeatCount : 1;

        if (vk == VK_RETURN) {
            std::cout << "\r\n" << std::flush;
            if (!buf.empty() && (history.empty() || history.back() != buf)) {
                history.push_back(buf);
                if (history.size() > 500) history.erase(history.begin());
            }
            out_line = std::move(buf);
            return true;
        }
        if (ch == 0x03) { // Ctrl+C
            std::cout << "^C\r\n" << std::flush;
            out_line.clear();
            return true;
        }
        if (ch == 0x04 && buf.empty()) { // Ctrl+D on empty line
            std::cout << "\r\n" << std::flush;
            return false;
        }
        if (vk == VK_TAB) {
            std::size_t tok_start = buf.find_last_of(" \t", cursor > 0 ? cursor - 1 : 0);
            tok_start = (tok_start == std::string::npos || cursor == 0) ? 0 : tok_start + 1;
            std::string_view tok(buf.data() + tok_start, cursor - tok_start);
            auto matches = complete_token(tok, cwd);
            if (matches.size() == 1) {
                buf.replace(tok_start, cursor - tok_start, matches[0]);
                cursor = tok_start + matches[0].size();
                redraw();
            } else if (matches.size() > 1) {
                // Extend to longest common prefix
                std::string lcp = matches[0];
                for (std::size_t i = 1; i < matches.size(); ++i) {
                    std::size_t k = 0;
                    while (k < lcp.size() && k < matches[i].size() && lcp[k] == matches[i][k]) ++k;
                    lcp.resize(k);
                }
                if (lcp.size() > tok.size()) {
                    buf.replace(tok_start, cursor - tok_start, lcp);
                    cursor = tok_start + lcp.size();
                } else {
                    std::cout << "\r\n";
                    for (const auto& m : matches) std::cout << m << "  ";
                    std::cout << "\r\n";
                }
                redraw();
            }
            continue;
        }
        bool dirty = false;
        for (WORD rep = 0; rep < repeats; ++rep) {
            if (vk == VK_BACK) {
                if (cursor > 0) {
                    const std::size_t prev = utf8_prev(buf, cursor);
                    buf.erase(prev, cursor - prev);
                    cursor = prev;
                    dirty = true;
                }
            } else if (vk == VK_DELETE) {
                if (cursor < buf.size()) {
                    const std::size_t next = utf8_next(buf, cursor);
                    buf.erase(cursor, next - cursor);
                    dirty = true;
                }
            } else if (vk == VK_LEFT) {
                if (cursor > 0) { cursor = utf8_prev(buf, cursor); dirty = true; }
            } else if (vk == VK_RIGHT) {
                if (cursor < buf.size()) { cursor = utf8_next(buf, cursor); dirty = true; }
            } else if (vk == VK_HOME) {
                if (cursor != 0) { cursor = 0; dirty = true; }
            } else if (vk == VK_END) {
                if (cursor != buf.size()) { cursor = buf.size(); dirty = true; }
            } else if (vk == VK_UP) {
                if (hist_idx > 0) {
                    if (hist_idx == history.size()) saved_current = buf;
                    --hist_idx;
                    buf = history[hist_idx];
                    cursor = buf.size();
                    dirty = true;
                }
            } else if (vk == VK_DOWN) {
                if (hist_idx < history.size()) {
                    ++hist_idx;
                    buf = (hist_idx == history.size()) ? saved_current : history[hist_idx];
                    cursor = buf.size();
                    dirty = true;
                }
            } else if (ch >= 0x20 && ch != 0x7F) {
                if (ch >= 0xD800 && ch <= 0xDBFF) {
                    pending_high = ch;
                } else if (ch >= 0xDC00 && ch <= 0xDFFF && pending_high != 0) {
                    std::wstring w;
                    w.push_back(pending_high);
                    w.push_back(ch);
                    pending_high = 0;
                    if (auto u8 = ux::core::wide_to_utf8(w)) {
                        buf.insert(cursor, *u8);
                        cursor += u8->size();
                        dirty = true;
                    }
                } else {
                    pending_high = 0;
                    std::wstring w(1, ch);
                    if (auto u8 = ux::core::wide_to_utf8(w)) {
                        buf.insert(cursor, *u8);
                        cursor += u8->size();
                        dirty = true;
                    }
                }
            }
        }
        if (dirty) redraw();
    }
    return false;
}

} // namespace ux::cli
