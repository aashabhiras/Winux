#pragma once

#include "ux/core/lexer.hpp"
#include "ux/core/path.hpp"

#include <string>
#include <string_view>

namespace ux::core {

enum class Tier {
    Tier1Builtin,
    Tier2Win32,
    Tier2WinExe,
    Tier3Wsl,
};

struct RouteDecision {
    Tier tier = Tier::Tier3Wsl;
    std::string reason;
    std::string target_distro; // Empty = default distro; non-empty = explicit wsl.exe -d <distro>
};

// Classify a single SimpleCommand according to the 3-tier + locality + allowlist rules.
RouteDecision route_command(
    const SimpleCommand& cmd,
    std::string_view cwd,
    PathKind cwd_kind,
    std::string_view default_distro = "kali-linux");

} // namespace ux::core
