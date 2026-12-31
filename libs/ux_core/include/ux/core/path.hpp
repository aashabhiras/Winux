#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ux::core {

enum class PathKind {
    Unknown,
    Ntfs,
    WslExt4,
};

struct WslPathInfo {
    std::string distro;
    std::string linux_path; // e.g. "/home/user/app.py"
};

// Classify an argument or working directory path.
PathKind classify_path(std::string_view path, PathKind cwd_kind = PathKind::Ntfs) noexcept;

// Extract distro + linux path from \\wsl.localhost\<distro>\... or \\wsl$\<distro>\...
std::optional<WslPathInfo> parse_wsl_unc(std::string_view path);

// Convert Windows path (C:\a\b or C:/a/b or \\?\C:\a\b) -> /mnt/c/a/b.
// Returns std::nullopt if not an NTFS drive path.
std::optional<std::string> win_to_wsl_path(std::string_view path);

// Convert /mnt/<drive>/a/b -> <DRIVE>:\a\b.
// Returns std::nullopt if not a /mnt/<letter> path.
std::optional<std::string> wsl_to_win_path(std::string_view path);

// Prepend \\?\ for resolved Win32 drive paths exceeding 248 chars.
std::string ensure_long_path_prefix(std::string_view win_path);

// Returns true if an argument token must NOT be path-translated
// (URLs, flags, sed expressions, non-path assignments).
bool should_skip_path_conv(std::string_view token, bool single_quoted) noexcept;

// Rewrite one argument token for the target execution boundary.
// Respects UX_NO_PATHCONV=1 and skip rules.
std::string translate_arg_for_wsl(std::string_view token, bool single_quoted, bool no_pathconv);
std::string translate_arg_for_win(std::string_view token, bool single_quoted, bool no_pathconv);

} // namespace ux::core
