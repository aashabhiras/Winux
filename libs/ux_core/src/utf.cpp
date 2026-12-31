#include "ux/core/utf.hpp"

#include <cstdint>

namespace ux::core {

std::optional<std::u16string> utf8_to_utf16(std::string_view src) noexcept {
    try {
        std::u16string out;
        out.reserve(src.size());
        std::size_t i = 0;
        const std::size_t n = src.size();

        while (i < n) {
            const auto b0 = static_cast<std::uint8_t>(src[i]);
            std::uint32_t cp = 0;

            if (b0 < 0x80) {
                cp = b0;
                i += 1;
            } else if ((b0 & 0xE0) == 0xC0) {
                if (i + 1 >= n) return std::nullopt;
                const auto b1 = static_cast<std::uint8_t>(src[i + 1]);
                if ((b1 & 0xC0) != 0x80) return std::nullopt;
                cp = ((b0 & 0x1F) << 6) | (b1 & 0x3F);
                if (cp < 0x80) return std::nullopt; // overlong
                i += 2;
            } else if ((b0 & 0xF0) == 0xE0) {
                if (i + 2 >= n) return std::nullopt;
                const auto b1 = static_cast<std::uint8_t>(src[i + 1]);
                const auto b2 = static_cast<std::uint8_t>(src[i + 2]);
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return std::nullopt;
                cp = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
                if (cp < 0x800) return std::nullopt;               // overlong
                if (cp >= 0xD800 && cp <= 0xDFFF) return std::nullopt; // surrogate
                i += 3;
            } else if ((b0 & 0xF8) == 0xF0) {
                if (i + 3 >= n) return std::nullopt;
                const auto b1 = static_cast<std::uint8_t>(src[i + 1]);
                const auto b2 = static_cast<std::uint8_t>(src[i + 2]);
                const auto b3 = static_cast<std::uint8_t>(src[i + 3]);
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
                    return std::nullopt;
                cp = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) return std::nullopt;
                i += 4;
            } else {
                return std::nullopt;
            }

            if (cp <= 0xFFFF) {
                out.push_back(static_cast<char16_t>(cp));
            } else {
                cp -= 0x10000;
                out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
            }
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::string> utf16_to_utf8(std::u16string_view src) noexcept {
    try {
        std::string out;
        out.reserve(src.size());
        std::size_t i = 0;
        const std::size_t n = src.size();

        while (i < n) {
            const auto u0 = static_cast<std::uint16_t>(src[i]);
            std::uint32_t cp = 0;

            if (u0 >= 0xD800 && u0 <= 0xDBFF) {
                if (i + 1 >= n) return std::nullopt; // lone high surrogate
                const auto u1 = static_cast<std::uint16_t>(src[i + 1]);
                if (u1 < 0xDC00 || u1 > 0xDFFF) return std::nullopt;
                cp = 0x10000 + ((static_cast<std::uint32_t>(u0 - 0xD800) << 10) |
                                static_cast<std::uint32_t>(u1 - 0xDC00));
                i += 2;
            } else if (u0 >= 0xDC00 && u0 <= 0xDFFF) {
                return std::nullopt; // lone low surrogate
            } else {
                cp = u0;
                i += 1;
            }

            if (cp < 0x80) {
                out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

#ifdef _WIN32
std::optional<std::wstring> utf8_to_wide(std::string_view src) noexcept {
    auto u16 = utf8_to_utf16(src);
    if (!u16) return std::nullopt;
    try {
        std::wstring out;
        out.reserve(u16->size());
        for (char16_t ch : *u16) out.push_back(static_cast<wchar_t>(ch));
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::string> wide_to_utf8(std::wstring_view src) noexcept {
    try {
        std::u16string u16;
        u16.reserve(src.size());
        for (wchar_t ch : src) u16.push_back(static_cast<char16_t>(ch));
        return utf16_to_utf8(u16);
    } catch (...) {
        return std::nullopt;
    }
}
#endif

} // namespace ux::core
