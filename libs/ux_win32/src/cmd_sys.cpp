#include "internal.hpp"

#include <cctype>
#include <cstdio>
#include <string>

namespace ux::win32::detail {

int cmd_df(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool human = false;
    bool show_type = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L'h' || a[j] == L'H') human = true;
                else if (a[j] == L'T') show_type = true;
                else if (a[j] == L'k' || a[j] == L'P') {}
                else return 2;
            }
        }
    }

    std::string out;
    if (show_type) out += "Filesystem Type     Size       Used       Avail      Use% Mounted on\n";
    else out += "Filesystem Size       Used       Avail      Use% Mounted on\n";

    DWORD mask = GetLogicalDrives();
    for (int d = 0; d < 26; ++d) {
        if ((mask & (1u << d)) == 0) continue;
        wchar_t root[4] = {static_cast<wchar_t>(L'A' + d), L':', L'\\', L'\0'};
        UINT dtype = GetDriveTypeW(root);
        if (dtype != DRIVE_FIXED && dtype != DRIVE_REMOVABLE) continue;

        ULARGE_INTEGER avail{}, total{}, free_b{};
        if (!GetDiskFreeSpaceExW(root, &avail, &total, &free_b) || total.QuadPart == 0) continue;
        const std::uint64_t used = total.QuadPart - free_b.QuadPart;
        const int pct = static_cast<int>((used * 100ULL) / total.QuadPart);

        wchar_t fs_name[64] = L"unknown";
        GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs_name, 64);

        char letter_lo = static_cast<char>('a' + d);
        char letter_hi = static_cast<char>('A' + d);
        char sz_buf[32], used_buf[32], avail_buf[32];
        if (human) {
            std::snprintf(sz_buf, sizeof(sz_buf), "%s", fmt_human_bytes(total.QuadPart).c_str());
            std::snprintf(used_buf, sizeof(used_buf), "%s", fmt_human_bytes(used).c_str());
            std::snprintf(avail_buf, sizeof(avail_buf), "%s", fmt_human_bytes(avail.QuadPart).c_str());
        } else {
            std::snprintf(sz_buf, sizeof(sz_buf), "%llu", static_cast<unsigned long long>(total.QuadPart / 1024));
            std::snprintf(used_buf, sizeof(used_buf), "%llu", static_cast<unsigned long long>(used / 1024));
            std::snprintf(avail_buf, sizeof(avail_buf), "%llu", static_cast<unsigned long long>(avail.QuadPart / 1024));
        }

        char line[256];
        if (show_type) {
            std::snprintf(line, sizeof(line), "%c:         %-8s %-10s %-10s %-10s %3d%% /mnt/%c\n",
                          letter_hi, w2u8(fs_name).c_str(), sz_buf, used_buf, avail_buf, pct, letter_lo);
        } else {
            std::snprintf(line, sizeof(line), "%c:         %-10s %-10s %-10s %3d%% /mnt/%c\n",
                          letter_hi, sz_buf, used_buf, avail_buf, pct, letter_lo);
        }
        out += line;
    }

    write_out(ctx, out);
    return 0;
}

int cmd_free(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool human = false;
    std::uint64_t div = 1024; // default KiB like Linux free
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == L"-h") human = true;
        else if (a == L"-b") div = 1;
        else if (a == L"-k") div = 1024;
        else if (a == L"-m") div = 1024 * 1024;
        else if (a == L"-g") div = 1024ULL * 1024 * 1024;
        else if (a.starts_with(L"-")) return 2;
    }

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) {
        write_err(ctx, "free: GlobalMemoryStatusEx failed\n");
        return 1;
    }

    const std::uint64_t mem_total = ms.ullTotalPhys;
    const std::uint64_t mem_avail = ms.ullAvailPhys;
    const std::uint64_t mem_used = mem_total >= mem_avail ? (mem_total - mem_avail) : 0;

    // Approximation: Pagefile total/avail from Windows Commit Limit
    const std::uint64_t pf_total = ms.ullTotalPageFile >= mem_total ? (ms.ullTotalPageFile - mem_total) : 0;
    const std::uint64_t pf_free = ms.ullAvailPageFile >= mem_avail ? (ms.ullAvailPageFile - mem_avail) : 0;
    const std::uint64_t pf_used = pf_total >= pf_free ? (pf_total - pf_free) : 0;

    auto fmt = [&](std::uint64_t b) {
        return human ? fmt_human_bytes(b) : std::to_string(b / div);
    };

    char out[512];
    std::snprintf(
        out, sizeof(out),
        "               total        used        free   available\n"
        "Mem:    %12s%12s%12s%12s\n"
        "Swap:   %12s%12s%12s\n",
        fmt(mem_total).c_str(), fmt(mem_used).c_str(), fmt(mem_avail).c_str(), fmt(mem_avail).c_str(),
        fmt(pf_total).c_str(), fmt(pf_used).c_str(), fmt(pf_free).c_str());
    write_out(ctx, out);
    return 0;
}

int cmd_uptime(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool pretty = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == L"-p") pretty = true;
        else if (args[i] == L"-s") {}
        else return 2;
    }

    const std::uint64_t secs = GetTickCount64() / 1000ULL;
    const std::uint64_t days = secs / 86400ULL;
    const std::uint64_t hours = (secs % 86400ULL) / 3600ULL;
    const std::uint64_t mins = (secs % 3600ULL) / 60ULL;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[128];
    if (pretty) {
        std::snprintf(buf, sizeof(buf), "up %llu days, %llu hours, %llu minutes\n",
                      static_cast<unsigned long long>(days),
                      static_cast<unsigned long long>(hours),
                      static_cast<unsigned long long>(mins));
    } else {
        std::snprintf(buf, sizeof(buf), " %02u:%02u:%02u up %llu days, %2llu:%02llu\n",
                      st.wHour, st.wMinute, st.wSecond,
                      static_cast<unsigned long long>(days),
                      static_cast<unsigned long long>(hours),
                      static_cast<unsigned long long>(mins));
    }
    write_out(ctx, buf);
    return 0;
}

int cmd_uname(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool s = false, n = false, r = false, v = false, m = false, o = false;
    if (args.size() == 1) s = true;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                switch (a[j]) {
                    case L'a': s = n = r = v = m = o = true; break;
                    case L's': s = true; break;
                    case L'n': n = true; break;
                    case L'r': r = true; break;
                    case L'v': v = true; break;
                    case L'm': m = true; break;
                    case L'o': o = true; break;
                    default: return 2;
                }
            }
        }
    }

    wchar_t host[256] = L"windows";
    DWORD hlen = 256;
    GetComputerNameExW(ComputerNamePhysicalDnsHostname, host, &hlen);

    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    const char* arch = "unknown";
    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) arch = "x86_64";
    else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) arch = "aarch64";

    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW ovi{};
    ovi.dwOSVersionInfoSize = sizeof(ovi);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (fn) fn(&ovi);
    }

    char rel[64], ver[64];
    std::snprintf(rel, sizeof(rel), "%lu.%lu.%lu",
                  static_cast<unsigned long>(ovi.dwMajorVersion),
                  static_cast<unsigned long>(ovi.dwMinorVersion),
                  static_cast<unsigned long>(ovi.dwBuildNumber));
    std::snprintf(ver, sizeof(ver), "Build %lu", static_cast<unsigned long>(ovi.dwBuildNumber));

    std::string out;
    auto add = [&](const std::string& tok) {
        if (!out.empty()) out.push_back(' ');
        out += tok;
    };
    if (s) add("Windows_NT");
    if (n) add(w2u8(host));
    if (r) add(rel);
    if (v) add(ver);
    if (m) add(arch);
    if (o) add("Windows");
    out.push_back('\n');
    write_out(ctx, out);
    return 0;
}

} // namespace ux::win32::detail
