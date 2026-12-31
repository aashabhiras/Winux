#include "ux/core/io.hpp"
#include "ux/core/lexer.hpp"
#include "ux/core/path.hpp"
#include "ux/core/rpc.hpp"
#include "ux/core/utf.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

int main() {
    // 1. Malformed UTF-8 fuzz samples
    const std::string bad_utf8[] = {
        std::string("\x80", 1),
        std::string("\xC1\xBF", 2),
        std::string("\xED\xA0\x80", 3), // UTF-16 surrogate in UTF-8
        std::string("\xF4\x90\x80\x80", 4), // > U+10FFFF
        std::string("\xF0\x9F\x98", 3), // truncated 4-byte emoji
    };
    for (const auto& s : bad_utf8) {
        CHECK(!ux::core::utf8_to_utf16(s).has_value());
    }

    // 2. Extreme quoting & escaped metacharacters
    {
        std::unordered_map<std::string, std::string> env{{"X", "val"}};
        auto r = ux::core::lex_command_line("echo \"a\\\"b\\\\c$X\" 'literal $X `x` $(y)' a\\ b", env);
        CHECK(!r.use_bash_fallback);
        CHECK(r.commands.size() == 1);
        const auto& a = r.commands[0].argv;
        CHECK(a.size() == 4);
        CHECK(a[1].text == "a\"b\\cval");
        CHECK(a[2].text == "literal $X `x` $(y)" && a[2].single_quoted);
        CHECK(a[3].text == "a b");
    }

    // 3. 300+ char NTFS path long-path prefix & round-trip
    {
        std::string long_win = "C:\\" + std::string(310, 'x');
        std::string prefixed = ux::core::ensure_long_path_prefix(long_win);
        CHECK(prefixed.starts_with("\\\\?\\"));
        CHECK(ux::core::ensure_long_path_prefix(prefixed) == prefixed); // idempotent
        auto wsl = ux::core::win_to_wsl_path(prefixed);
        CHECK(wsl.has_value() && wsl->starts_with("/mnt/c/"));
    }

    // 4. Coalesced multi-frame RPC decode + corrupt oversized header
    {
        using namespace ux::core::rpc;
        auto f1 = encode_frame(FrameType::Ping);
        auto f2 = encode_frame(FrameType::Exit, encode_exit(42));
        auto f3 = encode_frame(FrameType::Error, encode_error("boom"));
        std::vector<std::uint8_t> combined;
        combined.insert(combined.end(), f1.begin(), f1.end());
        combined.insert(combined.end(), f2.begin(), f2.end());
        combined.insert(combined.end(), f3.begin(), f3.end());

        FrameDecoder dec;
        dec.feed(combined);
        Frame out;
        CHECK(dec.next(out) == FrameDecoder::Status::Ok && out.type == FrameType::Ping);
        CHECK(dec.next(out) == FrameDecoder::Status::Ok && out.type == FrameType::Exit &&
              decode_exit(out.payload) == 42);
        CHECK(dec.next(out) == FrameDecoder::Status::Ok && out.type == FrameType::Error &&
              decode_error(out.payload) == "boom");
        CHECK(dec.next(out) == FrameDecoder::Status::NeedMore);

        std::vector<std::uint8_t> huge = {0xFF, 0xFF, 0xFF, 0x7F, 0x13};
        dec.feed(huge);
        CHECK(dec.next(out) == FrameDecoder::Status::FrameTooLarge);
    }

    // 5. Concurrent RingBufferPipe backpressure & early reader close
    {
        ux::core::RingBufferPipe pipe(32);
        std::atomic<bool> writer_broken{false};
        std::thread w([&] {
            std::string big(1024 * 64, 'A');
            auto res = pipe.writer().write_str(big);
            if (res.err == ux::core::IoErr::BrokenPipe) writer_broken.store(true);
        });
        std::uint8_t tmp[16];
        auto r = pipe.reader().read(tmp);
        CHECK(r.err == ux::core::IoErr::Ok && r.bytes == 16);
        pipe.close_read();
        w.join();
        CHECK(writer_broken.load());
    }

    std::cout << "test_edge_cases passed\n";
    return 0;
}
