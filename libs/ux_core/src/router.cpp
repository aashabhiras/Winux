#include "ux/core/router.hpp"

#include <algorithm>
#include <cctype>

namespace ux::core {
namespace {

bool eq_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) return false;
    }
    return true;
}

bool char_in(char c, std::string_view set) noexcept {
    return set.find(c) != std::string_view::npos;
}

bool is_tier1_cmd(std::string_view name) noexcept {
    static constexpr std::string_view kTier1[] = {
        "pwd", "echo", "cat", "head", "tail", "wc", "ls",
        "cp", "mv", "rm", "mkdir", "touch", "which", "grep", "find", "chmod",
        "true", "false", "whoami", "hostname", "nproc", "basename", "dirname",
        "seq", "expr", "tr", "date",
        "cut", "sort", "uniq", "tee", "sha256sum", "printf",
    };
    for (auto c : kTier1) {
        if (name == c) return true;
    }
    return false;
}

bool is_tier2_cmd(std::string_view name) noexcept {
    static constexpr std::string_view kTier2[] = {
        "ps", "kill", "df", "free", "uptime", "uname", "ip", "ss",
        "xdg-open", "open", "pbcopy", "pbpaste", "xclip",
    };
    for (auto c : kTier2) {
        if (name == c) return true;
    }
    return false;
}

bool ends_with_exe_ci(std::string_view name) noexcept {
    return name.size() > 4 && eq_ci(name.substr(name.size() - 4), ".exe");
}

bool check_short_flags(std::string_view arg, std::string_view allowed) noexcept {
    for (std::size_t i = 1; i < arg.size(); ++i) {
        if (!char_in(arg[i], allowed)) return false;
    }
    return true;
}

bool flags_allowed_tier1(std::string_view cmd, const std::vector<Word>& argv) noexcept {
    std::string_view short_ok;
    if (cmd == "pwd") short_ok = "LP";
    else if (cmd == "echo") short_ok = "neE";
    else if (cmd == "cat") short_ok = "nbs";
    else if (cmd == "head") short_ok = "ncqv";
    else if (cmd == "tail") short_ok = "nc";
    else if (cmd == "wc") short_ok = "lwcm";
    else if (cmd == "ls") short_ok = "aAlh1RdF";
    else if (cmd == "cp") short_ok = "rRfnv";
    else if (cmd == "mv") short_ok = "fnv";
    else if (cmd == "rm") short_ok = "rRfvd";
    else if (cmd == "mkdir") short_ok = "pv";
    else if (cmd == "touch") short_ok = "cam";
    else if (cmd == "which") short_ok = "a";
    else if (cmd == "chmod") {
        // Basic octal mode only (e.g. chmod 0755 file); symbolic/recursive modes fall back to Tier 3.
        if (argv.size() < 3) return false;
        const auto& mode = argv[1].text;
        if (mode.size() < 3 || mode.size() > 4) return false;
        for (char c : mode) {
            if (c < '0' || c > '7') return false;
        }
        for (std::size_t i = 2; i < argv.size(); ++i) {
            if (!argv[i].text.empty() && argv[i].text[0] == '-') return false;
        }
        return true;
    }
    else if (cmd == "grep") short_ok = "ivnclLqrRFEwoHhm";
    else if (cmd == "true" || cmd == "false" || cmd == "whoami" || cmd == "hostname" || cmd == "nproc") {
        return argv.size() == 1;
    } else if (cmd == "basename" || cmd == "dirname") {
        if (argv.size() < 2 || argv.size() > (cmd == "basename" ? 3u : 2u)) return false;
        return !argv[1].text.starts_with("-");
    } else if (cmd == "seq") {
        if (argv.size() < 2 || argv.size() > 4) return false;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            std::size_t p = (!a.empty() && (a[0] == '-' || a[0] == '+')) ? 1 : 0;
            if (p >= a.size()) return false;
            for (; p < a.size(); ++p) {
                if (a[p] < '0' || a[p] > '9') return false;
            }
        }
        return true;
    } else if (cmd == "expr") {
        if (argv.size() != 4) return false;
        const auto& op = argv[2].text;
        return op == "+" || op == "-" || op == "*" || op == "/" || op == "%";
    } else if (cmd == "tr") {
        std::size_t i = 1;
        bool del = false;
        while (i < argv.size() && argv[i].text.size() >= 2 && argv[i].text[0] == '-') {
            if (!check_short_flags(argv[i].text, "ds")) return false;
            if (argv[i].text.find('d') != std::string::npos) del = true;
            ++i;
        }
        for (std::size_t k = i; k < argv.size(); ++k) {
            if (argv[k].text.find("[:") != std::string::npos) return false; // POSIX classes -> Tier 3
        }
        const std::size_t rem = argv.size() - i;
        return del ? (rem == 1) : (rem == 2);
    } else if (cmd == "date") {
        if (argv.size() == 1) return true;
        if (argv.size() == 2 && argv[1].text.starts_with("+")) {
            // Skip Linux-specific nanosecond/zone flags like %N or %:z
            return argv[1].text.find("%N") == std::string::npos &&
                   argv[1].text.find("%:") == std::string::npos;
        }
        return false;
    } else if (cmd == "cut") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a == "-d" || a == "-f" || a == "-c") { ++i; continue; }
            if (a.starts_with("-d") || a.starts_with("-f") || a.starts_with("-c")) continue;
            if (a.starts_with("-")) return false;
        }
        return argv.size() >= 2;
    } else if (cmd == "sort") {
        int key_count = 0;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a == "-t") { ++i; continue; }
            if (a == "-k") {
                if (++key_count > 1) return false; // multi-key sort -> Tier 3 GNU sort
                ++i;
                continue;
            }
            if (a.starts_with("-t") && a.size() == 3) continue;
            if (a.size() >= 2 && a[0] == '-' && !check_short_flags(a, "rnu")) return false;
        }
        return true;
    } else if (cmd == "uniq") {
        std::size_t pos_args = 0;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.size() >= 2 && a[0] == '-' && a != "-") {
                if (!check_short_flags(a, "cdui")) return false;
            } else {
                ++pos_args;
            }
        }
        return pos_args <= 1; // uniq INPUT OUTPUT must route to Tier 3 GNU uniq
    } else if (cmd == "tee") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.starts_with("-") && a != "-a") return false;
        }
        return true;
    } else if (cmd == "sha256sum") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.starts_with("-") && a != "-") return false;
        }
        return true;
    } else if (cmd == "printf") {
        if (argv.size() < 2) return false;
        const std::string& f = argv[1].text;
        if (f.starts_with("-")) return false;
        for (std::size_t i = 0; i < f.size(); ++i) {
            if (f[i] == '%') {
                if (i + 1 >= f.size()) return false;
                char s = f[++i];
                if (s != '%' && s != 's' && s != 'c' && s != 'd' && s != 'i' && s != 'u' && s != 'x' && s != 'X') {
                    return false; // width/precision/float/exotic -> Tier 3
                }
            }
        }
        return true;
    }
    else if (cmd == "find") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (!a.empty() && a[0] == '-' && a != "-") {
                if (a != "-name" && a != "-iname" && a != "-type" &&
                    a != "-maxdepth" && a != "-mindepth" && a != "-size" &&
                    a != "-print" && a != "-print0") {
                    return false;
                }
            }
        }
        return true;
    }

    for (std::size_t i = 1; i < argv.size(); ++i) {
        const auto& a = argv[i].text;
        if (a == "--") break;
        if (a.starts_with("--")) {
            if ((cmd == "ls" || cmd == "grep") &&
                (a == "--color" || a.starts_with("--color="))) {
                continue;
            }
            return false;
        }
        if (a.size() >= 2 && a[0] == '-') {
            if ((cmd == "head" || cmd == "tail") && (a[1] == 'n' || a[1] == 'c')) {
                if (a.size() != 2 || i + 1 >= argv.size()) return false;
                std::string_view val = argv[i + 1].text;
                if (val.empty()) return false;
                if (a[1] == 'n') {
                    if (cmd == "head" && val.starts_with("-")) val.remove_prefix(1);
                    else if (cmd == "tail" && val.starts_with("+")) val.remove_prefix(1);
                }
                if (val.empty()) return false;
                for (char ch : val) {
                    if (ch < '0' || ch > '9') return false;
                }
                ++i;
                continue;
            }
            if (!check_short_flags(a, short_ok)) return false;
            if (cmd == "grep" && a == "-m") {
                ++i;
            }
        }
    }
    return true;
}

bool flags_allowed_tier2(std::string_view cmd, const std::vector<Word>& argv) noexcept {
    if (cmd == "ps") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a == "aux" || a == "-ef" || a == "--host" ||
                a == "--all" || a == "--no-headers") {
                continue;
            }
            return false;
        }
        return true;
    }
    if (cmd == "kill") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a == "-9" || a == "-KILL" || a == "-15" || a == "-TERM" || a == "-l") continue;
            if (a.starts_with("-")) return false;
        }
        return true;
    }
    if (cmd == "df") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.size() >= 2 && a[0] == '-' && !check_short_flags(a, "hHkPT")) return false;
        }
        return true;
    }
    if (cmd == "free") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.size() >= 2 && a[0] == '-' && !check_short_flags(a, "hbkmg")) return false;
        }
        return true;
    }
    if (cmd == "uptime") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.size() >= 2 && a[0] == '-' && !check_short_flags(a, "ps")) return false;
        }
        return true;
    }
    if (cmd == "uname") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.size() >= 2 && a[0] == '-' && !check_short_flags(a, "asnrvmo")) return false;
        }
        return true;
    }
    if (cmd == "ip") {
        if (argv.size() < 2) return false;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a == "addr" || a == "a" || a == "show" || a == "-br") continue;
            return false;
        }
        return true;
    }
    if (cmd == "ss") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a.size() >= 2 && a[0] == '-' && !check_short_flags(a, "tulnpa")) return false;
        }
        return true;
    }
    if (cmd == "xclip") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            const auto& a = argv[i].text;
            if (a == "-o" || a == "-sel" || a == "-selection" || a == "clip" || a == "clipboard")
                continue;
            return false;
        }
        return true;
    }
    return true;
}

} // namespace

RouteDecision route_command(
    const SimpleCommand& cmd,
    std::string_view /*cwd*/,
    PathKind cwd_kind,
    std::string_view default_distro) {
    RouteDecision d;
    if (cmd.argv.empty()) {
        d.tier = Tier::Tier3Wsl;
        d.reason = "empty command";
        return d;
    }

    const std::string_view name = cmd.argv[0].text;
    bool has_ntfs = false;
    bool has_ext4 = (cwd_kind == PathKind::WslExt4);

    for (std::size_t i = 1; i < cmd.argv.size(); ++i) {
        const auto& a = cmd.argv[i].text;
        if (auto unc = parse_wsl_unc(a)) {
            has_ext4 = true;
            if (!eq_ci(unc->distro, default_distro)) {
                d.tier = Tier::Tier3Wsl;
                d.target_distro = unc->distro;
                d.reason = "non-default wsl distro";
                return d;
            }
            continue;
        }
        if (a == "/dev/null") continue; // Handled natively as NUL in Tier 1 (e.g. tee /dev/null)
        const PathKind pk = classify_path(a, cwd_kind);
        if (pk == PathKind::Ntfs) has_ntfs = true;
        if (pk == PathKind::WslExt4) has_ext4 = true;
    }

    if (has_ntfs && has_ext4) {
        d.tier = Tier::Tier3Wsl;
        d.reason = "mixed ntfs+ext4 boundary";
        return d;
    }

    if (is_tier2_cmd(name)) {
        if (!flags_allowed_tier2(name, cmd.argv)) {
            d.tier = Tier::Tier3Wsl;
            d.reason = "unsupported tier2 flag";
            return d;
        }
        d.tier = Tier::Tier2Win32;
        d.reason = "tier2 win32 translator";
        return d;
    }

    if (is_tier1_cmd(name)) {
        if (has_ext4) {
            d.tier = Tier::Tier3Wsl;
            d.reason = "ext4 locality";
            return d;
        }
        if (!flags_allowed_tier1(name, cmd.argv)) {
            d.tier = Tier::Tier3Wsl;
            d.reason = "unsupported tier1 flag";
            return d;
        }
        d.tier = Tier::Tier1Builtin;
        d.reason = "tier1 ntfs builtin";
        return d;
    }

    if (ends_with_exe_ci(name)) {
        const bool is_explicit_wsl =
            (name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos) &&
            classify_path(name, cwd_kind) == PathKind::WslExt4;
        if (!is_explicit_wsl) {
            d.tier = Tier::Tier2WinExe;
            d.reason = "native windows exe";
            return d;
        }
    }

    d.tier = Tier::Tier3Wsl;
    d.reason = "unrecognized command";
    return d;
}

} // namespace ux::core
