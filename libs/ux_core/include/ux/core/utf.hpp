#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ux::core {

// Strict UTF-8 <-> UTF-16 conversions.
// Returns std::nullopt on malformed UTF-8 or lone UTF-16 surrogates.
std::optional<std::u16string> utf8_to_utf16(std::string_view src) noexcept;
std::optional<std::string> utf16_to_utf8(std::u16string_view src) noexcept;

#ifdef _WIN32
std::optional<std::wstring> utf8_to_wide(std::string_view src) noexcept;
std::optional<std::string> wide_to_utf8(std::wstring_view src) noexcept;
#endif

} // namespace ux::core
