#include "internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <regex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ux::builtins::detail {
namespace {

char to_lower_ascii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string unescape_echo(std::string_view s, bool& stop_output) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char nxt = s[++i];
            switch (nxt) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case '\\': out.push_back('\\'); break;
                case 'a': out.push_back('\a'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'v': out.push_back('\v'); break;
                case 'c': stop_output = true; return out;
                case 'x': {
                    int val = 0;
                    int digits = 0;
                    while (digits < 2 && i + 1 < s.size()) {
                        char hc = s[i + 1];
                        int d = -1;
                        if (hc >= '0' && hc <= '9') d = hc - '0';
                        else if (hc >= 'a' && hc <= 'f') d = hc - 'a' + 10;
                        else if (hc >= 'A' && hc <= 'F') d = hc - 'A' + 10;
                        else break;
                        val = (val << 4) | d;
                        ++i;
                        ++digits;
                    }
                    if (digits > 0) out.push_back(static_cast<char>(val));
                    else out.append("\\x");
                    break;
                }
                default:
                    out.push_back('\\');
                    out.push_back(nxt);
                    break;
            }
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

bool read_file_bytes(const std::wstring& path, std::string& out, ux::core::IoCtx& ctx, int& rc) {
    UniqueHandle h(CreateFileW(
        long_path(path).c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr));
    if (!h.valid()) {
        rc = ux::core::map_operand_error(GetLastError());
        write_err(ctx, "cannot open '" + w2u8(path) + "'\n");
        return false;
    }
    char buf[65536];
    DWORD read = 0;
    while (true) {
        if (!ReadFile(h.h, buf, sizeof(buf), &read, nullptr)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF || e == ERROR_BROKEN_PIPE) break;
            rc = ux::core::map_operand_error(e);
            write_err(ctx, "cannot read '" + w2u8(path) + "'\n");
            return false;
        }
        if (read == 0) break;
        if (ctx.is_cancelled()) { rc = 130; return false; }
        out.append(buf, read);
    }
    return true;
}

// Precomputed Boyer-Moore-Horspool matcher (built once per grep invocation).
struct BmhMatcher {
    std::string needle;
    std::array<std::size_t, 256> skip{};
    bool icase = false;

    BmhMatcher(std::string_view pat, bool case_insensitive) : icase(case_insensitive) {
        needle.assign(pat.begin(), pat.end());
        const std::size_t m = needle.size();
        skip.fill(m > 0 ? m : 1);
        if (icase) {
            for (char& c : needle) c = to_lower_ascii(c);
        }
        for (std::size_t i = 0; i + 1 < m; ++i) {
            skip[static_cast<unsigned char>(needle[i])] = m - 1 - i;
        }
    }

    std::size_t find(std::string_view hay) const noexcept {
        const std::size_t n = hay.size();
        const std::size_t m = needle.size();
        if (m == 0) return 0;
        if (m > n) return std::string_view::npos;
        if (!icase) {
            return hay.find(needle); // Uses optimized memchr/SIMD C library scan
        }
        std::size_t pos = 0;
        while (pos <= n - m) {
            std::size_t j = m;
            while (j > 0 && to_lower_ascii(hay[pos + j - 1]) == needle[j - 1]) --j;
            if (j == 0) return pos;
            pos += skip[static_cast<unsigned char>(to_lower_ascii(hay[pos + m - 1]))];
        }
        return std::string_view::npos;
    }
};

bool is_word_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool parse_size_arg(const std::wstring& w, std::size_t& out) {
    auto s = w2u8(w);
    if (s.empty()) return false;
    char* end = nullptr;
    unsigned long long val = std::strtoull(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    out = static_cast<std::size_t>(val);
    return true;
}

void collect_grep_files(
    const std::wstring& path,
    bool recursive,
    std::vector<std::wstring>& files,
    ux::core::IoCtx& ctx,
    int& err_rc) {
    if (ctx.is_cancelled()) { err_rc = 130; return; }
    const DWORD attrs = GetFileAttributesW(long_path(path).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        err_rc = 2;
        write_err(ctx, "grep: " + w2u8(path) + ": No such file or directory\n");
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        files.push_back(path);
        return;
    }
    if (!recursive) {
        err_rc = 2;
        write_err(ctx, "grep: " + w2u8(path) + ": Is a directory\n");
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return; // Never descend into junctions/dir symlinks
    }

    std::vector<std::wstring> stack;
    stack.push_back(path);
    while (!stack.empty()) {
        if (ctx.is_cancelled()) { err_rc = 130; return; }
        std::wstring dir = std::move(stack.back());
        stack.pop_back();
        std::wstring pattern = dir;
        if (!pattern.ends_with(L'\\')) pattern.push_back(L'\\');
        pattern.push_back(L'*');

        WIN32_FIND_DATAW fd{};
        UniqueFindHandle fh(FindFirstFileExW(
            long_path(pattern).c_str(),
            FindExInfoBasic,
            &fd,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH));
        if (!fh.valid()) continue;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring child = dir;
            if (!child.ends_with(L'\\')) child.push_back(L'\\');
            child += fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                    stack.push_back(std::move(child));
                }
            } else {
                files.push_back(std::move(child));
            }
        } while (FindNextFileW(fh.h, &fd));
    }
}

} // namespace

int cmd_echo(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool newline = true;
    bool interpret_esc = false;
    std::size_t idx = 1;
    while (idx < args.size() && args[idx].size() >= 2 && args[idx][0] == L'-') {
        bool valid = true;
        bool n_flag = newline;
        bool e_flag = interpret_esc;
        for (std::size_t j = 1; j < args[idx].size(); ++j) {
            wchar_t c = args[idx][j];
            if (c == L'n') n_flag = false;
            else if (c == L'e') e_flag = true;
            else if (c == L'E') e_flag = false;
            else { valid = false; break; }
        }
        if (!valid) break;
        newline = n_flag;
        interpret_esc = e_flag;
        ++idx;
    }

    bool stop = false;
    std::string out;
    for (std::size_t i = idx; i < args.size() && !stop; ++i) {
        if (i > idx) out.push_back(' ');
        std::string s = w2u8(args[i]);
        if (interpret_esc) out += unescape_echo(s, stop);
        else out += s;
    }
    if (newline && !stop) out.push_back('\n');
    write_out(ctx, out);
    return ctx.is_cancelled() ? 130 : 0;
}

int cmd_cat(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool num_all = false;
    bool num_nonblank = false;
    bool squeeze = false;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-' && a != L"-") {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'n') num_all = true;
                else if (a[j] == L'b') num_nonblank = true;
                else if (a[j] == L's') squeeze = true;
                else return 2;
            }
        } else {
            files.push_back(a);
        }
    }

    int rc = 0;
    std::size_t line_no = 1;
    bool prev_blank = false;
    auto emit_content = [&](const std::string& content) {
        if (!num_all && !num_nonblank && !squeeze) {
            write_out(ctx, content); // Raw binary-safe passthrough
            return;
        }
        std::size_t pos = 0;
        std::string out;
        while (pos < content.size()) {
            const auto nl = content.find('\n', pos);
            const std::size_t end = (nl == std::string::npos) ? content.size() : nl + 1;
            std::string_view line(content.data() + pos, end - pos);
            const bool is_blank = (line == "\n" || line == "\r\n" || line.empty());
            if (squeeze && is_blank && prev_blank) {
                pos = end;
                continue;
            }
            prev_blank = is_blank;
            if (num_nonblank) {
                if (!is_blank) {
                    char prefix[32];
                    std::snprintf(prefix, sizeof(prefix), "%6zu\t", line_no++);
                    out += prefix;
                }
            } else if (num_all) {
                char prefix[32];
                std::snprintf(prefix, sizeof(prefix), "%6zu\t", line_no++);
                out += prefix;
            }
            out.append(line.data(), line.size());
            pos = end;
        }
        write_out(ctx, out);
    };

    auto stream_raw_stdin = [&]() -> int {
        if (!ctx.in) return 0;
        std::uint8_t buf[65536];
        while (!ctx.is_cancelled()) {
            auto r = ctx.in->read(buf);
            if (r.bytes > 0 && ctx.out) {
                auto wr = ctx.out->write(std::span<const std::uint8_t>(buf, r.bytes));
                if (wr.err == ux::core::IoErr::BrokenPipe) return 0;
                if (wr.err != ux::core::IoErr::Ok) return 1;
            }
            if (r.err == ux::core::IoErr::Eof) break;
            if (r.err != ux::core::IoErr::Ok) return 1;
        }
        return ctx.is_cancelled() ? 130 : 0;
    };

    if (files.empty()) {
        if (!num_all && !num_nonblank && !squeeze) {
            return stream_raw_stdin();
        }
        std::string data;
        if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
        emit_content(data);
        return 0;
    }

    for (const auto& f : files) {
        if (ctx.is_cancelled()) return 130;
        if (f == L"-") {
            if (!num_all && !num_nonblank && !squeeze) {
                int sr = stream_raw_stdin();
                if (sr != 0) rc = sr;
                continue;
            }
            std::string data;
            if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
            emit_content(data);
            continue;
        }
        std::string data;
        int file_rc = 0;
        if (!read_file_bytes(resolve_path(ctx.cwd, f), data, ctx, file_rc)) {
            rc = file_rc;
            continue;
        }
        emit_content(data);
    }
    return rc;
}

int cmd_head(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    std::size_t n_lines = 10;
    std::size_t n_bytes = 0;
    bool byte_mode = false;
    bool neg_lines = false;
    bool quiet = false;
    bool verbose = false;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == L"-q") quiet = true;
        else if (a == L"-v") verbose = true;
        else if (a == L"-n" && i + 1 < args.size()) {
            const auto& v = args[++i];
            if (v.starts_with(L'-')) {
                neg_lines = true;
                if (!parse_size_arg(v.substr(1), n_lines)) return 2;
            } else {
                neg_lines = false;
                if (!parse_size_arg(v, n_lines)) return 2;
            }
            byte_mode = false;
        } else if (a == L"-c" && i + 1 < args.size()) {
            if (!parse_size_arg(args[++i], n_bytes)) return 2;
            byte_mode = true;
            neg_lines = false;
        } else if (a.size() >= 2 && a[0] == L'-') {
            return 2;
        } else {
            files.push_back(a);
        }
    }

    auto emit_head = [&](const std::string& data) {
        if (byte_mode) {
            write_out(ctx, std::string_view(data.data(), std::min(data.size(), n_bytes)));
            return;
        }
        if (neg_lines) {
            if (n_lines == 0) { write_out(ctx, data); return; }
            std::size_t end = data.size();
            if (!data.empty() && data.back() == '\n') --end;
            std::size_t skipped = 0;
            std::size_t pos = end;
            while (pos > 0) {
                if (data[pos - 1] == '\n') {
                    ++skipped;
                    if (skipped == n_lines) break;
                }
                --pos;
            }
            if (skipped == n_lines) write_out(ctx, std::string_view(data.data(), pos));
            return;
        }
        std::size_t lines = 0;
        std::size_t pos = 0;
        while (pos < data.size() && lines < n_lines) {
            const auto nl = data.find('\n', pos);
            if (nl == std::string::npos) { pos = data.size(); break; }
            pos = nl + 1;
            ++lines;
        }
        write_out(ctx, std::string_view(data.data(), pos));
    };

    if (files.empty()) {
        if (neg_lines) {
            std::string data;
            if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
            emit_head(data);
            return 0;
        }
        // Stream directly from ctx.in and stop immediately once n_lines / n_bytes are emitted.
        // This guarantees producers like `yes | head -n 3` receive BrokenPipe/SIGPIPE instead of hanging.
        if (!ctx.in) return 0;
        if ((byte_mode && n_bytes == 0) || (!byte_mode && n_lines == 0)) return 0;
        std::uint8_t buf[16384];
        std::size_t emitted_bytes = 0;
        std::size_t emitted_lines = 0;
        while (!ctx.is_cancelled()) {
            auto r = ctx.in->read(buf);
            if (r.bytes > 0) {
                if (byte_mode) {
                    const std::size_t take = std::min(r.bytes, n_bytes - emitted_bytes);
                    write_out(ctx, std::string_view(reinterpret_cast<const char*>(buf), take));
                    emitted_bytes += take;
                    if (emitted_bytes >= n_bytes) return 0;
                } else {
                    std::size_t end = 0;
                    bool done = false;
                    for (; end < r.bytes; ++end) {
                        if (buf[end] == '\n') {
                            ++emitted_lines;
                            if (emitted_lines >= n_lines) {
                                ++end;
                                done = true;
                                break;
                            }
                        }
                    }
                    write_out(ctx, std::string_view(reinterpret_cast<const char*>(buf), end));
                    if (done) return 0;
                }
            }
            if (r.err == ux::core::IoErr::Eof) break;
            if (r.err != ux::core::IoErr::Ok) return 1;
        }
        return ctx.is_cancelled() ? 130 : 0;
    }

    int rc = 0;
    const bool show_hdr = (verbose || (files.size() > 1 && !quiet));
    for (std::size_t i = 0; i < files.size(); ++i) {
        std::string data;
        int file_rc = 0;
        if (!read_file_bytes(resolve_path(ctx.cwd, files[i]), data, ctx, file_rc)) {
            rc = file_rc;
            continue;
        }
        if (show_hdr) {
            if (i > 0) write_out(ctx, "\n");
            write_out(ctx, "==> " + w2u8(files[i]) + " <==\n");
        }
        emit_head(data);
    }
    return rc;
}

int cmd_tail(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    std::size_t n_lines = 10;
    std::size_t n_bytes = 0;
    bool byte_mode = false;
    bool from_start = false;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == L"-n" && i + 1 < args.size()) {
            const auto& v = args[++i];
            if (v.starts_with(L'+')) {
                from_start = true;
                if (!parse_size_arg(v.substr(1), n_lines)) return 2;
            } else {
                from_start = false;
                if (!parse_size_arg(v, n_lines)) return 2;
            }
            byte_mode = false;
        } else if (a == L"-c" && i + 1 < args.size()) {
            if (!parse_size_arg(args[++i], n_bytes)) return 2;
            byte_mode = true;
            from_start = false;
        } else if (a.size() >= 2 && a[0] == L'-') {
            return 2;
        } else {
            files.push_back(a);
        }
    }

    auto emit_tail = [&](const std::string& data) {
        if (byte_mode) {
            const std::size_t start = data.size() > n_bytes ? data.size() - n_bytes : 0;
            write_out(ctx, std::string_view(data.data() + start, data.size() - start));
            return;
        }
        if (from_start) {
            if (n_lines <= 1) { write_out(ctx, data); return; }
            std::size_t line = 1;
            std::size_t pos = 0;
            while (pos < data.size() && line < n_lines) {
                auto nl = data.find('\n', pos);
                if (nl == std::string::npos) return;
                pos = nl + 1;
                ++line;
            }
            if (pos < data.size()) write_out(ctx, std::string_view(data.data() + pos, data.size() - pos));
            return;
        }
        if (n_lines == 0 || data.empty()) return;
        std::size_t end = data.size();
        if (data.back() == '\n') --end;
        std::size_t lines = 0;
        std::size_t pos = end;
        while (pos > 0) {
            if (data[pos - 1] == '\n') {
                ++lines;
                if (lines == n_lines) break;
            }
            --pos;
        }
        write_out(ctx, std::string_view(data.data() + pos, data.size() - pos));
    };

    if (files.empty()) {
        std::string data;
        if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
        emit_tail(data);
        return 0;
    }

    int rc = 0;
    for (std::size_t i = 0; i < files.size(); ++i) {
        std::string data;
        int file_rc = 0;
        if (!read_file_bytes(resolve_path(ctx.cwd, files[i]), data, ctx, file_rc)) {
            rc = file_rc;
            continue;
        }
        if (files.size() > 1) {
            if (i > 0) write_out(ctx, "\n");
            write_out(ctx, "==> " + w2u8(files[i]) + " <==\n");
        }
        emit_tail(data);
    }
    return rc;
}

int cmd_wc(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool show_l = false, show_w = false, show_c = false, show_m = false;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'l') show_l = true;
                else if (a[j] == L'w') show_w = true;
                else if (a[j] == L'c') show_c = true;
                else if (a[j] == L'm') show_m = true;
                else return 2;
            }
        } else {
            files.push_back(a);
        }
    }
    if (!show_l && !show_w && !show_c && !show_m) show_l = show_w = show_c = true;

    struct Counts { std::size_t l = 0, w = 0, c = 0, m = 0; };
    auto count_data = [](const std::string& d) {
        Counts ct;
        ct.c = d.size();
        bool in_word = false;
        for (unsigned char ch : d) {
            if (ch == '\n') ++ct.l;
            if ((ch & 0xC0) != 0x80) ++ct.m; // UTF-8 leading byte
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f') {
                in_word = false;
            } else if (!in_word) {
                in_word = true;
                ++ct.w;
            }
        }
        return ct;
    };

    auto print_counts = [&](const Counts& ct, const std::string& label) {
        std::string line;
        if (show_l) line += std::to_string(ct.l) + " ";
        if (show_w) line += std::to_string(ct.w) + " ";
        if (show_m) line += std::to_string(ct.m) + " ";
        if (show_c) line += std::to_string(ct.c) + " ";
        if (!label.empty()) line += label;
        else if (!line.empty()) line.pop_back();
        line.push_back('\n');
        write_out(ctx, line);
    };

    if (files.empty()) {
        std::string data;
        if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
        print_counts(count_data(data), "");
        return 0;
    }

    int rc = 0;
    Counts total;
    for (const auto& f : files) {
        std::string data;
        int file_rc = 0;
        if (!read_file_bytes(resolve_path(ctx.cwd, f), data, ctx, file_rc)) {
            rc = file_rc;
            continue;
        }
        auto ct = count_data(data);
        total.l += ct.l; total.w += ct.w; total.c += ct.c; total.m += ct.m;
        print_counts(ct, w2u8(f));
    }
    if (files.size() > 1) print_counts(total, "total");
    return rc;
}

int cmd_grep(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool icase = false, invert = false, show_num = false, count_only = false;
    bool list_match = false, list_nomatch = false, quiet = false, recursive = false;
    bool extended_re = false, fixed = false, word_match = false, only_matching = false;
    bool force_fn = false, suppress_fn = false;
    std::size_t max_count = 0;
    std::vector<std::wstring> positional;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == L"--") {
            for (std::size_t k = i + 1; k < args.size(); ++k) positional.push_back(args[k]);
            break;
        }
        if (a.starts_with(L"--color")) continue;
        if (a == L"-m" && i + 1 < args.size()) {
            if (!parse_size_arg(args[++i], max_count)) return 2;
            continue;
        }
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                switch (a[j]) {
                    case L'i': icase = true; break;
                    case L'v': invert = true; break;
                    case L'n': show_num = true; break;
                    case L'c': count_only = true; break;
                    case L'l': list_match = true; break;
                    case L'L': list_nomatch = true; break;
                    case L'q': quiet = true; break;
                    case L'r': case L'R': recursive = true; break;
                    case L'F': fixed = true; break;
                    case L'E': extended_re = true; break;
                    case L'w': word_match = true; break;
                    case L'o': only_matching = true; break;
                    case L'H': force_fn = true; break;
                    case L'h': suppress_fn = true; break;
                    default: return 2;
                }
            }
        } else {
            positional.push_back(a);
        }
    }

    if (positional.empty()) {
        write_err(ctx, "grep: missing pattern\n");
        return 2;
    }

    const std::string pattern = w2u8(positional[0]);
    std::vector<std::wstring> targets(positional.begin() + 1, positional.end());

    std::regex re;
    const bool use_regex = extended_re && !fixed;
    BmhMatcher matcher(pattern, icase);
    if (use_regex) {
        try {
            auto flags = std::regex::ECMAScript;
            if (icase) flags |= std::regex::icase;
            re.assign(pattern, flags);
        } catch (const std::regex_error&) {
            write_err(ctx, "grep: invalid regular expression\n");
            return 2;
        }
    }

    auto match_line = [&](std::string_view line, std::size_t& m_pos, std::size_t& m_len) -> bool {
        if (use_regex) {
            std::match_results<std::string_view::const_iterator> mr;
            if (!std::regex_search(line.begin(), line.end(), mr, re)) return false;
            m_pos = static_cast<std::size_t>(mr.position(0));
            m_len = static_cast<std::size_t>(mr.length(0));
        } else {
            m_pos = matcher.find(line);
            if (m_pos == std::string_view::npos) return false;
            m_len = pattern.size();
        }
        if (word_match) {
            const bool left_ok = (m_pos == 0 || !is_word_char(line[m_pos - 1]));
            const bool right_ok = (m_pos + m_len >= line.size() || !is_word_char(line[m_pos + m_len]));
            return left_ok && right_ok;
        }
        return true;
    };

    bool any_match = false;
    int err_rc = 0;

    auto process_data = [&](const std::string& data, const std::string& label, bool show_fn) {
        // Whole-buffer fast-path for literal -l / -q without -v / -w
        if (!use_regex && !invert && !word_match && (list_match || quiet)) {
            if (matcher.find(data) != std::string_view::npos) {
                any_match = true;
                if (list_match && !quiet) write_out(ctx, label + "\n");
            }
            return;
        }

        std::size_t pos = 0;
        std::size_t lineno = 0;
        std::size_t matches = 0;
        std::string out;

        while (pos < data.size()) {
            if (ctx.is_cancelled()) { err_rc = 130; return; }
            ++lineno;
            const auto nl = data.find('\n', pos);
            const std::size_t line_end = (nl == std::string::npos) ? data.size() : nl;
            std::size_t trimmed_end = line_end;
            if (trimmed_end > pos && data[trimmed_end - 1] == '\r') --trimmed_end;
            std::string_view line(data.data() + pos, trimmed_end - pos);
            pos = (nl == std::string::npos) ? data.size() : nl + 1;

            std::size_t mp = 0, ml = 0;
            bool hit = match_line(line, mp, ml);
            if (invert) hit = !hit;
            if (!hit) continue;

            any_match = true;
            ++matches;
            if (quiet) return;
            if (list_match) {
                write_out(ctx, label + "\n");
                return;
            }
            if (!count_only && !list_nomatch) {
                if (show_fn && !label.empty()) out += label + ":";
                if (show_num) out += std::to_string(lineno) + ":";
                if (only_matching && !invert) out.append(line.data() + mp, ml);
                else out.append(line.data(), line.size());
                out.push_back('\n');
            }
            if (max_count > 0 && matches >= max_count) break;
        }

        if (list_nomatch) {
            if (matches == 0) write_out(ctx, label + "\n");
        } else if (count_only) {
            if (show_fn && !label.empty()) write_out(ctx, label + ":" + std::to_string(matches) + "\n");
            else write_out(ctx, std::to_string(matches) + "\n");
        } else if (!out.empty()) {
            write_out(ctx, out);
        }
    };

    if (targets.empty()) {
        // Streaming line-by-line stdin path so `yes | grep -m 2 y` and `yes | grep -q y` exit immediately.
        if (!ctx.in) return 1;
        std::string carry;
        std::uint8_t buf[65536];
        std::size_t lineno = 0;
        std::size_t matches = 0;
        bool stop = false;
        while (!stop && !ctx.is_cancelled()) {
            auto r = ctx.in->read(buf);
            if (r.bytes > 0) {
                carry.append(reinterpret_cast<const char*>(buf), r.bytes);
                std::size_t pos = 0;
                while (!stop) {
                    const auto nl = carry.find('\n', pos);
                    if (nl == std::string::npos) break;
                    ++lineno;
                    std::size_t trimmed_end = nl;
                    if (trimmed_end > pos && carry[trimmed_end - 1] == '\r') --trimmed_end;
                    std::string_view line(carry.data() + pos, trimmed_end - pos);
                    pos = nl + 1;

                    std::size_t mp = 0, ml = 0;
                    bool hit = match_line(line, mp, ml);
                    if (invert) hit = !hit;
                    if (!hit) continue;

                    any_match = true;
                    ++matches;
                    if (quiet) { stop = true; break; }
                    if (!count_only && !list_nomatch) {
                        std::string out_line;
                        if (show_num) out_line += std::to_string(lineno) + ":";
                        if (only_matching && !invert) out_line.append(line.data() + mp, ml);
                        else out_line.append(line.data(), line.size());
                        out_line.push_back('\n');
                        if (ctx.out) {
                            auto wr = ctx.out->write_str(out_line);
                            if (wr.err == ux::core::IoErr::BrokenPipe) { stop = true; break; }
                        }
                    }
                    if (max_count > 0 && matches >= max_count) { stop = true; break; }
                }
                if (pos > 0) carry.erase(0, pos);
            }
            if (r.err == ux::core::IoErr::Eof) {
                if (!stop && !carry.empty()) {
                    ++lineno;
                    std::size_t trimmed_end = carry.size();
                    if (trimmed_end > 0 && carry[trimmed_end - 1] == '\r') --trimmed_end;
                    std::string_view line(carry.data(), trimmed_end);
                    std::size_t mp = 0, ml = 0;
                    bool hit = match_line(line, mp, ml);
                    if (invert) hit = !hit;
                    if (hit) {
                        any_match = true;
                        ++matches;
                        if (!quiet && !count_only && !list_nomatch) {
                            std::string out_line;
                            if (show_num) out_line += std::to_string(lineno) + ":";
                            if (only_matching && !invert) out_line.append(line.data() + mp, ml);
                            else out_line.append(line.data(), line.size());
                            out_line.push_back('\n');
                            write_out(ctx, out_line);
                        }
                    }
                }
                break;
            }
            if (r.err != ux::core::IoErr::Ok) { err_rc = 1; break; }
        }
        if (ctx.is_cancelled()) return 130;
        if (count_only && !quiet) write_out(ctx, std::to_string(matches) + "\n");
        if (err_rc != 0) return err_rc;
        return any_match ? 0 : 1;
    }

    std::vector<std::wstring> files;
    for (const auto& t : targets) {
        collect_grep_files(resolve_path(ctx.cwd, t), recursive, files, ctx, err_rc);
    }

    // Parallel zero-alloc early-exit fast-path for literal -l / -q across multiple files.
    if (!use_regex && !invert && !word_match && (list_match || quiet) && files.size() >= 1) {
        const std::size_t n_files = files.size();
        const unsigned hw = std::thread::hardware_concurrency();
        const std::size_t n_workers = std::min<std::size_t>(
            n_files, std::max<std::size_t>(1, std::min<std::size_t>(hw ? hw : 4, 8)));

        std::atomic<std::size_t> next_idx{0};
        std::atomic<bool> found_any{false};
        std::atomic<bool> had_err{false};
        std::atomic<bool> stop_quiet{false};
        std::mutex out_mu;
        const std::size_t overlap = matcher.needle.size() > 1 ? matcher.needle.size() - 1 : 0;

        auto worker = [&]() {
            constexpr std::size_t kChunk = 64 * 1024;
            std::vector<char> buf(kChunk + overlap);
            while (!ctx.is_cancelled() && !stop_quiet.load(std::memory_order_relaxed)) {
                const std::size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
                if (idx >= n_files) break;
                const auto& f = files[idx];

                UniqueHandle h(CreateFileW(
                    long_path(f).c_str(),
                    GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr,
                    OPEN_EXISTING,
                    FILE_FLAG_SEQUENTIAL_SCAN,
                    nullptr));
                if (!h.valid()) {
                    had_err.store(true, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> lk(out_mu);
                    write_err(ctx, "cannot open '" + w2u8(f) + "'\n");
                    continue;
                }

                std::size_t carry = 0;
                DWORD got = 0;
                bool matched = false;
                while (!ctx.is_cancelled() && !stop_quiet.load(std::memory_order_relaxed) &&
                       ReadFile(h.h, buf.data() + carry, static_cast<DWORD>(kChunk), &got, nullptr) &&
                       got > 0) {
                    const std::size_t total = carry + got;
                    if (matcher.find(std::string_view(buf.data(), total)) != std::string_view::npos) {
                        matched = true;
                        break;
                    }
                    if (overlap > 0 && total >= overlap) {
                        std::memmove(buf.data(), buf.data() + total - overlap, overlap);
                        carry = overlap;
                    } else {
                        carry = total;
                    }
                }

                if (matched) {
                    found_any.store(true, std::memory_order_relaxed);
                    if (quiet) {
                        stop_quiet.store(true, std::memory_order_relaxed);
                    } else if (list_match) {
                        std::lock_guard<std::mutex> lk(out_mu);
                        write_out(ctx, w2u8(f) + "\n");
                    }
                }
            }
        };

        if (n_workers == 1) {
            worker();
        } else {
            std::vector<std::jthread> threads;
            threads.reserve(n_workers);
            for (std::size_t w = 0; w < n_workers; ++w) threads.emplace_back(worker);
        }
        if (ctx.is_cancelled()) return 130;
        if (quiet && found_any.load()) return 0;
        if (err_rc != 0 || had_err.load()) return 2;
        return found_any.load() ? 0 : 1;
    }

    const bool show_fn = !suppress_fn && (force_fn || files.size() > 1 || recursive);
    for (const auto& f : files) {
        if (ctx.is_cancelled()) return 130;
        std::string data;
        int frc = 0;
        if (!read_file_bytes(f, data, ctx, frc)) { err_rc = 2; continue; }
        process_data(data, w2u8(f), show_fn);
        if (quiet && any_match) return 0;
    }
    if (err_rc != 0) return err_rc;
    return any_match ? 0 : 1;
}

} // namespace ux::builtins::detail
