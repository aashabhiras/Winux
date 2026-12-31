#include "ux/core/path.hpp"

#include <algorithm>
#include <cctype>

namespace ux::core {
namespace {

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

char ascii_upper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (ascii_lower(s[i]) != ascii_lower(prefix[i])) return false;
    }
    return true;
}

bool is_win_drive_path(std::string_view p) noexcept {
    if (p.size() >= 4 && p.substr(0, 4) == "\\\\?\\") {
        p.remove_prefix(4);
    }
    return p.size() >= 2 && is_ascii_alpha(p[0]) && p[1] == ':' &&
           (p.size() == 2 || p[2] == '\\' || p[2] == '/');
}

bool is_mnt_drive_path(std::string_view p) noexcept {
    return p.size() >= 6 && p.substr(0, 5) == "/mnt/" && is_ascii_alpha(p[5]) &&
           (p.size() == 6 || p[6] == '/');
}

bool is_known_linux_root(std::string_view p) noexcept {
    static constexpr std::string_view kRoots[] = {
        "/home/", "/etc/", "/usr/", "/var/", "/tmp/", "/proc/", "/sys/", "/opt/",
        "/root/", "/dev/", "/run/", "/bin/", "/sbin/", "/lib/", "/srv/",
        "/home", "/etc", "/usr", "/var", "/tmp", "/proc", "/sys", "/opt", "/root",
    };
    for (auto r : kRoots) {
        if (p == r || (r.back() == '/' && p.starts_with(r))) return true;
    }
    return false;
}

bool is_url(std::string_view s) noexcept {
    const auto pos = s.find("://");
    if (pos == std::string_view::npos || pos == 0) return false;
    if (!is_ascii_alpha(s[0])) return false;
    for (std::size_t i = 1; i < pos; ++i) {
        const char c = s[i];
        const bool ok = is_ascii_alpha(c) || (c >= '0' && c <= '9') || c == '+' || c == '.' || c == '-';
        if (!ok) return false;
    }
    return true;
}

} // namespace

std::optional<WslPathInfo> parse_wsl_unc(std::string_view path) {
    std::string_view rest;
    if (starts_with_ci(path, "\\\\wsl.localhost\\")) {
        rest = path.substr(16);
    } else if (starts_with_ci(path, "//wsl.localhost/")) {
        rest = path.substr(16);
    } else if (starts_with_ci(path, "\\\\wsl$\\")) {
        rest = path.substr(7);
    } else if (starts_with_ci(path, "//wsl$/")) {
        rest = path.substr(7);
    } else {
        return std::nullopt;
    }

    const auto sep = rest.find_first_of("\\/");
    std::string distro = std::string(sep == std::string_view::npos ? rest : rest.substr(0, sep));
    if (distro.empty()) return std::nullopt;

    std::string linux_path = "/";
    if (sep != std::string_view::npos) {
        std::string_view tail = rest.substr(sep);
        linux_path.assign(tail.begin(), tail.end());
        std::replace(linux_path.begin(), linux_path.end(), '\\', '/');
        if (linux_path.empty()) linux_path = "/";
    }
    return WslPathInfo{std::move(distro), std::move(linux_path)};
}

PathKind classify_path(std::string_view path, PathKind cwd_kind) noexcept {
    if (path.empty()) return PathKind::Unknown;
    if (starts_with_ci(path, "\\\\wsl.localhost\\") || starts_with_ci(path, "//wsl.localhost/") ||
        starts_with_ci(path, "\\\\wsl$\\") || starts_with_ci(path, "//wsl$/")) {
        return PathKind::WslExt4;
    }
    if (is_win_drive_path(path)) return PathKind::Ntfs;
    if (is_mnt_drive_path(path)) return PathKind::Ntfs;
    if (is_known_linux_root(path)) return PathKind::WslExt4;
    if (path == "~" || path.starts_with("~/") || path.starts_with("~\\")) return cwd_kind;
    if (path[0] == '-' || is_url(path)) return PathKind::Unknown;
    return cwd_kind;
}

std::optional<std::string> win_to_wsl_path(std::string_view path) {
    if (path.size() >= 4 && path.substr(0, 4) == "\\\\?\\") {
        path.remove_prefix(4);
    }
    if (!is_win_drive_path(path)) return std::nullopt;

    std::string out = "/mnt/";
    out.push_back(ascii_lower(path[0]));
    if (path.size() > 2) {
        std::string_view tail = path.substr(2);
        std::string rest(tail.begin(), tail.end());
        std::replace(rest.begin(), rest.end(), '\\', '/');
        out += rest;
    } else {
        out.push_back('/');
    }
    return out;
}

std::optional<std::string> wsl_to_win_path(std::string_view path) {
    if (!is_mnt_drive_path(path)) return std::nullopt;

    std::string out;
    out.push_back(ascii_upper(path[5]));
    out.push_back(':');
    if (path.size() > 6) {
        std::string rest(path.substr(6));
        std::replace(rest.begin(), rest.end(), '/', '\\');
        out += rest;
    } else {
        out.push_back('\\');
    }
    return out;
}

std::string ensure_long_path_prefix(std::string_view win_path) {
    if (win_path.starts_with("\\\\?\\")) return std::string(win_path);
    if (win_path.size() > 248 && is_win_drive_path(win_path)) {
        std::string out = "\\\\?\\";
        out.append(win_path.begin(), win_path.end());
        std::replace(out.begin() + 4, out.end(), '/', '\\');
        return out;
    }
    return std::string(win_path);
}

bool should_skip_path_conv(std::string_view token, bool single_quoted) noexcept {
    if (single_quoted || token.empty()) return true;
    if (token[0] == '-') return true;
    if (is_url(token)) return true;

    // Skip sed-like substitution expressions: s/.../.../ or /pattern/
    if (token.size() >= 4 && token[0] == 's' && (token[1] == '/' || token[1] == '|')) {
        return true;
    }

    // Skip KEY=VALUE unless RHS looks like a drive path or /mnt/<letter>/
    const auto eq = token.find('=');
    if (eq != std::string_view::npos && eq > 0) {
        const auto rhs = token.substr(eq + 1);
        if (!is_win_drive_path(rhs) && !is_mnt_drive_path(rhs) && !parse_wsl_unc(rhs).has_value()) {
            return true;
        }
    }

    // Skip Windows switch-like tokens (/s, /Q) that are not Linux paths
    if (token.size() >= 2 && token[0] == '/' && !is_mnt_drive_path(token) && !is_known_linux_root(token)) {
        if (token.find('/', 1) == std::string_view::npos) return true;
    }

    return false;
}

std::string translate_arg_for_wsl(std::string_view token, bool single_quoted, bool no_pathconv) {
    if (no_pathconv || should_skip_path_conv(token, single_quoted)) {
        return std::string(token);
    }
    if (auto unc = parse_wsl_unc(token)) {
        return unc->linux_path;
    }
    if (auto wsl = win_to_wsl_path(token)) {
        return *wsl;
    }
    return std::string(token);
}

std::string translate_arg_for_win(std::string_view token, bool single_quoted, bool no_pathconv) {
    if (no_pathconv || should_skip_path_conv(token, single_quoted)) {
        return std::string(token);
    }
    if (auto win = wsl_to_win_path(token)) {
        return *win;
    }
    return std::string(token);
}

} // namespace ux::core
