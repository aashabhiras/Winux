#include "ux/core/path.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

int main() {
    using ux::core::PathKind;

    CHECK(ux::core::classify_path("C:\\Users\\dev\\app.py") == PathKind::Ntfs);
    CHECK(ux::core::classify_path("/mnt/c/Users/dev") == PathKind::Ntfs);
    CHECK(ux::core::classify_path("\\\\wsl.localhost\\kali-linux\\home\\u") == PathKind::WslExt4);
    CHECK(ux::core::classify_path("\\\\wsl$\\kali-linux\\etc\\hosts") == PathKind::WslExt4);
    CHECK(ux::core::classify_path("/home/user") == PathKind::WslExt4);

    CHECK(ux::core::win_to_wsl_path("C:\\Users\\dev\\app.py") == "/mnt/c/Users/dev/app.py");
    CHECK(ux::core::win_to_wsl_path("d:/work/file.txt") == "/mnt/d/work/file.txt");
    CHECK(ux::core::win_to_wsl_path("\\\\?\\C:\\long\\path") == "/mnt/c/long/path");
    CHECK(ux::core::wsl_to_win_path("/mnt/c/Users/dev/app.py") == "C:\\Users\\dev\\app.py");

    CHECK(ux::core::translate_arg_for_wsl("https://example.com/a", false, false) == "https://example.com/a");
    CHECK(ux::core::translate_arg_for_wsl("s/a/b/", false, false) == "s/a/b/");
    CHECK(ux::core::translate_arg_for_wsl("C:\\a\\b", true, false) == "C:\\a\\b");
    CHECK(ux::core::translate_arg_for_wsl("C:\\a\\b", false, true) == "C:\\a\\b");
    CHECK(ux::core::translate_arg_for_wsl("C:\\a\\b", false, false) == "/mnt/c/a/b");

    std::string long_p = "C:\\" + std::string(260, 'a');
    CHECK(ux::core::ensure_long_path_prefix(long_p).starts_with("\\\\?\\"));
    CHECK(!ux::core::ensure_long_path_prefix("C:\\short.txt").starts_with("\\\\?\\"));

    auto unc = ux::core::parse_wsl_unc("\\\\wsl.localhost\\kali-linux\\home\\user\\app.cpp");
    CHECK(unc.has_value());
    CHECK(unc->distro == "kali-linux");
    CHECK(unc->linux_path == "/home/user/app.cpp");

    std::cout << "test_paths passed\n";
    return 0;
}
