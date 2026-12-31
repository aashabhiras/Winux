#pragma once

#include <cstdint>

namespace ux::core {

// Standard Win32 error constants (mirrors winerror.h so ux_core compiles cleanly on Linux too).
inline constexpr std::uint32_t kErrSuccess = 0;
inline constexpr std::uint32_t kErrFileNotFound = 2;
inline constexpr std::uint32_t kErrPathNotFound = 3;
inline constexpr std::uint32_t kErrAccessDenied = 5;
inline constexpr std::uint32_t kErrSharingViolation = 32;
inline constexpr std::uint32_t kErrInvalidParameter = 87;
inline constexpr std::uint32_t kErrModNotFound = 126;
inline constexpr std::uint32_t kErrBadArguments = 160;
inline constexpr std::uint32_t kErrOperationAborted = 995;

// Use ONLY for command lookup / process launch failures (POSIX 126 / 127).
int map_exec_error(std::uint32_t win32_err) noexcept;

// Use for builtin file/directory operand failures (maps missing/denied -> 1, never 126/127).
int map_operand_error(std::uint32_t win32_err) noexcept;

} // namespace ux::core
