#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ux::core {

enum class OpKind {
    Pipe,       // |
    And,        // &&
    Or,         // ||
    Semi,       // ;
    RedirOut,   // >
    RedirApp,   // >>
    RedirIn,    // <
};

struct Word {
    std::string text;
    bool single_quoted = false;
    bool double_quoted = false;
    bool has_unquoted_glob = false; // true if *, ?, or [ appeared outside quotes
};

struct Redirect {
    OpKind kind;
    Word target;
};

struct SimpleCommand {
    std::vector<Word> argv;
    std::vector<Redirect> redirects;
    OpKind next_op = OpKind::Semi; // connector to the following command
    bool has_next = false;
};

struct LexResult {
    bool use_bash_fallback = false;
    std::string fallback_reason;
    std::vector<SimpleCommand> commands;
};

// Detect POSIX constructs outside the safe fast-path subset.
// Returns empty string if safe, or a short reason string if bash -c is required.
std::string detect_complex_syntax(std::string_view line);

// Parse a command line using fast-path POSIX rules.
// Expands $VAR / ${VAR} using env (unknown -> empty). Does NOT execute anything.
LexResult lex_command_line(
    std::string_view line,
    const std::unordered_map<std::string, std::string>& env);

} // namespace ux::core
