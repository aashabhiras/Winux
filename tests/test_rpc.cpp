#include "ux/core/rpc.hpp"

#include <cstdlib>
#include <iostream>

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n"; \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

int main() {
    using namespace ux::core::rpc;

    // Constant-time token check & hex round-trip
    std::array<std::uint8_t, kTokenBytes> tok{};
    for (std::size_t i = 0; i < kTokenBytes; ++i) tok[i] = static_cast<std::uint8_t>(i * 7 + 3);
    auto tok2 = tok;
    CHECK(constant_time_eq_32(tok, tok2));
    tok2[31] ^= 1;
    CHECK(!constant_time_eq_32(tok, tok2));
    auto hex = bytes_to_hex(tok);
    auto parsed = hex_to_token32(hex);
    CHECK(parsed.has_value() && constant_time_eq_32(tok, *parsed));
    CHECK(!hex_to_token32("deadbeef").has_value());

    // ExecReq round-trip through 1-byte fragmented reads
    ExecRequest req;
    req.is_tty = true;
    req.cols = 120;
    req.rows = 40;
    req.cwd = "/home/user";
    req.env_delta = {{"FOO", "bar"}};
    req.argv = {"awk", "{print $1}"};

    auto wire = encode_frame(FrameType::ExecReq, encode_exec_req(req));
    FrameDecoder dec;
    Frame f;
    for (std::size_t i = 0; i + 1 < wire.size(); ++i) {
        dec.feed(std::span<const std::uint8_t>(&wire[i], 1));
        CHECK(dec.next(f) == FrameDecoder::Status::NeedMore);
    }
    dec.feed(std::span<const std::uint8_t>(&wire.back(), 1));
    CHECK(dec.next(f) == FrameDecoder::Status::Ok);
    CHECK(f.type == FrameType::ExecReq);
    auto decoded = decode_exec_req(f.payload);
    CHECK(decoded.has_value());
    CHECK(decoded->is_tty && decoded->cols == 120 && decoded->rows == 40);
    CHECK(decoded->cwd == "/home/user");
    CHECK(decoded->env_delta.size() == 1 && decoded->env_delta[0].first == "FOO");
    CHECK(decoded->argv.size() == 2 && decoded->argv[1] == "{print $1}");

    // Oversized frame rejection (> 4 MiB)
    std::vector<std::uint8_t> bad = {0x01, 0x00, 0x40, 0x00, 0x13}; // 4 MiB + 1
    dec.feed(bad);
    CHECK(dec.next(f) == FrameDecoder::Status::FrameTooLarge);

    std::cout << "test_rpc passed\n";
    return 0;
}
