#include "internal.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace ux::builtins::detail {
namespace {

bool parse_i64(std::string_view s, long long& out) {
    if (s.empty()) return false;
    std::string tmp(s);
    char* end = nullptr;
    errno = 0;
    long long v = std::strtoll(tmp.c_str(), &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    out = v;
    return true;
}

std::string expand_tr_set(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            if (n == 'n') c = '\n';
            else if (n == 't') c = '\t';
            else if (n == 'r') c = '\r';
            else if (n == '\\') c = '\\';
            else c = n;
        }
        if (i + 2 < s.size() && s[i + 1] == '-') {
            char end_c = s[i + 2];
            if (end_c == '\\' && i + 3 < s.size()) {
                char n = s[i + 3];
                if (n == 'n') end_c = '\n';
                else if (n == 't') end_c = '\t';
                else if (n == 'r') end_c = '\r';
                else end_c = n;
                i += 3;
            } else {
                i += 2;
            }
            const auto lo = static_cast<unsigned char>(c);
            const auto hi = static_cast<unsigned char>(end_c);
            if (lo <= hi) {
                for (unsigned int ch = lo; ch <= hi; ++ch) {
                    out.push_back(static_cast<char>(ch));
                }
            } else {
                out.push_back(c);
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

} // namespace

int cmd_true(const std::vector<std::wstring>&, ux::core::IoCtx&) {
    return 0;
}

int cmd_false(const std::vector<std::wstring>&, ux::core::IoCtx&) {
    return 1;
}

int cmd_whoami(const std::vector<std::wstring>&, ux::core::IoCtx& ctx) {
    wchar_t buf[256] = {};
    DWORD n = GetEnvironmentVariableW(L"USERNAME", buf, 256);
    if (n > 0 && n < 256) {
        write_out(ctx, w2u8(std::wstring_view(buf, n)) + "\n");
        return 0;
    }
    n = 256;
    if (GetUserNameW(buf, &n) && n > 1) {
        write_out(ctx, w2u8(std::wstring_view(buf, n - 1)) + "\n");
        return 0;
    }
    return 1;
}

int cmd_hostname(const std::vector<std::wstring>&, ux::core::IoCtx& ctx) {
    wchar_t buf[256] = {};
    DWORD n = 256;
    if (GetComputerNameExW(ComputerNameDnsHostname, buf, &n) && n > 0) {
        write_out(ctx, w2u8(std::wstring_view(buf, n)) + "\n");
        return 0;
    }
    return 1;
}

int cmd_nproc(const std::vector<std::wstring>&, ux::core::IoCtx& ctx) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (n == 0) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        n = si.dwNumberOfProcessors;
    }
    write_out(ctx, std::to_string(n > 0 ? n : 1) + "\n");
    return 0;
}

int cmd_basename(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 2) {
        write_err(ctx, "basename: missing operand\n");
        return 1;
    }
    std::string p = w2u8(args[1]);
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    if (p != "/") {
        auto pos = p.find_last_of('/');
        if (pos != std::string::npos) p = p.substr(pos + 1);
    }
    if (args.size() >= 3) {
        std::string sfx = w2u8(args[2]);
        if (!sfx.empty() && p.size() > sfx.size() && p.ends_with(sfx)) {
            p.resize(p.size() - sfx.size());
        }
    }
    write_out(ctx, p + "\n");
    return 0;
}

int cmd_dirname(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 2) {
        write_err(ctx, "dirname: missing operand\n");
        return 1;
    }
    std::string p = w2u8(args[1]);
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    if (p == "/") {
        write_out(ctx, "/\n");
        return 0;
    }
    auto pos = p.find_last_of('/');
    if (pos == std::string::npos) {
        write_out(ctx, ".\n");
        return 0;
    }
    if (pos == 0) {
        write_out(ctx, "/\n");
        return 0;
    }
    p.resize(pos);
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    write_out(ctx, p + "\n");
    return 0;
}

int cmd_seq(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 2 || args.size() > 4) return 2;
    long long first = 1, step = 1, last = 1;
    if (args.size() == 2) {
        if (!parse_i64(w2u8(args[1]), last)) return 2;
    } else if (args.size() == 3) {
        if (!parse_i64(w2u8(args[1]), first) || !parse_i64(w2u8(args[2]), last)) return 2;
    } else {
        if (!parse_i64(w2u8(args[1]), first) || !parse_i64(w2u8(args[2]), step) || !parse_i64(w2u8(args[3]), last)) return 2;
        if (step == 0) {
            write_err(ctx, "seq: zero increment\n");
            return 1;
        }
    }
    std::string buf;
    buf.reserve(4096);
    if (step > 0) {
        for (long long v = first; v <= last; ) {
            if (ctx.is_cancelled()) return 130;
            buf += std::to_string(v);
            buf.push_back('\n');
            if (buf.size() >= 32768) { write_out(ctx, buf); buf.clear(); }
            if (v > std::numeric_limits<long long>::max() - step) break;
            v += step;
        }
    } else {
        for (long long v = first; v >= last; ) {
            if (ctx.is_cancelled()) return 130;
            buf += std::to_string(v);
            buf.push_back('\n');
            if (buf.size() >= 32768) { write_out(ctx, buf); buf.clear(); }
            if (v < std::numeric_limits<long long>::min() - step) break;
            v += step;
        }
    }
    if (!buf.empty()) write_out(ctx, buf);
    return 0;
}

int cmd_expr(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() != 4) return 2;
    long long a = 0, b = 0;
    if (!parse_i64(w2u8(args[1]), a) || !parse_i64(w2u8(args[3]), b)) return 2;
    std::string op = w2u8(args[2]);
    long long res = 0;
    if (op == "+") res = a + b;
    else if (op == "-") res = a - b;
    else if (op == "*") res = a * b;
    else if (op == "/") {
        if (b == 0) { write_err(ctx, "expr: division by zero\n"); return 2; }
        if (a == std::numeric_limits<long long>::min() && b == -1) {
            write_err(ctx, "expr: integer overflow\n");
            return 2;
        }
        res = a / b;
    } else if (op == "%") {
        if (b == 0) { write_err(ctx, "expr: division by zero\n"); return 2; }
        if (a == std::numeric_limits<long long>::min() && b == -1) {
            write_err(ctx, "expr: integer overflow\n");
            return 2;
        }
        res = a % b;
    } else {
        return 2;
    }
    write_out(ctx, std::to_string(res) + "\n");
    return res == 0 ? 1 : 0;
}

int cmd_tr(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool del = false;
    bool squeeze = false;
    std::size_t idx = 1;
    while (idx < args.size() && args[idx].size() >= 2 && args[idx][0] == L'-') {
        for (std::size_t j = 1; j < args[idx].size(); ++j) {
            if (args[idx][j] == L'd') del = true;
            else if (args[idx][j] == L's') squeeze = true;
            else return 2;
        }
        ++idx;
    }
    if (idx >= args.size()) return 1;
    std::string s1 = expand_tr_set(w2u8(args[idx++]));
    std::string s2;
    if (!del && idx < args.size()) {
        s2 = expand_tr_set(w2u8(args[idx++]));
    }
    if (idx < args.size()) return 2;

    std::array<bool, 256> in_s1{};
    std::array<unsigned char, 256> map{};
    for (int i = 0; i < 256; ++i) map[i] = static_cast<unsigned char>(i);
    for (std::size_t i = 0; i < s1.size(); ++i) {
        const auto c = static_cast<unsigned char>(s1[i]);
        in_s1[c] = true;
        if (!del && !s2.empty()) {
            const auto rep = static_cast<unsigned char>(s2[std::min(i, s2.size() - 1)]);
            map[c] = rep;
        }
    }
    std::array<bool, 256> sq_set{};
    if (squeeze) {
        const std::string& target = (!del && !s2.empty()) ? s2 : s1;
        for (char ch : target) sq_set[static_cast<unsigned char>(ch)] = true;
    }

    if (!ctx.in) return 0;
    std::uint8_t ibuf[65536];
    std::string obuf;
    obuf.reserve(65536);
    bool have_prev = false;
    unsigned char prev = 0;
    while (true) {
        if (ctx.is_cancelled()) return 130;
        auto r = ctx.in->read(ibuf);
        if (r.bytes > 0) {
            obuf.clear();
            for (std::size_t i = 0; i < r.bytes; ++i) {
                unsigned char c = ibuf[i];
                if (del && in_s1[c]) continue;
                unsigned char out_c = del ? c : map[c];
                if (squeeze && have_prev && out_c == prev && sq_set[out_c]) continue;
                obuf.push_back(static_cast<char>(out_c));
                prev = out_c;
                have_prev = true;
            }
            if (!obuf.empty() && ctx.out) {
                auto wr = ctx.out->write_str(obuf);
                if (wr.err == ux::core::IoErr::BrokenPipe) return 0;
            }
        }
        if (r.err == ux::core::IoErr::Eof) break;
        if (r.err != ux::core::IoErr::Ok) {
            write_err(ctx, "tr: read error\n");
            return 1;
        }
    }
    return 0;
}

int cmd_date(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    std::time_t now = std::time(nullptr);
    std::tm lt{};
    if (localtime_s(&lt, &now) != 0) return 1;
    std::string fmt = "%a %b %e %H:%M:%S %Z %Y";
    if (args.size() == 2) {
        std::string a = w2u8(args[1]);
        if (!a.starts_with("+")) return 2;
        fmt = a.substr(1);
    } else if (args.size() > 2) {
        return 2;
    }
    char out[512];
    if (fmt == "%s") {
        write_out(ctx, std::to_string(static_cast<long long>(now)) + "\n");
        return 0;
    }
    std::size_t len = std::strftime(out, sizeof(out), fmt.c_str(), &lt);
    if (len == 0 && !fmt.empty()) {
        write_err(ctx, "date: invalid or too-long format\n");
        return 1;
    }
    write_out(ctx, std::string(out, len) + "\n");
    return 0;
}

int cmd_printf(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 2) {
        write_err(ctx, "printf: missing operand\n");
        return 1;
    }
    const std::string fmt = w2u8(args[1]);
    std::vector<std::string> vals;
    vals.reserve(args.size() - 2);
    for (std::size_t i = 2; i < args.size(); ++i) vals.push_back(w2u8(args[i]));

    auto hex_digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    std::size_t vi = 0;
    int rc = 0;
    std::string out;
    out.reserve(fmt.size() + 32);
    bool first_pass = true;
    while (first_pass || vi < vals.size()) {
        first_pass = false;
        const std::size_t start_vi = vi;
        for (std::size_t i = 0; i < fmt.size(); ++i) {
            char c = fmt[i];
            if (c == '\\' && i + 1 < fmt.size()) {
                char n = fmt[++i];
                if (n == 'n') out.push_back('\n');
                else if (n == 't') out.push_back('\t');
                else if (n == 'r') out.push_back('\r');
                else if (n == 'a') out.push_back('\a');
                else if (n == 'b') out.push_back('\b');
                else if (n == 'f') out.push_back('\f');
                else if (n == 'v') out.push_back('\v');
                else if (n == '\\') out.push_back('\\');
                else if (n == '"') out.push_back('"');
                else if (n == '\'') out.push_back('\'');
                else if (n == '0') {
                    int val = 0;
                    for (int k = 0; k < 3 && i + 1 < fmt.size() && fmt[i + 1] >= '0' && fmt[i + 1] <= '7'; ++k) {
                        val = val * 8 + (fmt[++i] - '0');
                    }
                    out.push_back(static_cast<char>(val & 0xFF));
                } else if (n == 'x' && i + 1 < fmt.size() && hex_digit(fmt[i + 1]) >= 0) {
                    int val = hex_digit(fmt[++i]);
                    if (i + 1 < fmt.size() && hex_digit(fmt[i + 1]) >= 0) val = val * 16 + hex_digit(fmt[++i]);
                    out.push_back(static_cast<char>(val & 0xFF));
                } else {
                    out.push_back('\\');
                    out.push_back(n);
                }
            } else if (c == '%' && i + 1 < fmt.size()) {
                char spec = fmt[++i];
                if (spec == '%') {
                    out.push_back('%');
                    continue;
                }
                const std::string& arg = (vi < vals.size()) ? vals[vi++] : std::string();
                if (spec == 's') {
                    out += arg;
                } else if (spec == 'c') {
                    if (!arg.empty()) out.push_back(arg[0]);
                } else if (spec == 'd' || spec == 'i') {
                    long long v = 0;
                    if (!arg.empty()) {
                        char* end = nullptr;
                        errno = 0;
                        v = std::strtoll(arg.c_str(), &end, 10);
                        if (errno == ERANGE || end == arg.c_str() || *end != '\0') {
                            write_err(ctx, "printf: '" + arg + "': invalid number\n");
                            rc = 1;
                        }
                    }
                    out += std::to_string(v);
                } else if (spec == 'u') {
                    unsigned long long v = 0;
                    if (!arg.empty()) {
                        char* end = nullptr;
                        errno = 0;
                        v = std::strtoull(arg.c_str(), &end, 10);
                        if (errno == ERANGE || end == arg.c_str() || *end != '\0') {
                            write_err(ctx, "printf: '" + arg + "': invalid number\n");
                            rc = 1;
                        }
                    }
                    out += std::to_string(v);
                } else if (spec == 'x' || spec == 'X') {
                    unsigned long long v = 0;
                    if (!arg.empty()) {
                        char* end = nullptr;
                        errno = 0;
                        v = std::strtoull(arg.c_str(), &end, 10);
                        if (errno == ERANGE || end == arg.c_str() || *end != '\0') {
                            write_err(ctx, "printf: '" + arg + "': invalid number\n");
                            rc = 1;
                        }
                    }
                    char buf[32];
                    int len = std::snprintf(buf, sizeof(buf), spec == 'x' ? "%llx" : "%llX", v);
                    if (len > 0) out.append(buf, static_cast<std::size_t>(len));
                } else {
                    return 2;
                }
            } else {
                out.push_back(c);
            }
        }
        if (vi == start_vi) break; // format consumed no args
    }
    write_out(ctx, out);
    return rc;
}

} // namespace ux::builtins::detail
