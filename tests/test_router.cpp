#include "ux/core/exit.hpp"
#include "ux/core/lexer.hpp"
#include "ux/core/router.hpp"

#include <cstdlib>
#include <iostream>
#include <unordered_map>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

int main() {
    using ux::core::PathKind;
    using ux::core::Tier;
    std::unordered_map<std::string, std::string> env;

    CHECK(ux::core::map_exec_error(ux::core::kErrFileNotFound) == 127);
    CHECK(ux::core::map_exec_error(ux::core::kErrAccessDenied) == 126);
    CHECK(ux::core::map_operand_error(ux::core::kErrFileNotFound) == 1);
    CHECK(ux::core::map_operand_error(ux::core::kErrAccessDenied) == 1);
    CHECK(ux::core::map_operand_error(ux::core::kErrInvalidParameter) == 2);
    CHECK(ux::core::map_operand_error(ux::core::kErrOperationAborted) == 130);

    auto route = [&](const char* line, PathKind cwd_kind) {
        auto lex = ux::core::lex_command_line(line, env);
        CHECK(!lex.use_bash_fallback && lex.commands.size() == 1);
        return ux::core::route_command(lex.commands[0], "C:\\", cwd_kind, "kali-linux");
    };

    CHECK(route("ls -la", PathKind::Ntfs).tier == Tier::Tier1Builtin);
    CHECK(route("grep -rn TODO C:\\src", PathKind::Ntfs).tier == Tier::Tier1Builtin);

    CHECK(route("ls --group-directories-first", PathKind::Ntfs).tier == Tier::Tier3Wsl);
    CHECK(route("grep -P foo bar", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    CHECK(route("ls -la", PathKind::WslExt4).tier == Tier::Tier3Wsl);
    CHECK(route("ls \\\\wsl.localhost\\kali-linux\\home\\user", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    CHECK(route("cp C:\\a.txt \\\\wsl.localhost\\kali-linux\\home\\user\\", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    auto d = route("ls \\\\wsl.localhost\\Debian\\etc", PathKind::Ntfs);
    CHECK(d.tier == Tier::Tier3Wsl && d.target_distro == "Debian");

    CHECK(route("ps aux", PathKind::Ntfs).tier == Tier::Tier2Win32);
    CHECK(route("ps --forest", PathKind::Ntfs).tier == Tier::Tier3Wsl);
    CHECK(route("ss -tulnp", PathKind::Ntfs).tier == Tier::Tier2Win32);
    CHECK(route("ip addr", PathKind::Ntfs).tier == Tier::Tier2Win32);
    CHECK(route("ip route", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    CHECK(route("tar -czf a.tar.gz dir", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    // Regression checks from audit (0031094)
    CHECK(route("uniq -c file.txt", PathKind::Ntfs).tier == Tier::Tier1Builtin);
    CHECK(route("uniq in.txt out.txt", PathKind::Ntfs).tier == Tier::Tier3Wsl);
    CHECK(route("uniq -c in.txt out.txt", PathKind::Ntfs).tier == Tier::Tier3Wsl);
    CHECK(route("sort -k 2 file.txt", PathKind::Ntfs).tier == Tier::Tier1Builtin);
    CHECK(route("sort -k 2 -k 1 file.txt", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    // Native Windows *.exe routing (v0.1.1)
    CHECK(route("notepad.exe", PathKind::Ntfs).tier == Tier::Tier2WinExe);
    CHECK(route("shutdown.exe /s /t 60", PathKind::Ntfs).tier == Tier::Tier2WinExe);
    CHECK(route("IPCONFIG.EXE /all", PathKind::Ntfs).tier == Tier::Tier2WinExe);
    CHECK(route("/mnt/c/Windows/System32/ipconfig.exe /all", PathKind::Ntfs).tier == Tier::Tier2WinExe);
    CHECK(route("shutdown /s /t 60", PathKind::Ntfs).tier == Tier::Tier3Wsl);
    CHECK(route("/usr/bin/foo.exe", PathKind::Ntfs).tier == Tier::Tier3Wsl);

    std::cout << "test_router passed\n";
    return 0;
}
