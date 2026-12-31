#include "ux/core/utf.hpp"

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
    auto u16 = ux::core::utf8_to_utf16("hello world");
    CHECK(u16.has_value());
    auto u8 = ux::core::utf16_to_utf8(*u16);
    CHECK(u8.has_value() && *u8 == "hello world");

    const std::string emoji = "hi \xF0\x9F\x98\x80!";
    auto eu16 = ux::core::utf8_to_utf16(emoji);
    CHECK(eu16.has_value() && eu16->size() == 6);
    auto eu8 = ux::core::utf16_to_utf8(*eu16);
    CHECK(eu8.has_value() && *eu8 == emoji);

    CHECK(!ux::core::utf8_to_utf16("\xFF\xFE").has_value());
    CHECK(!ux::core::utf8_to_utf16("\xC0\xAF").has_value());
    CHECK(!ux::core::utf8_to_utf16("\xE0\x80").has_value());

    std::u16string lone_hi;
    lone_hi.push_back(0xD800);
    CHECK(!ux::core::utf16_to_utf8(lone_hi).has_value());

    std::u16string lone_lo;
    lone_lo.push_back(0xDC00);
    CHECK(!ux::core::utf16_to_utf8(lone_lo).has_value());

    std::cout << "test_utf passed\n";
    return 0;
}
