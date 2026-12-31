#include "ux/core/lexer.hpp"

#include <cctype>

namespace ux::core {
namespace {

bool is_ident_start(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool is_ident_char(char c) noexcept {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

bool is_control_keyword(std::string_view word) noexcept {
    static constexpr std::string_view kKeywords[] = {
        "if", "then", "elif", "else", "fi",
        "for", "while", "until", "do", "done",
        "case", "esac", "select", "function",
        "eval", "exec", "trap",
    };
    for (auto k : kKeywords) {
        if (word == k) return true;
    }
    return false;
}

std::string lookup_var(
    std::string_view name,
    const std::unordered_map<std::string, std::string>& env) {
    auto it = env.find(std::string(name));
    if (it != env.end()) return it->second;
    return {};
}

// Returns true if ${body} is a safe fast-path expansion: IDENT, IDENT:-default, or IDENT-default.
bool is_simple_braced_var(std::string_view body) noexcept {
    if (body.empty() || !is_ident_start(body[0])) return false;
    std::size_t k = 1;
    while (k < body.size() && is_ident_char(body[k])) ++k;
    if (k == body.size()) return true;
    if (body[k] == '-') return true; // ${VAR-default}
    if (body[k] == ':' && k + 1 < body.size() && body[k + 1] == '-') return true; // ${VAR:-default}
    return false;
}

std::string expand_braced_var(
    std::string_view body,
    const std::unordered_map<std::string, std::string>& env) {
    std::size_t k = 0;
    while (k < body.size() && is_ident_char(body[k])) ++k;
    std::string name(body.substr(0, k));
    auto it = env.find(name);
    if (k == body.size()) {
        return (it != env.end()) ? it->second : std::string();
    }
    if (body[k] == ':' && k + 1 < body.size() && body[k + 1] == '-') {
        const std::string_view def = body.substr(k + 2);
        return (it != env.end() && !it->second.empty()) ? it->second : std::string(def);
    }
    if (body[k] == '-') {
        const std::string_view def = body.substr(k + 1);
        return (it != env.end()) ? it->second : std::string(def);
    }
    return {};
}

} // namespace

std::string detect_complex_syntax(std::string_view line) {
    bool in_single = false;
    bool in_double = false;
    bool at_cmd_start = true;
    const std::size_t n = line.size();

    for (std::size_t i = 0; i < n; ++i) {
        const char c = line[i];

        if (in_single) {
            if (c == '\'') in_single = false;
            continue;
        }
        if (c == '\\' && i + 1 < n) {
            const char nxt = line[i + 1];
            // Preserve Windows backslash path separators inside unquoted tokens like C:\foo or \\wsl.localhost\...
            if (nxt == ' ' || nxt == '\t' || nxt == '\'' || nxt == '"' || nxt == '$' ||
                nxt == '|' || nxt == '&' || nxt == ';' || nxt == '<' || nxt == '>' ||
                nxt == '(' || nxt == ')' || nxt == '{' || nxt == '}' || nxt == '`') {
                ++i;
            }
            at_cmd_start = false;
            continue;
        }
        if (in_double) {
            if (c == '"') {
                in_double = false;
            } else if (c == '`') {
                return "backtick command substitution";
            } else if (c == '$' && i + 1 < n) {
                if (line[i + 1] == '(') {
                    return (i + 2 < n && line[i + 2] == '(') ? "arithmetic expansion" : "command substitution";
                }
                if (line[i + 1] == '{') {
                    const auto close = line.find('}', i + 2);
                    if (close != std::string_view::npos) {
                        const auto body = line.substr(i + 2, close - (i + 2));
                        if (!is_simple_braced_var(body)) return "parameter expansion operator";
                        i = close;
                        continue;
                    }
                }
            }
            continue;
        }

        // Unquoted context
        if (c == '#') {
            if (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t') break; // comment
        }
        if (c == '\'') { in_single = true; at_cmd_start = false; continue; }
        if (c == '"') { in_double = true; at_cmd_start = false; continue; }
        if (c == '`') return "backtick command substitution";
        if (c == '$' && i + 1 < n) {
            if (line[i + 1] == '(') {
                return (i + 2 < n && line[i + 2] == '(') ? "arithmetic expansion" : "command substitution";
            }
            if (line[i + 1] == '{') {
                const auto close = line.find('}', i + 2);
                if (close != std::string_view::npos) {
                    const auto body = line.substr(i + 2, close - (i + 2));
                    if (!is_simple_braced_var(body)) return "parameter expansion operator";
                    i = close;
                    at_cmd_start = false;
                    continue;
                }
            }
        }
        if (c == '<' && i + 1 < n && line[i + 1] == '<') return "heredoc";
        if (c == '<' && i + 1 < n && line[i + 1] == '(') return "process substitution";
        if (c == '>' && i + 1 < n && line[i + 1] == '(') return "process substitution";
        if (c == '<' && i + 1 < n && line[i + 1] == '&') return "fd redirection";
        if (c == '2' && i + 1 < n && line[i + 1] == '>') return "stderr redirection";
        if (c == '&' && i + 1 < n && line[i + 1] == '>') return "combined redirection";
        if (c == '|' && i + 1 < n && line[i + 1] == '&') return "combined pipe";
        if (c == '(' || c == ')' || c == '{' || c == '}') return "subshell or group";
        if (c == '&') {
            if (i + 1 < n && line[i + 1] == '&') {
                ++i;
                at_cmd_start = true;
                continue;
            }
            return "background operator";
        }
        if (c == '|' || c == ';') {
            if (c == '|' && i + 1 < n && line[i + 1] == '|') ++i;
            at_cmd_start = true;
            continue;
        }
        if (c == ' ' || c == '\t') continue;

        if (at_cmd_start) {
            std::size_t j = i;
            while (j < n && is_ident_char(line[j])) ++j;
            const auto word = line.substr(i, j - i);
            if (j == n || line[j] == ' ' || line[j] == '\t' || line[j] == ';' || line[j] == '|') {
                if (is_control_keyword(word)) return "control keyword";
            } else if (!word.empty() && is_ident_start(word[0]) && line[j] == '=') {
                return "shell variable assignment";
            }
            at_cmd_start = false;
        }
    }
    if (in_single || in_double) return "unclosed quote";
    return {};
}

LexResult lex_command_line(
    std::string_view line,
    const std::unordered_map<std::string, std::string>& env) {
    LexResult result;
    std::string reason = detect_complex_syntax(line);
    if (!reason.empty()) {
        result.use_bash_fallback = true;
        result.fallback_reason = std::move(reason);
        return result;
    }

    SimpleCommand cur_cmd;
    bool pending_redir = false;
    OpKind pending_redir_kind = OpKind::RedirOut;

    auto flush_word = [&](Word w) {
        if (pending_redir) {
            cur_cmd.redirects.push_back(Redirect{pending_redir_kind, std::move(w)});
            pending_redir = false;
        } else {
            cur_cmd.argv.push_back(std::move(w));
        }
    };

    auto flush_cmd = [&](bool has_next, OpKind op) {
        if (!cur_cmd.argv.empty() || !cur_cmd.redirects.empty()) {
            cur_cmd.has_next = has_next;
            cur_cmd.next_op = op;
            result.commands.push_back(std::move(cur_cmd));
            cur_cmd = SimpleCommand{};
        }
    };

    std::size_t i = 0;
    const std::size_t n = line.size();

    while (i < n) {
        while (i < n && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        if (i >= n) break;
        if (line[i] == '#') break;

        // Operators
        if (line[i] == '|') {
            if (i + 1 < n && line[i + 1] == '|') {
                flush_cmd(true, OpKind::Or);
                i += 2;
            } else {
                flush_cmd(true, OpKind::Pipe);
                i += 1;
            }
            continue;
        }
        if (line[i] == '&' && i + 1 < n && line[i + 1] == '&') {
            flush_cmd(true, OpKind::And);
            i += 2;
            continue;
        }
        if (line[i] == ';') {
            flush_cmd(true, OpKind::Semi);
            i += 1;
            continue;
        }
        if (line[i] == '>') {
            if (i + 1 < n && line[i + 1] == '>') {
                pending_redir = true;
                pending_redir_kind = OpKind::RedirApp;
                i += 2;
            } else {
                pending_redir = true;
                pending_redir_kind = OpKind::RedirOut;
                i += 1;
            }
            continue;
        }
        if (line[i] == '<') {
            pending_redir = true;
            pending_redir_kind = OpKind::RedirIn;
            i += 1;
            continue;
        }

        // Read one word
        Word w;
        while (i < n) {
            const char c = line[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '|' || c == '&' || c == ';' ||
                c == '>' || c == '<') {
                break;
            }
            if (c == '\'') {
                w.single_quoted = true;
                ++i;
                while (i < n && line[i] != '\'') {
                    w.text.push_back(line[i++]);
                }
                if (i < n) ++i;
            } else if (c == '"') {
                w.double_quoted = true;
                ++i;
                while (i < n && line[i] != '"') {
                    if (line[i] == '\\' && i + 1 < n) {
                        const char nxt = line[i + 1];
                        if (nxt == '"' || nxt == '\\' || nxt == '$') {
                            w.text.push_back(nxt);
                            i += 2;
                            continue;
                        }
                    }
                    if (line[i] == '$' && i + 1 < n) {
                        if (line[i + 1] == '?') {
                            w.text += lookup_var("?", env);
                            i += 2;
                            continue;
                        }
                        if (line[i + 1] == '{') {
                            const auto close = line.find('}', i + 2);
                            if (close != std::string_view::npos) {
                                w.text += expand_braced_var(line.substr(i + 2, close - (i + 2)), env);
                                i = close + 1;
                                continue;
                            }
                        } else if (is_ident_start(line[i + 1])) {
                            std::size_t j = i + 2;
                            while (j < n && is_ident_char(line[j])) ++j;
                            w.text += lookup_var(line.substr(i + 1, j - (i + 1)), env);
                            i = j;
                            continue;
                        }
                    }
                    w.text.push_back(line[i++]);
                }
                if (i < n) ++i;
            } else if (c == '\\' && i + 1 < n) {
                const char nxt = line[i + 1];
                // Preserve Windows path backslashes (C:\a\b, \\wsl.localhost\...) unless escaping a POSIX metachar.
                if (nxt == ' ' || nxt == '\t' || nxt == '\'' || nxt == '"' || nxt == '$' ||
                    nxt == '|' || nxt == '&' || nxt == ';' || nxt == '<' || nxt == '>' ||
                    nxt == '(' || nxt == ')' || nxt == '{' || nxt == '}' || nxt == '`' ||
                    nxt == '*' || nxt == '?' || nxt == '[') {
                    w.text.push_back(nxt);
                    i += 2;
                } else {
                    w.text.push_back('\\');
                    ++i;
                }
            } else if (c == '$' && i + 1 < n) {
                if (line[i + 1] == '?') {
                    w.text += lookup_var("?", env);
                    i += 2;
                    continue;
                }
                if (line[i + 1] == '{') {
                    const auto close = line.find('}', i + 2);
                    if (close != std::string_view::npos) {
                        w.text += expand_braced_var(line.substr(i + 2, close - (i + 2)), env);
                        i = close + 1;
                        continue;
                    }
                } else if (is_ident_start(line[i + 1])) {
                    std::size_t j = i + 2;
                    while (j < n && is_ident_char(line[j])) ++j;
                    w.text += lookup_var(line.substr(i + 1, j - (i + 1)), env);
                    i = j;
                    continue;
                }
                w.text.push_back(line[i++]);
            } else {
                if (c == '*' || c == '?' || c == '[') w.has_unquoted_glob = true;
                w.text.push_back(c);
                ++i;
            }
        }
        flush_word(std::move(w));
    }

    flush_cmd(false, OpKind::Semi);
    return result;
}

} // namespace ux::core
