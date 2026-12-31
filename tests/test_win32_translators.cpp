#include "ux/core/io.hpp"
#include "ux/core/utf.hpp"
#include "ux/win32/registry.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

namespace {

struct Out { int rc; std::string out; std::string err; };

Out run_w32(std::string_view name, std::vector<std::wstring> args) {
    ux::core::MemoryReader mr("");
    ux::core::MemoryWriter mo, me;
    std::atomic<bool> cancelled{false};
    ux::core::IoCtx ctx;
    ctx.in = &mr; ctx.out = &mo; ctx.err = &me;
    ctx.cwd = L"C:\\";
    ctx.cancelled = &cancelled;
    args.insert(args.begin(), ux::core::utf8_to_wide(name).value());
    int rc = ux::win32::run_translator(name, args, ctx);
    return {rc, mo.data(), me.data()};
}

} // namespace

int main() {
    CHECK(ux::win32::registered_count() == 13);

    // Ensure normalize_crlf is strictly false on C++ Win32 translators, true on pbpaste/xclip
    CHECK(!ux::win32::find_translator("ps")->normalize_crlf);
    CHECK(!ux::win32::find_translator("df")->normalize_crlf);
    CHECK(!ux::win32::find_translator("free")->normalize_crlf);
    CHECK(ux::win32::find_translator("pbpaste")->normalize_crlf);
    CHECK(ux::win32::find_translator("xclip")->normalize_crlf);

    // ps --host
    auto r = run_w32("ps", {L"--host"});
    CHECK(r.rc == 0 && r.out.find("win:") != std::string::npos);

    // kill enforces explicit namespace on bare numeric PID
    r = run_w32("kill", {L"-9", L"12345"});
    CHECK(r.rc == 1 && r.err.find("ambiguous") != std::string::npos);
    r = run_w32("kill", {L"-l"});
    CHECK(r.rc == 0 && r.out.find("SIGKILL") != std::string::npos);

    // df -h
    r = run_w32("df", {L"-h"});
    CHECK(r.rc == 0 && r.out.find("Filesystem") != std::string::npos && r.out.find("/mnt/c") != std::string::npos);

    // free -h
    r = run_w32("free", {L"-h"});
    CHECK(r.rc == 0 && r.out.find("Mem:") != std::string::npos && r.out.find("Swap:") != std::string::npos);

    // uptime
    r = run_w32("uptime", {L"-p"});
    CHECK(r.rc == 0 && r.out.starts_with("up "));

    // uname -a
    r = run_w32("uname", {L"-a"});
    CHECK(r.rc == 0 && r.out.find("Windows_NT") != std::string::npos);

    // ip addr
    r = run_w32("ip", {L"addr"});
    CHECK(r.rc == 0 && !r.out.empty());

    // ss -tulnp
    r = run_w32("ss", {L"-tulnp"});
    CHECK(r.rc == 0 && r.out.find("Netid") != std::string::npos);

    std::cout << "test_win32_translators passed\n";
    return 0;
}
