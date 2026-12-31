#include "../apps/ux_cli/src/pipeline.hpp"

#include "ux/core/io.hpp"
#include "ux/core/lexer.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <unordered_map>

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

int main() {
    ux::cli::PipelineEnv penv;
    penv.cwd = "C:\\";
    penv.cwd_kind = ux::core::PathKind::Ntfs;

    // 1. Multi-stage Tier 1 -> Tier 1 -> Tier 1 pipeline
    {
        auto lex = ux::core::lex_command_line("echo -e \"a\\nb\\nc\" | cat | wc -l", penv.env);
        CHECK(!lex.use_bash_fallback && lex.commands.size() == 3);
        ux::core::MemoryReader mr("");
        ux::core::MemoryWriter mo, me;
        std::atomic<bool> cancelled{false};
        int rc = ux::cli::run_pipeline(lex.commands, penv, &mr, &mo, &me, &cancelled);
        CHECK(rc == 0);
        CHECK(mo.data() == "3\n");
    }

    // 2. Binary-safety test: 1 MiB payload containing \r\n, NULs, and 0xFF must be byte-exact!
    {
        std::string binary;
        binary.resize(1024 * 1024);
        for (std::size_t i = 0; i < binary.size(); ++i) {
            if (i % 7 == 0) binary[i] = '\r';
            else if (i % 7 == 1) binary[i] = '\n';
            else binary[i] = static_cast<char>(i & 0xFF);
        }

        auto lex = ux::core::lex_command_line("cat | cat", penv.env);
        ux::core::MemoryReader mr(binary);
        ux::core::MemoryWriter mo, me;
        std::atomic<bool> cancelled{false};
        int rc = ux::cli::run_pipeline(lex.commands, penv, &mr, &mo, &me, &cancelled);
        CHECK(rc == 0);
        CHECK(mo.data().size() == binary.size());
        CHECK(mo.data() == binary);
    }

    // 3. Tier 2 -> Tier 1 pipeline (ps --host | grep win:)
    {
        auto lex = ux::core::lex_command_line("ps --host | grep win:", penv.env);
        ux::core::MemoryReader mr("");
        ux::core::MemoryWriter mo, me;
        std::atomic<bool> cancelled{false};
        int rc = ux::cli::run_pipeline(lex.commands, penv, &mr, &mo, &me, &cancelled);
        CHECK(rc == 0);
        CHECK(mo.data().find("win:") != std::string::npos);
    }

    // 4. Native NTFS redirects: >, >>, <, and /dev/null
    {
        wchar_t tmp_base[MAX_PATH];
        CHECK(GetTempPathW(MAX_PATH, tmp_base) > 0);
        std::string tmp_file = ux::core::wide_to_utf8(tmp_base).value() + "ux_redir_test_" +
                               std::to_string(GetCurrentProcessId()) + ".txt";
        auto run_line = [&](const std::string& line, std::string& out) {
            auto lex = ux::core::lex_command_line(line, penv.env);
            CHECK(!lex.use_bash_fallback && ux::cli::redirects_are_ntfs_safe(lex.commands, penv));
            ux::core::MemoryReader mr("");
            ux::core::MemoryWriter mo, me;
            std::atomic<bool> cancelled{false};
            int rc = ux::cli::run_pipeline(lex.commands, penv, &mr, &mo, &me, &cancelled);
            out = mo.data();
            return rc;
        };

        std::string out;
        CHECK(run_line("echo hello > \"" + tmp_file + "\"", out) == 0);
        CHECK(run_line("echo world >> \"" + tmp_file + "\"", out) == 0);
        CHECK(run_line("cat < \"" + tmp_file + "\" | wc -l", out) == 0);
        CHECK(out == "2\n");
        CHECK(run_line("echo discarded > /dev/null", out) == 0);
        CHECK(out.empty());

        DeleteFileW(ux::core::utf8_to_wide(tmp_file).value().c_str());
    }

    std::cout << "test_pipes passed\n";
    return 0;
}
