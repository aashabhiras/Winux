#include "internal.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace ux::builtins::detail {
namespace {

struct Range {
    std::size_t lo = 1; // 1-based inclusive
    std::size_t hi = static_cast<std::size_t>(-1); // inclusive
};

bool parse_ranges(std::string_view spec, std::vector<Range>& out) {
    if (spec.empty()) return false;
    std::size_t pos = 0;
    while (pos <= spec.size()) {
        auto comma = spec.find(',', pos);
        std::string_view tok = (comma == std::string_view::npos) ? spec.substr(pos) : spec.substr(pos, comma - pos);
        if (tok.empty()) return false;
        auto dash = tok.find('-');
        Range r;
        auto parse_num = [](std::string_view sv, std::size_t& v) -> bool {
            if (sv.empty()) return false;
            std::size_t acc = 0;
            for (char c : sv) {
                if (c < '0' || c > '9') return false;
                const auto d = static_cast<std::size_t>(c - '0');
                if (acc > (std::numeric_limits<std::size_t>::max() - d) / 10) return false;
                acc = acc * 10 + d;
            }
            if (acc == 0) return false;
            v = acc;
            return true;
        };
        if (dash == std::string_view::npos) {
            if (!parse_num(tok, r.lo)) return false;
            r.hi = r.lo;
        } else {
            auto left = tok.substr(0, dash);
            auto right = tok.substr(dash + 1);
            if (left.empty() && right.empty()) return false;
            r.lo = 1;
            r.hi = static_cast<std::size_t>(-1);
            if (!left.empty() && !parse_num(left, r.lo)) return false;
            if (!right.empty() && !parse_num(right, r.hi)) return false;
            if (r.lo > r.hi) return false;
        }
        out.push_back(r);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return !out.empty();
}

bool in_ranges(std::size_t idx1, const std::vector<Range>& rs) noexcept {
    for (const auto& r : rs) {
        if (idx1 >= r.lo && idx1 <= r.hi) return true;
    }
    return false;
}

bool read_file_raw(const std::wstring& path, std::string& out, ux::core::IoCtx& ctx, int& err_rc) {
    UniqueHandle h(CreateFileW(long_path(path).c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!h.valid()) {
        err_rc = ux::core::map_operand_error(GetLastError());
        return false;
    }
    std::uint8_t buf[65536];
    while (!ctx.is_cancelled()) {
        DWORD got = 0;
        if (!ReadFile(h.h, buf, sizeof(buf), &got, nullptr)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) break;
            err_rc = ux::core::map_operand_error(e);
            return false;
        }
        if (got == 0) break;
        out.append(reinterpret_cast<const char*>(buf), got);
    }
    return !ctx.is_cancelled();
}

std::string_view strip_nl(std::string_view s) noexcept {
    if (!s.empty() && s.back() == '\n') s.remove_suffix(1);
    if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
    return s;
}

bool eq_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

double parse_num_prefix(std::string_view s) noexcept {
    while (!s.empty() && (s[0] == ' ' || s[0] == '\t')) s.remove_prefix(1);
    if (s.empty()) return 0.0;
    std::string tmp(s);
    char* end = nullptr;
    return std::strtod(tmp.c_str(), &end);
}

std::string_view extract_field(std::string_view line, char delim, std::size_t col1, std::size_t end_col1) {
    if (col1 == 0) return line;
    std::size_t start = 0;
    std::size_t cur = 1;
    while (cur < col1) {
        auto p = line.find(delim, start);
        if (p == std::string_view::npos) return {};
        start = p + 1;
        ++cur;
    }
    if (end_col1 == 0) return line.substr(start);
    std::size_t stop = start;
    while (cur <= end_col1) {
        auto p = line.find(delim, stop);
        if (p == std::string_view::npos) return line.substr(start);
        stop = p;
        if (cur == end_col1) break;
        stop = p + 1;
        ++cur;
    }
    return line.substr(start, stop - start);
}

std::string hex_lower(const std::uint8_t* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

} // namespace

int cmd_cut(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool field_mode = false;
    bool char_mode = false;
    char delim = '\t';
    std::vector<Range> ranges;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        std::string a = w2u8(args[i]);
        if (a == "-d" && i + 1 < args.size()) {
            std::string d = w2u8(args[++i]);
            if (d.size() != 1) return 2;
            delim = d[0];
        } else if (a.starts_with("-d") && a.size() == 3) {
            delim = a[2];
        } else if (a == "-f" && i + 1 < args.size()) {
            field_mode = true;
            if (!parse_ranges(w2u8(args[++i]), ranges)) return 2;
        } else if (a.starts_with("-f") && a.size() > 2) {
            field_mode = true;
            if (!parse_ranges(a.substr(2), ranges)) return 2;
        } else if (a == "-c" && i + 1 < args.size()) {
            char_mode = true;
            if (!parse_ranges(w2u8(args[++i]), ranges)) return 2;
        } else if (a.starts_with("-c") && a.size() > 2) {
            char_mode = true;
            if (!parse_ranges(a.substr(2), ranges)) return 2;
        } else if (a.size() >= 2 && a[0] == '-') {
            return 2;
        } else {
            files.push_back(args[i]);
        }
    }
    if (field_mode == char_mode) return 2;

    auto process_data = [&](const std::string& data) {
        std::string out;
        out.reserve(data.size());
        std::size_t pos = 0;
        while (pos < data.size()) {
            auto nl = data.find('\n', pos);
            bool has_nl = (nl != std::string::npos);
            std::size_t end = has_nl ? nl : data.size();
            std::string_view line(data.data() + pos, end - pos);
            pos = has_nl ? nl + 1 : data.size();

            if (char_mode) {
                for (std::size_t k = 0; k < line.size(); ++k) {
                    if (in_ranges(k + 1, ranges)) out.push_back(line[k]);
                }
            } else {
                if (line.find(delim) == std::string_view::npos) {
                    out.append(line.data(), line.size());
                } else {
                    std::size_t fp = 0;
                    std::size_t idx = 1;
                    bool first = true;
                    while (true) {
                        auto d = line.find(delim, fp);
                        std::string_view fld = (d == std::string_view::npos) ? line.substr(fp) : line.substr(fp, d - fp);
                        if (in_ranges(idx, ranges)) {
                            if (!first) out.push_back(delim);
                            out.append(fld.data(), fld.size());
                            first = false;
                        }
                        if (d == std::string_view::npos) break;
                        fp = d + 1;
                        ++idx;
                    }
                }
            }
            if (has_nl) out.push_back('\n');
        }
        write_out(ctx, out);
    };

    if (files.empty()) {
        std::string data;
        if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
        process_data(data);
        return 0;
    }
    int rc = 0;
    for (const auto& f : files) {
        std::string data;
        int frc = 0;
        if (!read_file_raw(resolve_path(ctx.cwd, f), data, ctx, frc)) {
            write_err(ctx, "cut: " + w2u8(f) + ": cannot open\n");
            rc = frc;
            continue;
        }
        process_data(data);
    }
    return rc;
}

int cmd_sort(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool reverse = false;
    bool numeric = false;
    bool unique = false;
    char delim = '\0';
    std::size_t key_start = 0;
    std::size_t key_end = 0;
    bool key_num = false;
    bool key_rev = false;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        std::string a = w2u8(args[i]);
        if (a == "-t" && i + 1 < args.size()) {
            std::string d = w2u8(args[++i]);
            if (d.size() != 1) return 2;
            delim = d[0];
        } else if (a.starts_with("-t") && a.size() == 3) {
            delim = a[2];
        } else if (a == "-k" && i + 1 < args.size()) {
            key_start = 0;
            key_end = 0;
            key_num = false;
            key_rev = false;
            std::string k = w2u8(args[++i]);
            std::size_t p = 0;
            while (p < k.size() && k[p] >= '0' && k[p] <= '9') {
                const auto d = static_cast<std::size_t>(k[p++] - '0');
                if (key_start > (std::numeric_limits<std::size_t>::max() - d) / 10) return 2;
                key_start = key_start * 10 + d;
            }
            if (p < k.size() && k[p] == ',') {
                ++p;
                while (p < k.size() && k[p] >= '0' && k[p] <= '9') {
                    const auto d = static_cast<std::size_t>(k[p++] - '0');
                    if (key_end > (std::numeric_limits<std::size_t>::max() - d) / 10) return 2;
                    key_end = key_end * 10 + d;
                }
            }
            for (; p < k.size(); ++p) {
                if (k[p] == 'n') key_num = true;
                else if (k[p] == 'r') key_rev = true;
                else return 2;
            }
            if (key_start == 0) return 2;
        } else if (a.size() >= 2 && a[0] == '-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == 'r') reverse = true;
                else if (a[j] == 'n') numeric = true;
                else if (a[j] == 'u') unique = true;
                else return 2;
            }
        } else {
            files.push_back(args[i]);
        }
    }

    std::string combined;
    int rc = 0;
    if (files.empty()) {
        if (!read_all_from_reader(ctx.in, combined, ctx)) return 130;
    } else {
        for (const auto& f : files) {
            int frc = 0;
            if (!read_file_raw(resolve_path(ctx.cwd, f), combined, ctx, frc)) {
                write_err(ctx, "sort: cannot read '" + w2u8(f) + "'\n");
                rc = frc;
            } else if (!combined.empty() && combined.back() != '\n') {
                combined.push_back('\n');
            }
        }
    }

    std::vector<std::string_view> lines;
    std::size_t pos = 0;
    while (pos < combined.size()) {
        auto nl = combined.find('\n', pos);
        std::size_t end = (nl == std::string::npos) ? combined.size() : nl;
        lines.emplace_back(combined.data() + pos, end - pos);
        pos = (nl == std::string::npos) ? combined.size() : nl + 1;
    }

    const bool use_key = (key_start > 0);
    const char eff_delim = (delim != '\0') ? delim : ' ';
    const bool eff_num = use_key ? (key_num || numeric) : numeric;
    const bool eff_rev = use_key ? (key_rev || reverse) : reverse;

    auto key_of = [&](std::string_view l) -> std::string_view {
        return use_key ? extract_field(l, eff_delim, key_start, key_end) : l;
    };

    std::stable_sort(lines.begin(), lines.end(), [&](std::string_view a, std::string_view b) {
        std::string_view ka = key_of(a);
        std::string_view kb = key_of(b);
        int cmp = 0;
        if (eff_num) {
            double na = parse_num_prefix(ka);
            double nb = parse_num_prefix(kb);
            if (na < nb) cmp = -1;
            else if (na > nb) cmp = 1;
            else cmp = a.compare(b);
        } else {
            cmp = ka.compare(kb);
            if (cmp == 0 && use_key) cmp = a.compare(b);
        }
        return eff_rev ? (cmp > 0) : (cmp < 0);
    });

    if (unique) {
        auto last = std::unique(lines.begin(), lines.end(), [&](std::string_view a, std::string_view b) {
            std::string_view ka = key_of(a);
            std::string_view kb = key_of(b);
            if (eff_num) return parse_num_prefix(ka) == parse_num_prefix(kb);
            return ka == kb;
        });
        lines.erase(last, lines.end());
    }

    std::string out;
    out.reserve(combined.size() + 16);
    for (auto l : lines) {
        out.append(l.data(), l.size());
        out.push_back('\n');
    }
    write_out(ctx, out);
    return rc;
}

int cmd_uniq(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool count = false;
    bool dupes = false;
    bool uniq_only = false;
    bool icase = false;
    std::vector<std::wstring> files;

    for (std::size_t i = 1; i < args.size(); ++i) {
        std::string a = w2u8(args[i]);
        if (a.size() >= 2 && a[0] == '-' && a != "-") {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == 'c') count = true;
                else if (a[j] == 'd') dupes = true;
                else if (a[j] == 'u') uniq_only = true;
                else if (a[j] == 'i') icase = true;
                else return 2;
            }
        } else {
            files.push_back(args[i]);
        }
    }

    std::string data;
    if (files.empty() || files[0] == L"-") {
        if (!read_all_from_reader(ctx.in, data, ctx)) return 130;
    } else {
        int frc = 0;
        if (!read_file_raw(resolve_path(ctx.cwd, files[0]), data, ctx, frc)) {
            write_err(ctx, "uniq: " + w2u8(files[0]) + ": No such file or directory\n");
            return frc;
        }
    }

    std::string out;
    std::size_t pos = 0;
    bool has_prev = false;
    std::string_view prev_line;
    std::size_t run_count = 0;

    auto flush = [&]() {
        if (!has_prev) return;
        if (dupes && run_count < 2) return;
        if (uniq_only && run_count != 1) return;
        if (count) {
            std::string num = std::to_string(run_count);
            if (num.size() < 7) out.append(7 - num.size(), ' ');
            out += num;
            out.push_back(' ');
        }
        out.append(prev_line.data(), prev_line.size());
        out.push_back('\n');
    };

    while (pos < data.size()) {
        auto nl = data.find('\n', pos);
        std::size_t end = (nl == std::string::npos) ? data.size() : nl;
        std::string_view cur(data.data() + pos, end - pos);
        pos = (nl == std::string::npos) ? data.size() : nl + 1;
        bool same = has_prev && (icase ? eq_ci(strip_nl(prev_line), strip_nl(cur)) : (prev_line == cur));
        if (same) {
            ++run_count;
        } else {
            flush();
            has_prev = true;
            prev_line = cur;
            run_count = 1;
        }
    }
    flush();
    write_out(ctx, out);
    return 0;
}

int cmd_tee(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool append = false;
    std::vector<std::wstring> files;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == L"-a") append = true;
        else if (args[i].size() >= 2 && args[i][0] == L'-') return 2;
        else files.push_back(args[i]);
    }

    int rc = 0;
    std::vector<UniqueHandle> handles;
    handles.reserve(files.size());
    for (const auto& f : files) {
        std::wstring full = (f == L"/dev/null") ? L"NUL" : resolve_path(ctx.cwd, f);
        HANDLE h = CreateFileW(long_path(full).c_str(), GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, append ? OPEN_ALWAYS : CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            write_err(ctx, "tee: " + w2u8(f) + ": cannot open for writing\n");
            rc = 1;
            continue;
        }
        if (append) {
            LARGE_INTEGER zero{};
            SetFilePointerEx(h, zero, nullptr, FILE_END);
        }
        handles.emplace_back(h);
    }

    if (!ctx.in) return rc;
    std::uint8_t buf[65536];
    bool out_alive = true;
    while (!ctx.is_cancelled()) {
        auto r = ctx.in->read(buf);
        if (r.bytes > 0) {
            for (const auto& uh : handles) {
                DWORD w = 0;
                const DWORD want = static_cast<DWORD>(r.bytes);
                if (!WriteFile(uh.h, buf, want, &w, nullptr) || w != want) {
                    write_err(ctx, "tee: write error\n");
                    rc = 1;
                }
            }
            if (out_alive && ctx.out) {
                auto wr = ctx.out->write(std::span<const std::uint8_t>(buf, r.bytes));
                if (wr.err == ux::core::IoErr::BrokenPipe) out_alive = false;
            }
        }
        if (r.err == ux::core::IoErr::Eof) break;
        if (r.err != ux::core::IoErr::Ok) break;
    }
    return ctx.is_cancelled() ? 130 : rc;
}

int cmd_sha256sum(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return 1;
    }
    DWORD obj_len = 0, cb = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb, 0) != 0 ||
        obj_len == 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        write_err(ctx, "sha256sum: failed to query hash object size\n");
        return 1;
    }

    auto hash_stream = [&](auto read_fn, std::string& hex_out) -> bool {
        std::vector<UCHAR> obj(obj_len);
        BCRYPT_HASH_HANDLE hh = nullptr;
        if (BCryptCreateHash(alg, &hh, obj.data(), obj_len, nullptr, 0, 0) != 0) return false;
        std::uint8_t buf[65536];
        bool ok = true;
        while (!ctx.is_cancelled()) {
            std::size_t got = 0;
            bool eof = false;
            if (!read_fn(buf, sizeof(buf), got, eof)) { ok = false; break; }
            if (got > 0 && BCryptHashData(hh, buf, static_cast<ULONG>(got), 0) != 0) { ok = false; break; }
            if (eof) break;
        }
        std::uint8_t digest[32] = {};
        if (ok && BCryptFinishHash(hh, digest, sizeof(digest), 0) == 0) {
            hex_out = hex_lower(digest, sizeof(digest));
        } else {
            ok = false;
        }
        BCryptDestroyHash(hh);
        return ok;
    };

    std::vector<std::wstring> files;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i].size() >= 2 && args[i][0] == L'-' && args[i] != L"-") {
            BCryptCloseAlgorithmProvider(alg, 0);
            return 2;
        }
        files.push_back(args[i]);
    }

    const bool emit_wsl_paths = [&]() {
        auto it = ctx.env.find("UX_EMIT_WSL_PATHS");
        return it != ctx.env.end() && it->second == "1";
    }();

    int rc = 0;
    if (files.empty()) {
        std::string hex;
        if (hash_stream([&](std::uint8_t* b, std::size_t cap, std::size_t& got, bool& eof) {
            if (!ctx.in) { got = 0; eof = true; return true; }
            auto r = ctx.in->read(std::span<std::uint8_t>(b, cap));
            got = r.bytes;
            eof = (r.err == ux::core::IoErr::Eof);
            return r.err == ux::core::IoErr::Ok || r.err == ux::core::IoErr::Eof;
        }, hex)) {
            write_out(ctx, hex + "  -\n");
        } else {
            rc = 1;
        }
    } else {
        for (const auto& f : files) {
            if (f == L"-") {
                std::string hex;
                if (hash_stream([&](std::uint8_t* b, std::size_t cap, std::size_t& got, bool& eof) {
                    if (!ctx.in) { got = 0; eof = true; return true; }
                    auto r = ctx.in->read(std::span<std::uint8_t>(b, cap));
                    got = r.bytes;
                    eof = (r.err == ux::core::IoErr::Eof);
                    return r.err == ux::core::IoErr::Ok || r.err == ux::core::IoErr::Eof;
                }, hex)) {
                    write_out(ctx, hex + "  -\n");
                } else {
                    rc = 1;
                }
                continue;
            }
            std::wstring full = resolve_path(ctx.cwd, f);
            UniqueHandle h(CreateFileW(long_path(full).c_str(), GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!h.valid()) {
                write_err(ctx, "sha256sum: " + w2u8(f) + ": No such file or directory\n");
                rc = 1;
                continue;
            }
            std::string hex;
            if (hash_stream([&](std::uint8_t* b, std::size_t cap, std::size_t& got, bool& eof) {
                DWORD g = 0;
                if (!ReadFile(h.h, b, static_cast<DWORD>(cap), &g, nullptr)) return false;
                got = g;
                eof = (g == 0);
                return true;
            }, hex)) {
                std::string disp = w2u8(f);
                std::replace(disp.begin(), disp.end(), '\\', '/');
                if (emit_wsl_paths && disp.size() >= 3 &&
                    std::isalpha(static_cast<unsigned char>(disp[0])) && disp[1] == ':' && disp[2] == '/') {
                    const char drv = static_cast<char>(std::tolower(static_cast<unsigned char>(disp[0])));
                    disp = std::string("/mnt/") + drv + disp.substr(2);
                }
                write_out(ctx, hex + "  " + disp + "\n");
            } else {
                write_err(ctx, "sha256sum: " + w2u8(f) + ": read error\n");
                rc = 1;
            }
        }
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return rc;
}

} // namespace ux::builtins::detail
