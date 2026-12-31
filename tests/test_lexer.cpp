#include "ux/core/lexer.hpp"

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
    std::unordered_map<std::string, std::string> env{
        {"FOO", "bar"},
        {"EMPTY", ""},
        {"?", "42"},
    };

    {
        auto res = ux::core::lex_command_line("echo $? \"$?\"", env);
        CHECK(!res.use_bash_fallback && res.commands.size() == 1);
        CHECK(res.commands[0].argv[1].text == "42");
        CHECK(res.commands[0].argv[2].text == "42");
    }

    {
        auto res = ux::core::lex_command_line("ls -la *.log \"*.txt\" '$FOO' $FOO ${FOO}", env);
        CHECK(!res.use_bash_fallback);
        CHECK(res.commands.size() == 1);
        const auto& argv = res.commands[0].argv;
        CHECK(argv.size() == 7);
        CHECK(argv[0].text == "ls");
        CHECK(argv[1].text == "-la");
        CHECK(argv[2].text == "*.log" && argv[2].has_unquoted_glob);
        CHECK(argv[3].text == "*.txt" && !argv[3].has_unquoted_glob && argv[3].double_quoted);
        CHECK(argv[4].text == "$FOO" && argv[4].single_quoted);
        CHECK(argv[5].text == "bar");
        CHECK(argv[6].text == "bar");
    }

    {
        auto res = ux::core::lex_command_line("ps aux | grep chrome && echo done || echo fail", env);
        CHECK(!res.use_bash_fallback);
        CHECK(res.commands.size() == 4);
        CHECK(res.commands[0].next_op == ux::core::OpKind::Pipe);
        CHECK(res.commands[1].next_op == ux::core::OpKind::And);
        CHECK(res.commands[2].next_op == ux::core::OpKind::Or);
        CHECK(!res.commands[3].has_next);
    }

    {
        auto res = ux::core::lex_command_line(
            "echo ${FOO:-fb} ${EMPTY:-fb} ${UNSET:-fb} ${EMPTY-fb} ${UNSET-fb} \"${UNSET:-hi}\"", env);
        CHECK(!res.use_bash_fallback);
        CHECK(res.commands.size() == 1);
        const auto& argv = res.commands[0].argv;
        CHECK(argv.size() == 7);
        CHECK(argv[1].text == "bar");
        CHECK(argv[2].text == "fb");
        CHECK(argv[3].text == "fb");
        CHECK(argv[4].text == "");
        CHECK(argv[5].text == "fb");
        CHECK(argv[6].text == "hi");
    }

    const char* complex_cases[] = {
        "echo $(date)",
        "echo `whoami`",
        "echo ${FOO:=default}",
        "echo ${#FOO}",
        "echo $((1 + 2))",
        "diff <(ls a) <(ls b)",
        "cat <<EOF",
        "cmd 2>&1",
        "for f in *.txt; do echo $f; done",
        "sleep 1 &",
        "(cd /tmp && ls)",
        "echo 'unclosed",
    };
    for (auto* c : complex_cases) {
        auto res = ux::core::lex_command_line(c, env);
        CHECK(res.use_bash_fallback && !res.fallback_reason.empty());
    }

    std::cout << "test_lexer passed\n";
    return 0;
}
