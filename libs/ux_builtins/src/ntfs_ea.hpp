#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

namespace ux::builtins::detail::ntfs_ea {

struct IoStatusBlock {
    union {
        LONG status;
        PVOID pointer;
    };
    ULONG_PTR information;
};

#pragma pack(push, 4)
struct FileFullEaInformation {
    ULONG next_entry_offset;
    UCHAR flags;
    UCHAR ea_name_length;
    USHORT ea_value_length;
    CHAR ea_name[1];
};

struct FileGetEaInformation {
    ULONG next_entry_offset;
    UCHAR ea_name_length;
    CHAR ea_name[1];
};
#pragma pack(pop)

using NtQueryEaFileFn = LONG(NTAPI*)(
    HANDLE file_handle,
    IoStatusBlock* io_status_block,
    PVOID buffer,
    ULONG length,
    BOOLEAN return_single_entry,
    PVOID ea_list,
    ULONG ea_list_length,
    PULONG ea_index,
    BOOLEAN restart_scan);

using NtSetEaFileFn = LONG(NTAPI*)(
    HANDLE file_handle,
    IoStatusBlock* io_status_block,
    PVOID buffer,
    ULONG length);

inline std::optional<std::uint32_t> query_lxmod(const std::wstring& path) {
    static NtQueryEaFileFn fn = []() -> NtQueryEaFileFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return nullptr;
        return reinterpret_cast<NtQueryEaFileFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryEaFile")));
    }();
    if (!fn) return std::nullopt;

    HANDLE h = CreateFileW(
        path.c_str(), FILE_READ_EA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;

    // Request "$LXMOD" (6 chars)
    alignas(4) unsigned char req_buf[32]{};
    auto* req = reinterpret_cast<FileGetEaInformation*>(req_buf);
    req->next_entry_offset = 0;
    req->ea_name_length = 6;
    std::memcpy(req->ea_name, "$LXMOD", 7);

    alignas(4) unsigned char out_buf[64]{};
    IoStatusBlock iosb{};
    LONG st = fn(h, &iosb, out_buf, sizeof(out_buf), TRUE, req_buf,
                 static_cast<ULONG>(offsetof(FileGetEaInformation, ea_name) + 7),
                 nullptr, TRUE);
    CloseHandle(h);
    if (st < 0 || iosb.information < offsetof(FileFullEaInformation, ea_name) + 7 + 4) {
        return std::nullopt;
    }

    auto* info = reinterpret_cast<const FileFullEaInformation*>(out_buf);
    if (info->ea_value_length != 4) return std::nullopt;
    std::uint32_t mode = 0;
    std::memcpy(&mode, info->ea_name + info->ea_name_length + 1, 4);
    return mode;
}

inline bool set_lxmod(const std::wstring& path, std::uint32_t mode) {
    static NtSetEaFileFn fn = []() -> NtSetEaFileFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return nullptr;
        return reinterpret_cast<NtSetEaFileFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "NtSetEaFile")));
    }();
    if (!fn) return false;

    HANDLE h = CreateFileW(
        path.c_str(), FILE_WRITE_EA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    alignas(4) unsigned char buf[64]{};
    auto* info = reinterpret_cast<FileFullEaInformation*>(buf);
    info->next_entry_offset = 0;
    info->flags = 0;
    info->ea_name_length = 6;
    info->ea_value_length = 4;
    std::memcpy(info->ea_name, "$LXMOD", 7);
    std::memcpy(info->ea_name + 7, &mode, 4);

    const ULONG total = static_cast<ULONG>(offsetof(FileFullEaInformation, ea_name) + 7 + 4);
    IoStatusBlock iosb{};
    LONG st = fn(h, &iosb, buf, total);
    CloseHandle(h);
    return st >= 0;
}

inline std::string format_posix_mode(std::uint32_t mode) {
    std::string m = "----------";
    const std::uint32_t ftype = mode & 0170000;
    if (ftype == 0040000) m[0] = 'd';
    else if (ftype == 0120000) m[0] = 'l';
    else if (ftype == 0010000) m[0] = 'p';
    else if (ftype == 0140000) m[0] = 's';
    else if (ftype == 0020000) m[0] = 'c';
    else if (ftype == 0060000) m[0] = 'b';

    static constexpr char kBits[9] = {'r', 'w', 'x', 'r', 'w', 'x', 'r', 'w', 'x'};
    for (int i = 0; i < 9; ++i) {
        if (mode & (1u << (8 - i))) m[1 + i] = kBits[i];
    }
    return m;
}

} // namespace ux::builtins::detail::ntfs_ea
