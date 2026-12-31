#include "ux/builtins/registry.hpp"
#include "ux/core/io.hpp"
#include "ux/core/utf.hpp"

#include <windows.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

namespace {

struct RunOut {
    int code = 0;
    std::string out;
    std::string err;
};

RunOut run_cmd(const std::wstring& cwd, std::string_view name, std::vector<std::wstring> args,
               std::string stdin_data = "") {
    ux::core::MemoryReader mr(std::move(stdin_data));
    ux::core::MemoryWriter mo, me;
    std::atomic<bool> cancelled{false};
    ux::core::IoCtx ctx;
    ctx.in = &mr;
    ctx.out = &mo;
    ctx.err = &me;
    ctx.cwd = cwd;
    ctx.cancelled = &cancelled;

    args.insert(args.begin(), ux::core::utf8_to_wide(name).value());
    int rc = ux::builtins::run_builtin(name, args, ctx);
    return RunOut{rc, mo.data(), me.data()};
}

void write_file(const std::wstring& path, std::string_view content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    CHECK(WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr));
    CloseHandle(h);
}

} // namespace

int main() {
    CHECK(ux::builtins::registered_count() == 33);

    // Test RingBufferPipe streaming + EOF + BrokenPipe
    {
        ux::core::RingBufferPipe pipe(16);
        std::string payload = "hello streaming ring buffer world!";
        std::string received;
        std::thread writer([&] {
            auto res = pipe.writer().write_str(payload);
            CHECK(res.err == ux::core::IoErr::Ok && res.bytes == payload.size());
            pipe.close_write();
        });
        std::uint8_t buf[7];
        while (true) {
            auto r = pipe.reader().read(buf);
            if (r.bytes > 0) received.append(reinterpret_cast<const char*>(buf), r.bytes);
            if (r.err == ux::core::IoErr::Eof) break;
            CHECK(r.err == ux::core::IoErr::Ok);
        }
        writer.join();
        CHECK(received == payload);

        ux::core::RingBufferPipe p2(8);
        p2.close_read();
        auto wr = p2.writer().write_str("abc");
        CHECK(wr.err == ux::core::IoErr::BrokenPipe);
    }

    // Create isolated temp NTFS workspace
    wchar_t tmp_base[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, tmp_base) > 0);
    std::wstring root = std::wstring(tmp_base) + L"ux_test_builtins_" + std::to_wstring(GetCurrentProcessId());
    CHECK(CreateDirectoryW(root.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);

    // 1. echo
    auto r = run_cmd(root, "echo", {L"-n", L"-e", L"hi\\tthere"});
    CHECK(r.code == 0 && r.out == "hi\tthere");

    // 2. pwd
    r = run_cmd(root, "pwd", {});
    CHECK(r.code == 0 && r.out.find("ux_test_builtins_") != std::string::npos);

    // 3. mkdir -p
    r = run_cmd(root, "mkdir", {L"-p", L"sub/deep"});
    CHECK(r.code == 0);

    // 4. touch
    r = run_cmd(root, "touch", {L"empty.txt"});
    CHECK(r.code == 0);

    // Write test data
    std::wstring f1 = root + L"\\sample.txt";
    write_file(f1, "alpha\nbeta\ngamma\ndelta\nTODO fix this\n");

    // 5. cat (binary-safe + missing operand MUST return 1, not 127)
    r = run_cmd(root, "cat", {L"sample.txt"});
    CHECK(r.code == 0 && r.out.find("TODO fix this") != std::string::npos);
    r = run_cmd(root, "cat", {L"does_not_exist.txt"});
    CHECK(r.code == 1);

    // 6. head
    r = run_cmd(root, "head", {L"-n", L"2", L"sample.txt"});
    CHECK(r.code == 0 && r.out == "alpha\nbeta\n");

    // 7. tail
    r = run_cmd(root, "tail", {L"-n", L"2", L"sample.txt"});
    CHECK(r.code == 0 && r.out == "delta\nTODO fix this\n");

    // 8. wc
    r = run_cmd(root, "wc", {L"-l", L"sample.txt"});
    CHECK(r.code == 0 && r.out.starts_with("5 "));

    // 9. grep (0 match, 1 no match, 2 invalid regex)
    r = run_cmd(root, "grep", {L"-n", L"-i", L"todo", L"sample.txt"});
    CHECK(r.code == 0 && r.out == "5:TODO fix this\n");
    r = run_cmd(root, "grep", {L"NONEXISTENT_XYZ", L"sample.txt"});
    CHECK(r.code == 1);
    r = run_cmd(root, "grep", {L"-E", L"[invalid", L"sample.txt"});
    CHECK(r.code == 2);

    // 10. cp
    r = run_cmd(root, "cp", {L"sample.txt", L"sub/deep/copied.txt"});
    CHECK(r.code == 0);

    // 11. mv
    r = run_cmd(root, "mv", {L"sub/deep/copied.txt", L"sub/moved.txt"});
    CHECK(r.code == 0);

    // 12. ls
    r = run_cmd(root, "ls", {L"-l", L"sub"});
    CHECK(r.code == 0 && r.out.find("moved.txt") != std::string::npos);

    // 13. find
    r = run_cmd(root, "find", {L".", L"-name", L"*.txt", L"-type", L"f"});
    CHECK(r.code == 0 && r.out.find("moved.txt") != std::string::npos && r.out.find("sample.txt") != std::string::npos);

    // 14. which (builtin lookup)
    r = run_cmd(root, "which", {L"grep"});
    CHECK(r.code == 0 && r.out.find("ux builtin") != std::string::npos);

    // 15. chmod (octal + $LXMOD EA read via ls -l)
    r = run_cmd(root, "chmod", {L"0755", L"sample.txt"});
    CHECK(r.code == 0);
    r = run_cmd(root, "ls", {L"-l", root});
    CHECK(r.code == 0 && r.out.find("sample.txt") != std::string::npos);

    // 16. rm -rf cleanup
    r = run_cmd(root, "rm", {L"-rf", root});
    CHECK(r.code == 0);
    CHECK(GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES);

    // Missing rm operand without -f returns 1 (never 127)
    r = run_cmd(root, "rm", {L"C:\\nonexistent_ux_file_xyz"});
    CHECK(r.code == 1);

    // Regression checks from audit (0031094)
    r = run_cmd(root, "cut", {L"-f3-1"}, "a\tb\tc\n");
    CHECK(r.code == 2);
    r = run_cmd(root, "cut", {L"-f99999999999999999999999999"}, "a\tb\n");
    CHECK(r.code == 2);

    r = run_cmd(root, "printf", {L"%d\\n", L"abc"});
    CHECK(r.code == 1 && r.out == "0\n" && r.err.find("invalid number") != std::string::npos);
    r = run_cmd(root, "printf", {L"%d\\n", L""});
    CHECK(r.code == 0 && r.out == "0\n" && r.err.empty());

    r = run_cmd(root, "seq", {L"1", L"0", L"5"});
    CHECK(r.code == 1 && r.err.find("zero increment") != std::string::npos);
    r = run_cmd(root, "seq", {L"9223372036854775806", L"2", L"9223372036854775807"});
    CHECK(r.code == 0 && r.out == "9223372036854775806\n");

    r = run_cmd(root, "expr", {L"-9223372036854775808", L"/", L"-1"});
    CHECK(r.code == 2 && r.err.find("overflow") != std::string::npos);
    r = run_cmd(root, "expr", {L"-9223372036854775808", L"%", L"-1"});
    CHECK(r.code == 2 && r.err.find("overflow") != std::string::npos);

    r = run_cmd(root, "tee", {L"C:\\ux_definitely_missing_dir_xyz\\out.txt"}, "hi\n");
    CHECK(r.code == 1 && r.err.find("cannot open") != std::string::npos);

    r = run_cmd(root, "date", {L"+%Y-%m-%d"});
    CHECK(r.code == 0 && r.out.size() == 11);

    // sort concatenating files without trailing newline
    CHECK(CreateDirectoryW(root.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
    write_file(root + L"\\s1.txt", "beta");
    write_file(root + L"\\s2.txt", "alpha");
    r = run_cmd(root, "sort", {L"s1.txt", L"s2.txt"});
    CHECK(r.code == 0 && r.out == "alpha\nbeta\n");
    r = run_cmd(root, "rm", {L"-rf", root});
    CHECK(r.code == 0);

    std::cout << "test_builtins passed\n";
    return 0;
}
