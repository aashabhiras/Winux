#include "internal.hpp"
#include "ntfs_ea.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace ux::builtins::detail {
namespace {

bool wildcard_match(std::string_view pat, std::string_view text, bool icase) noexcept {
    std::size_t pi = 0, ti = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;
    auto eq = [&](char a, char b) {
        if (icase) {
            a = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a;
            b = (b >= 'A' && b <= 'Z') ? static_cast<char>(b - 'A' + 'a') : b;
        }
        return a == b;
    };
    while (ti < text.size()) {
        if (pi < pat.size() && (pat[pi] == '?' || eq(pat[pi], text[ti]))) {
            ++pi; ++ti;
        } else if (pi < pat.size() && pat[pi] == '*') {
            star_p = pi++;
            star_t = ti;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            ti = ++star_t;
        } else {
            return false;
        }
    }
    while (pi < pat.size() && pat[pi] == '*') ++pi;
    return pi == pat.size();
}

std::string fmt_human_size(std::uint64_t bytes) {
    static constexpr const char* kUnits[] = {"B", "K", "M", "G", "T"};
    double v = static_cast<double>(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    char buf[32];
    if (u == 0) std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(bytes));
    else std::snprintf(buf, sizeof(buf), "%.1f%s", v, kUnits[u]);
    return buf;
}

std::string fmt_filetime(const FILETIME& ft) {
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

std::string mode_string(DWORD attrs, const std::wstring& name) {
    std::string m = "----------";
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) m[0] = 'l';
    else if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) m[0] = 'd';
    m[1] = 'r';
    m[2] = ((attrs & FILE_ATTRIBUTE_READONLY) != 0) ? '-' : 'w';
    const bool is_dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool is_exec = is_dir;
    if (!is_exec) {
        auto dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos) {
            std::wstring ext = name.substr(dot);
            std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return towlower(c); });
            if (ext == L".exe" || ext == L".cmd" || ext == L".bat" || ext == L".com" || ext == L".ps1") {
                is_exec = true;
            }
        }
    }
    m[3] = is_exec ? 'x' : '-';
    m[4] = 'r'; m[5] = m[2]; m[6] = m[3];
    m[7] = 'r'; m[8] = '-'; m[9] = m[3];
    return m;
}

bool remove_recursive(const std::wstring& path, bool force, bool verbose, ux::core::IoCtx& ctx, int& rc) {
    if (ctx.is_cancelled()) { rc = 130; return false; }
    const std::wstring lp = long_path(path);
    const DWORD attrs = GetFileAttributesW(lp.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (force) return true;
        rc = ux::core::map_operand_error(GetLastError());
        write_err(ctx, "rm: cannot remove '" + w2u8(path) + "': No such file or directory\n");
        return false;
    }

    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        // NEVER descend into reparse-point directories (junctions/symlinks); remove the link entry itself.
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
            std::wstring pattern = path;
            if (!pattern.ends_with(L'\\')) pattern.push_back(L'\\');
            pattern.push_back(L'*');
            WIN32_FIND_DATAW fd{};
            UniqueFindHandle fh(FindFirstFileExW(
                long_path(pattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0));
            if (fh.valid()) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    std::wstring child = path;
                    if (!child.ends_with(L'\\')) child.push_back(L'\\');
                    child += fd.cFileName;
                    if (!remove_recursive(child, force, verbose, ctx, rc)) {
                        if (!force) return false;
                    }
                } while (FindNextFileW(fh.h, &fd));
            }
        }
        if (force && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
            SetFileAttributesW(lp.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (!RemoveDirectoryW(lp.c_str())) {
            if (!force) {
                rc = ux::core::map_operand_error(GetLastError());
                write_err(ctx, "rm: cannot remove directory '" + w2u8(path) + "'\n");
                return false;
            }
            return false;
        }
        if (verbose) write_out(ctx, "removed directory '" + w2u8(path) + "'\n");
        return true;
    }

    if (force && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
        SetFileAttributesW(lp.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    if (!DeleteFileW(lp.c_str())) {
        if (!force) {
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "rm: cannot remove '" + w2u8(path) + "'\n");
            return false;
        }
        return false;
    }
    if (verbose) write_out(ctx, "removed '" + w2u8(path) + "'\n");
    return true;
}

bool copy_recursive(
    const std::wstring& src,
    const std::wstring& dst,
    bool recursive,
    bool noclobber,
    bool verbose,
    ux::core::IoCtx& ctx,
    int& rc) {
    if (ctx.is_cancelled()) { rc = 130; return false; }
    const std::wstring src_lp = long_path(src);
    const DWORD attrs = GetFileAttributesW(src_lp.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        rc = ux::core::map_operand_error(GetLastError());
        write_err(ctx, "cp: cannot stat '" + w2u8(src) + "'\n");
        return false;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if (!recursive) {
            rc = 1;
            write_err(ctx, "cp: -r not specified; omitting directory '" + w2u8(src) + "'\n");
            return false;
        }
        if (!CreateDirectoryW(long_path(dst).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "cp: cannot create directory '" + w2u8(dst) + "'\n");
            return false;
        }
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return true;

        std::wstring pattern = src;
        if (!pattern.ends_with(L'\\')) pattern.push_back(L'\\');
        pattern.push_back(L'*');
        WIN32_FIND_DATAW fd{};
        UniqueFindHandle fh(FindFirstFileExW(
            long_path(pattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0));
        if (fh.valid()) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                std::wstring c_src = src + (src.ends_with(L'\\') ? L"" : L"\\") + fd.cFileName;
                std::wstring c_dst = dst + (dst.ends_with(L'\\') ? L"" : L"\\") + fd.cFileName;
                if (!copy_recursive(c_src, c_dst, true, noclobber, verbose, ctx, rc)) return false;
            } while (FindNextFileW(fh.h, &fd));
        }
        return true;
    }

    if (!CopyFileExW(src_lp.c_str(), long_path(dst).c_str(), nullptr, nullptr, nullptr,
                     noclobber ? COPY_FILE_FAIL_IF_EXISTS : 0)) {
        if (noclobber && GetLastError() == ERROR_FILE_EXISTS) return true;
        rc = ux::core::map_operand_error(GetLastError());
        write_err(ctx, "cp: cannot copy '" + w2u8(src) + "' to '" + w2u8(dst) + "'\n");
        return false;
    }
    if (verbose) write_out(ctx, "'" + w2u8(src) + "' -> '" + w2u8(dst) + "'\n");
    return true;
}

bool create_dir_p(const std::wstring& path, ux::core::IoCtx& ctx, int& rc) {
    if (path.empty()) return true;
    const std::wstring lp = long_path(path);
    DWORD attrs = GetFileAttributesW(lp.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return true;

    std::size_t pos = 0;
    if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') pos = 3;
    while (pos < path.size()) {
        auto sep = path.find(L'\\', pos);
        std::wstring part = (sep == std::wstring::npos) ? path : path.substr(0, sep);
        if (!part.empty()) {
            const DWORD a = GetFileAttributesW(long_path(part).c_str());
            if (a == INVALID_FILE_ATTRIBUTES) {
                if (!CreateDirectoryW(long_path(part).c_str(), nullptr) &&
                    GetLastError() != ERROR_ALREADY_EXISTS) {
                    rc = ux::core::map_operand_error(GetLastError());
                    write_err(ctx, "mkdir: cannot create directory '" + w2u8(part) + "'\n");
                    return false;
                }
            }
        }
        if (sep == std::wstring::npos) break;
        pos = sep + 1;
    }
    return true;
}

} // namespace

int cmd_pwd(const std::vector<std::wstring>&, ux::core::IoCtx& ctx) {
    std::string out = w2u8(ctx.cwd);
    std::replace(out.begin(), out.end(), '\\', '/');
    write_out(ctx, out + "\n");
    return 0;
}

int cmd_ls(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool show_all = false, almost_all = false, long_fmt = false, human = false;
    bool recursive = false, dir_only = false, classify = false;
    std::vector<std::wstring> targets;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.starts_with(L"--color")) continue;
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                switch (a[j]) {
                    case L'a': show_all = true; break;
                    case L'A': almost_all = true; break;
                    case L'l': long_fmt = true; break;
                    case L'h': human = true; break;
                    case L'1': break;
                    case L'R': recursive = true; break;
                    case L'd': dir_only = true; break;
                    case L'F': classify = true; break;
                    default: return 2;
                }
            }
        } else {
            targets.push_back(a);
        }
    }
    if (targets.empty()) targets.push_back(L".");

    int rc = 0;
    auto list_one = [&](auto& self, const std::wstring& dir, bool print_hdr) -> void {
        if (ctx.is_cancelled()) { rc = 130; return; }
        const std::wstring lp = long_path(dir);
        const DWORD attrs = GetFileAttributesW(lp.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "ls: cannot access '" + w2u8(dir) + "': No such file or directory\n");
            return;
        }
        if (dir_only || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            std::string name = w2u8(dir);
            if (long_fmt) {
                std::string mstr;
                if (auto lx = ntfs_ea::query_lxmod(lp)) {
                    mstr = ntfs_ea::format_posix_mode(*lx);
                } else {
                    mstr = mode_string(attrs, dir);
                }
                write_out(ctx, mstr + " 1 " + name + "\n");
            } else {
                write_out(ctx, name + "\n");
            }
            return;
        }

        if (print_hdr) write_out(ctx, w2u8(dir) + ":\n");
        std::wstring pattern = dir;
        if (!pattern.ends_with(L'\\')) pattern.push_back(L'\\');
        pattern.push_back(L'*');

        WIN32_FIND_DATAW fd{};
        UniqueFindHandle fh(FindFirstFileExW(
            long_path(pattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (!fh.valid()) return;

        struct Item { std::wstring name; DWORD attrs; std::uint64_t size; FILETIME mtime; };
        std::vector<Item> items;
        do {
            const std::wstring name = fd.cFileName;
            const bool is_dot = (name == L"." || name == L"..");
            if (is_dot && !show_all) continue;
            if (!is_dot && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0 && !show_all && !almost_all) continue;
            std::uint64_t sz = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            items.push_back(Item{name, fd.dwFileAttributes, sz, fd.ftLastWriteTime});
        } while (FindNextFileW(fh.h, &fd));

        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.name < b.name; });

        std::vector<std::wstring> subdirs;
        for (const auto& it : items) {
            std::string out_name = w2u8(it.name);
            if (classify) {
                if ((it.attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) out_name.push_back('@');
                else if ((it.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) out_name.push_back('/');
            }
            if (long_fmt) {
                std::string sz_s = human ? fmt_human_size(it.size) : std::to_string(it.size);
                std::wstring full_it = dir + (dir.ends_with(L'\\') ? L"" : L"\\") + it.name;
                std::string mstr;
                if (auto lx = ntfs_ea::query_lxmod(long_path(full_it))) {
                    mstr = ntfs_ea::format_posix_mode(*lx);
                } else {
                    mstr = mode_string(it.attrs, it.name);
                }
                write_out(ctx, mstr + " " + sz_s + " " +
                               fmt_filetime(it.mtime) + " " + out_name + "\n");
            } else {
                write_out(ctx, out_name + "\n");
            }
            if (recursive && it.name != L"." && it.name != L".." &&
                (it.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                (it.attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                subdirs.push_back(dir + (dir.ends_with(L'\\') ? L"" : L"\\") + it.name);
            }
        }
        for (const auto& sd : subdirs) {
            write_out(ctx, "\n");
            self(self, sd, true);
        }
    };

    const bool multi = targets.size() > 1 || recursive;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (i > 0) write_out(ctx, "\n");
        list_one(list_one, resolve_path(ctx.cwd, targets[i]), multi);
    }
    return rc;
}

int cmd_cp(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool recursive = false, noclobber = false, verbose = false;
    std::vector<std::wstring> paths;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'r' || a[j] == L'R') recursive = true;
                else if (a[j] == L'f') noclobber = false;
                else if (a[j] == L'n') noclobber = true;
                else if (a[j] == L'v') verbose = true;
                else return 2;
            }
        } else {
            paths.push_back(a);
        }
    }
    if (paths.size() < 2) {
        write_err(ctx, "cp: missing file operand\n");
        return 1;
    }
    int rc = 0;
    const std::wstring dst_arg = resolve_path(ctx.cwd, paths.back());
    const DWORD dst_attrs = GetFileAttributesW(long_path(dst_arg).c_str());
    const bool dst_is_dir = (dst_attrs != INVALID_FILE_ATTRIBUTES && (dst_attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
    if (paths.size() > 2 && !dst_is_dir) {
        write_err(ctx, "cp: target '" + w2u8(paths.back()) + "' is not a directory\n");
        return 1;
    }
    for (std::size_t i = 0; i + 1 < paths.size(); ++i) {
        std::wstring src = resolve_path(ctx.cwd, paths[i]);
        std::wstring dst = dst_arg;
        if (dst_is_dir) {
            auto sep = src.find_last_of(L"\\/");
            std::wstring base = (sep == std::wstring::npos) ? src : src.substr(sep + 1);
            dst += (dst.ends_with(L'\\') ? L"" : L"\\") + base;
        }
        copy_recursive(src, dst, recursive, noclobber, verbose, ctx, rc);
    }
    return rc;
}

int cmd_mv(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool noclobber = false, verbose = false;
    std::vector<std::wstring> paths;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'f') noclobber = false;
                else if (a[j] == L'n') noclobber = true;
                else if (a[j] == L'v') verbose = true;
                else return 2;
            }
        } else {
            paths.push_back(a);
        }
    }
    if (paths.size() < 2) {
        write_err(ctx, "mv: missing file operand\n");
        return 1;
    }
    int rc = 0;
    const std::wstring dst_arg = resolve_path(ctx.cwd, paths.back());
    const DWORD dst_attrs = GetFileAttributesW(long_path(dst_arg).c_str());
    const bool dst_is_dir = (dst_attrs != INVALID_FILE_ATTRIBUTES && (dst_attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
    for (std::size_t i = 0; i + 1 < paths.size(); ++i) {
        std::wstring src = resolve_path(ctx.cwd, paths[i]);
        std::wstring dst = dst_arg;
        if (dst_is_dir) {
            auto sep = src.find_last_of(L"\\/");
            std::wstring base = (sep == std::wstring::npos) ? src : src.substr(sep + 1);
            dst += (dst.ends_with(L'\\') ? L"" : L"\\") + base;
        }
        if (noclobber && GetFileAttributesW(long_path(dst).c_str()) != INVALID_FILE_ATTRIBUTES) continue;
        DWORD flags = MOVEFILE_COPY_ALLOWED | (noclobber ? 0 : MOVEFILE_REPLACE_EXISTING);
        if (!MoveFileExW(long_path(src).c_str(), long_path(dst).c_str(), flags)) {
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "mv: cannot move '" + w2u8(src) + "' to '" + w2u8(dst) + "'\n");
        } else if (verbose) {
            write_out(ctx, "renamed '" + w2u8(src) + "' -> '" + w2u8(dst) + "'\n");
        }
    }
    return rc;
}

int cmd_rm(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool recursive = false, force = false, verbose = false, dir_flag = false;
    std::vector<std::wstring> paths;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'r' || a[j] == L'R') recursive = true;
                else if (a[j] == L'f') force = true;
                else if (a[j] == L'v') verbose = true;
                else if (a[j] == L'd') dir_flag = true;
                else return 2;
            }
        } else {
            paths.push_back(a);
        }
    }
    if (paths.empty()) {
        if (force) return 0;
        write_err(ctx, "rm: missing operand\n");
        return 1;
    }
    int rc = 0;
    for (const auto& p : paths) {
        std::wstring full = resolve_path(ctx.cwd, p);
        DWORD attrs = GetFileAttributesW(long_path(full).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
            !recursive && !dir_flag) {
            rc = 1;
            write_err(ctx, "rm: cannot remove '" + w2u8(p) + "': Is a directory\n");
            continue;
        }
        if (recursive) remove_recursive(full, force, verbose, ctx, rc);
        else if (dir_flag && attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!RemoveDirectoryW(long_path(full).c_str()) && !force) {
                rc = ux::core::map_operand_error(GetLastError());
                write_err(ctx, "rm: cannot remove '" + w2u8(p) + "'\n");
            }
        } else {
            remove_recursive(full, force, verbose, ctx, rc);
        }
    }
    return rc;
}

int cmd_mkdir(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool parents = false, verbose = false;
    std::vector<std::wstring> paths;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'p') parents = true;
                else if (a[j] == L'v') verbose = true;
                else return 2;
            }
        } else {
            paths.push_back(a);
        }
    }
    if (paths.empty()) {
        write_err(ctx, "mkdir: missing operand\n");
        return 1;
    }
    int rc = 0;
    for (const auto& p : paths) {
        std::wstring full = resolve_path(ctx.cwd, p);
        if (parents) {
            if (create_dir_p(full, ctx, rc) && verbose) {
                write_out(ctx, "mkdir: created directory '" + w2u8(full) + "'\n");
            }
        } else {
            if (!CreateDirectoryW(long_path(full).c_str(), nullptr)) {
                rc = ux::core::map_operand_error(GetLastError());
                write_err(ctx, "mkdir: cannot create directory '" + w2u8(p) + "'\n");
            } else if (verbose) {
                write_out(ctx, "mkdir: created directory '" + w2u8(full) + "'\n");
            }
        }
    }
    return rc;
}

int cmd_touch(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool no_create = false, only_atime = false, only_mtime = false;
    std::vector<std::wstring> paths;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'c') no_create = true;
                else if (a[j] == L'a') only_atime = true;
                else if (a[j] == L'm') only_mtime = true;
                else return 2;
            }
        } else {
            paths.push_back(a);
        }
    }
    if (paths.empty()) {
        write_err(ctx, "touch: missing file operand\n");
        return 1;
    }
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const FILETIME* p_at = (!only_mtime || only_atime) ? &now : nullptr;
    const FILETIME* p_mt = (!only_atime || only_mtime) ? &now : nullptr;

    int rc = 0;
    for (const auto& p : paths) {
        std::wstring full = resolve_path(ctx.cwd, p);
        UniqueHandle h(CreateFileW(
            long_path(full).c_str(),
            FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            no_create ? OPEN_EXISTING : OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr));
        if (!h.valid()) {
            if (no_create && GetLastError() == ERROR_FILE_NOT_FOUND) continue;
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "touch: cannot touch '" + w2u8(p) + "'\n");
            continue;
        }
        if (!SetFileTime(h.h, nullptr, p_at, p_mt)) {
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "touch: setting times of '" + w2u8(p) + "' failed\n");
        }
    }
    return rc;
}

int cmd_which(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool show_all = false;
    std::vector<std::wstring> names;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == L"-a") show_all = true;
        else names.push_back(args[i]);
    }
    if (names.empty()) return 1;

    std::string path_env;
    if (auto it = ctx.env.find("PATH"); it != ctx.env.end()) {
        path_env = it->second;
    } else {
        DWORD need = GetEnvironmentVariableW(L"PATH", nullptr, 0);
        if (need > 0) {
            std::wstring buf(need, L'\0');
            GetEnvironmentVariableW(L"PATH", buf.data(), need);
            buf.resize(need - 1);
            path_env = w2u8(buf);
        }
    }

    static constexpr const wchar_t* kExts[] = {L"", L".exe", L".com", L".bat", L".cmd"};
    static constexpr std::string_view kTier2[] = {
        "ps", "kill", "df", "free", "uptime", "uname", "ip", "ss",
        "xdg-open", "open", "pbcopy", "pbpaste", "xclip"
    };
    bool all_found = true;
    for (const auto& name : names) {
        bool found_this = false;
        const std::string uname = w2u8(name);
        if (find_builtin(uname) != nullptr) {
            write_out(ctx, uname + ": ux builtin\n");
            found_this = true;
            if (!show_all) continue;
        }
        bool is_t2 = false;
        for (std::string_view t : kTier2) {
            if (uname == t) { is_t2 = true; break; }
        }
        if (is_t2) {
            write_out(ctx, uname + ": ux win32 translator\n");
            found_this = true;
            if (!show_all) continue;
        }
        std::size_t pos = 0;
        while (pos <= path_env.size()) {
            auto sep = path_env.find(';', pos);
            std::string dir = (sep == std::string::npos) ? path_env.substr(pos) : path_env.substr(pos, sep - pos);
            if (!dir.empty()) {
                std::wstring wdir = u82w(dir);
                if (!wdir.ends_with(L'\\')) wdir.push_back(L'\\');
                for (auto* ext : kExts) {
                    std::wstring cand = wdir + name + ext;
                    DWORD attrs = GetFileAttributesW(cand.c_str());
                    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        write_out(ctx, w2u8(cand) + "\n");
                        found_this = true;
                        if (!show_all) break;
                    }
                }
                if (found_this && !show_all) break;
            }
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
        if (!found_this) all_found = false;
    }
    return all_found ? 0 : 1;
}

int cmd_find(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    std::wstring root = L".";
    std::size_t i = 1;
    if (i < args.size() && !args[i].starts_with(L"-")) {
        root = args[i++];
    }

    std::string name_pat;
    bool name_icase = false;
    wchar_t type_filter = 0;
    int maxdepth = -1;
    int mindepth = 0;
    bool print0 = false;

    while (i < args.size()) {
        const auto& a = args[i++];
        if (a == L"-name" && i < args.size()) {
            name_pat = w2u8(args[i++]);
            name_icase = false;
        } else if (a == L"-iname" && i < args.size()) {
            name_pat = w2u8(args[i++]);
            name_icase = true;
        } else if (a == L"-type" && i < args.size()) {
            const auto& t = args[i++];
            if (!t.empty()) type_filter = t[0];
        } else if (a == L"-maxdepth" && i < args.size()) {
            maxdepth = std::atoi(w2u8(args[i++]).c_str());
        } else if (a == L"-mindepth" && i < args.size()) {
            mindepth = std::atoi(w2u8(args[i++]).c_str());
        } else if (a == L"-print") {
            print0 = false;
        } else if (a == L"-print0") {
            print0 = true;
        } else {
            return 2;
        }
    }

    const std::wstring start = resolve_path(ctx.cwd, root);
    const DWORD root_attrs = GetFileAttributesW(long_path(start).c_str());
    if (root_attrs == INVALID_FILE_ATTRIBUTES) {
        write_err(ctx, "find: '" + w2u8(root) + "': No such file or directory\n");
        return ux::core::map_operand_error(GetLastError());
    }

    struct Node { std::wstring path; int depth; DWORD attrs; };
    std::vector<Node> stack;
    stack.reserve(256);
    stack.push_back(Node{start, 0, root_attrs});

    std::string out_buf;
    out_buf.reserve(64 * 1024);
    auto flush_out = [&]() {
        if (!out_buf.empty()) {
            write_out(ctx, out_buf);
            out_buf.clear();
        }
    };

    const bool emit_wsl_paths = [&]() {
        auto it1 = ctx.env.find("UX_EMIT_WSL_PATHS");
        if (it1 != ctx.env.end() && it1->second == "1") return true;
        auto it2 = ctx.env.find("UX_FIND_WSL_PATHS");
        return it2 != ctx.env.end() && it2->second == "1";
    }();

    auto match_and_emit = [&](const Node& n) {
        if (n.depth < mindepth) return;
        const bool is_dir = (n.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool is_link = (n.attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (type_filter == L'f' && (is_dir || is_link)) return;
        if (type_filter == L'd' && !is_dir) return;
        if (type_filter == L'l' && !is_link) return;
        if (!name_pat.empty()) {
            auto sep = n.path.find_last_of(L"\\/");
            std::string base = w2u8(sep == std::wstring::npos ? n.path : n.path.substr(sep + 1));
            if (!wildcard_match(name_pat, base, name_icase)) return;
        }
        std::string line = w2u8(n.path);
        std::replace(line.begin(), line.end(), '\\', '/');
        if (emit_wsl_paths && line.size() >= 3 &&
            std::isalpha(static_cast<unsigned char>(line[0])) && line[1] == ':' && line[2] == '/') {
            const char drv = static_cast<char>(std::tolower(static_cast<unsigned char>(line[0])));
            line = std::string("/mnt/") + drv + line.substr(2);
        }
        line.push_back(print0 ? '\0' : '\n');
        out_buf += line;
        if (out_buf.size() >= 60 * 1024) flush_out();
    };

    while (!stack.empty()) {
        if (ctx.is_cancelled()) { flush_out(); return 130; }
        Node cur = std::move(stack.back());
        stack.pop_back();
        match_and_emit(cur);

        const bool is_dir = (cur.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool is_link = (cur.attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (!is_dir || is_link) continue; // Skip reparse points (junctions / dir symlinks)
        if (maxdepth >= 0 && cur.depth >= maxdepth) continue;

        std::wstring pattern = cur.path;
        if (!pattern.ends_with(L'\\')) pattern.push_back(L'\\');
        pattern.push_back(L'*');

        WIN32_FIND_DATAW fd{};
        UniqueFindHandle fh(FindFirstFileExW(
            long_path(pattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (!fh.valid()) continue;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring child = cur.path;
            if (!child.ends_with(L'\\')) child.push_back(L'\\');
            child += fd.cFileName;
            stack.push_back(Node{std::move(child), cur.depth + 1, fd.dwFileAttributes});
        } while (FindNextFileW(fh.h, &fd));
    }
    flush_out();
    return 0;
}

int cmd_chmod(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 3) {
        write_err(ctx, "chmod: usage: chmod <octal-mode> <file>...\n");
        return 2;
    }
    const std::string mode_s = w2u8(args[1]);
    std::uint32_t perms = 0;
    for (char c : mode_s) {
        if (c < '0' || c > '7') {
            write_err(ctx, "chmod: invalid octal mode '" + mode_s + "'\n");
            return 2;
        }
        perms = (perms << 3) | static_cast<std::uint32_t>(c - '0');
    }

    int rc = 0;
    for (std::size_t i = 2; i < args.size(); ++i) {
        std::wstring full = resolve_path(ctx.cwd, args[i]);
        std::wstring lp = long_path(full);
        DWORD attrs = GetFileAttributesW(lp.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            rc = ux::core::map_operand_error(GetLastError());
            write_err(ctx, "chmod: cannot access '" + w2u8(args[i]) + "'\n");
            continue;
        }

        // Sync basic Windows readonly attribute with owner write bit (0200).
        DWORD new_attrs = (perms & 0200u) ? (attrs & ~FILE_ATTRIBUTE_READONLY)
                                          : (attrs | FILE_ATTRIBUTE_READONLY);
        if (new_attrs != attrs) {
            SetFileAttributesW(lp.c_str(), new_attrs);
        }

        // Persist POSIX mode in WSL DrvFs $LXMOD EA (best effort).
        const std::uint32_t ftype = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0040000u : 0100000u;
        ntfs_ea::set_lxmod(lp, ftype | (perms & 07777u));
    }
    return rc;
}

} // namespace ux::builtins::detail
