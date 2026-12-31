#include "internal.hpp"

#include <psapi.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace ux::win32::detail {

int cmd_ps(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool no_headers = false;
    bool want_wsl = false;
    bool want_host = true;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == L"--no-headers") no_headers = true;
        else if (a == L"--host") { want_host = true; want_wsl = false; }
        else if (a == L"--wsl") { want_host = false; want_wsl = true; }
        else if (a == L"--all") { want_host = true; want_wsl = true; }
        else if (a == L"aux" || a == L"-ef") continue;
        else return 2;
    }

    if (want_wsl && !want_host) {
        write_err(ctx, "ps: --wsl requires Tier 3 WSL daemon (Phase 4)\n");
        return 1;
    }

    std::string out;
    out.reserve(32 * 1024);
    if (!no_headers) {
        out += "NS   PID       PPID      RSS(KB)    COMMAND\n";
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        write_err(ctx, "ps: CreateToolhelp32Snapshot failed\n");
        return 1;
    }

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::uint64_t rss_kb = 0;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
            if (hp) {
                PROCESS_MEMORY_COUNTERS pmc{};
                if (GetProcessMemoryInfo(hp, &pmc, sizeof(pmc))) {
                    rss_kb = pmc.WorkingSetSize / 1024;
                }
                CloseHandle(hp);
            }
            char line[512];
            std::snprintf(
                line, sizeof(line),
                "win:%-10lu %-9lu %-10llu %s\n",
                static_cast<unsigned long>(pe.th32ProcessID),
                static_cast<unsigned long>(pe.th32ParentProcessID),
                static_cast<unsigned long long>(rss_kb),
                w2u8(pe.szExeFile).c_str());
            out += line;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    write_out(ctx, out);
    return 0;
}

int cmd_kill(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    if (args.size() < 2) {
        write_err(ctx, "kill: usage: kill [-9|-15|-TERM|-KILL] win:<pid>\n");
        return 2;
    }

    int rc = 0;
    bool saw_target = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        std::string a = w2u8(args[i]);
        if (a == "-l") {
            write_out(ctx, "9) SIGKILL  15) SIGTERM\n");
            return 0;
        }
        if (a == "-9" || a == "-KILL" || a == "-15" || a == "-TERM") continue;
        if (a.starts_with("-")) return 2;

        saw_target = true;
        if (a.starts_with("wsl:")) {
            write_err(ctx, "kill: wsl:<pid> requires Tier 3 WSL daemon (Phase 4)\n");
            rc = 1;
            continue;
        }
        if (!a.starts_with("win:")) {
            write_err(ctx, "kill: ambiguous PID '" + a + "' — specify win:<pid> or wsl:<pid>\n");
            rc = 1;
            continue;
        }
        const std::string num = a.substr(4);
        char* end = nullptr;
        unsigned long pid = std::strtoul(num.c_str(), &end, 10);
        if (!end || *end != '\0' || pid == 0) {
            write_err(ctx, "kill: invalid pid '" + a + "'\n");
            rc = 1;
            continue;
        }
        HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
        if (!hp) {
            write_err(ctx, "kill: cannot open win:" + std::to_string(pid) + "\n");
            rc = 1;
            continue;
        }
        if (!TerminateProcess(hp, 137)) {
            write_err(ctx, "kill: failed to terminate win:" + std::to_string(pid) + "\n");
            rc = 1;
        }
        CloseHandle(hp);
    }
    return saw_target ? rc : 2;
}

} // namespace ux::win32::detail
