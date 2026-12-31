#pragma once

#include "ux/core/rpc.hpp"
#include "ux/core/utf.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>

namespace ux::cli {

// RAII guard guaranteeing Windows console mode is always restored on exit.
struct ConsoleModeGuard {
    HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD orig_in = 0;
    DWORD orig_out = 0;
    bool active = false;

    bool enable_raw_vt() {
        if (!GetConsoleMode(h_in, &orig_in) || !GetConsoleMode(h_out, &orig_out)) {
            return false;
        }
        DWORD new_out = orig_out | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
        DWORD new_in = (orig_in & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)) |
                       ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT;
        if (!SetConsoleMode(h_out, new_out) || !SetConsoleMode(h_in, new_in)) {
            SetConsoleMode(h_out, orig_out);
            SetConsoleMode(h_in, orig_in);
            return false;
        }
        active = true;
        return true;
    }

    ~ConsoleModeGuard() {
        if (active) {
            SetConsoleMode(h_in, orig_in);
            SetConsoleMode(h_out, orig_out);
        }
    }
};

// Always query the VISIBLE viewport (srWindow), NEVER dwSize (which includes scrollback!).
inline std::pair<std::uint16_t, std::uint16_t> query_console_viewport() {
    CONSOLE_SCREEN_BUFFER_INFO csbi{};
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
        return {80, 24};
    }
    int cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
    int rows = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
    return {
        static_cast<std::uint16_t>(cols > 0 ? cols : 80),
        static_cast<std::uint16_t>(rows > 0 ? rows : 24),
    };
}

// Reads one batch of UTF-8 input bytes or a resize event from raw VT console.
// Loops wRepeatCount times and buffers UTF-16 high surrogates across records.
inline bool read_vt_input_step(
    HANDLE h_in,
    wchar_t& pending_high_surrogate,
    std::string& out_utf8,
    bool& out_resized,
    std::uint16_t& out_cols,
    std::uint16_t& out_rows) {
    out_utf8.clear();
    out_resized = false;

    INPUT_RECORD rec{};
    DWORD got = 0;
    if (!ReadConsoleInputW(h_in, &rec, 1, &got) || got == 0) return false;

    if (rec.EventType == WINDOW_BUFFER_SIZE_EVENT) {
        auto [c, r] = query_console_viewport();
        out_cols = c;
        out_rows = r;
        out_resized = true;
        return true;
    }

    if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown) {
        const auto& ke = rec.Event.KeyEvent;
        const wchar_t wc = ke.uChar.UnicodeChar;
        if (wc == 0) return true;

        std::u16string u16;
        for (WORD rep = 0; rep < (ke.wRepeatCount ? ke.wRepeatCount : 1); ++rep) {
            if (wc >= 0xD800 && wc <= 0xDBFF) {
                pending_high_surrogate = wc;
            } else if (wc >= 0xDC00 && wc <= 0xDFFF && pending_high_surrogate != 0) {
                u16.push_back(static_cast<char16_t>(pending_high_surrogate));
                u16.push_back(static_cast<char16_t>(wc));
                pending_high_surrogate = 0;
            } else {
                pending_high_surrogate = 0;
                u16.push_back(static_cast<char16_t>(wc));
            }
        }
        if (!u16.empty()) {
            if (auto u8 = ux::core::utf16_to_utf8(u16)) {
                out_utf8 = std::move(*u8);
            }
        }
    }
    return true;
}

} // namespace ux::cli
