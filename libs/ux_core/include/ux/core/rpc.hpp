#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ux::core::rpc {

inline constexpr std::uint32_t kAgentVersion = 1;
inline constexpr std::size_t kHeaderSize = 5; // u32 len_le + u8 type
inline constexpr std::size_t kMaxFrameSize = 4 * 1024 * 1024; // 4 MiB hard cap
inline constexpr std::size_t kTokenBytes = 32;
inline constexpr std::size_t kStreamChunkSize = 64 * 1024;

enum class FrameType : std::uint8_t {
    HelloAuth  = 0x01,
    AuthOk     = 0x02,
    Ping       = 0x03,
    Pong       = 0x04,
    ExecReq    = 0x10,
    StdinData  = 0x11,
    StdinEof   = 0x12,
    StdoutData = 0x13,
    StderrData = 0x14,
    Resize     = 0x15,
    Signal     = 0x16,
    Exit       = 0x17,
    Error      = 0xFF,
};

struct Frame {
    FrameType type = FrameType::Ping;
    std::vector<std::uint8_t> payload;
};

struct ExecRequest {
    bool is_tty = false;
    std::uint16_t cols = 80;
    std::uint16_t rows = 24;
    std::string cwd;
    std::vector<std::pair<std::string, std::string>> env_delta;
    std::vector<std::string> argv;
};

bool constant_time_eq_32(
    const std::array<std::uint8_t, kTokenBytes>& a,
    const std::array<std::uint8_t, kTokenBytes>& b) noexcept;

std::string bytes_to_hex(std::span<const std::uint8_t> bytes);
std::optional<std::array<std::uint8_t, kTokenBytes>> hex_to_token32(std::string_view hex);

// Encode a single length-prefixed frame: [u32 payload_len_le][u8 type][payload]
std::vector<std::uint8_t> encode_frame(FrameType type, std::span<const std::uint8_t> payload = {});

// Payload encoders / decoders
std::vector<std::uint8_t> encode_hello_auth(const std::array<std::uint8_t, kTokenBytes>& token);
std::optional<std::array<std::uint8_t, kTokenBytes>> decode_hello_auth(std::span<const std::uint8_t> payload);

std::vector<std::uint8_t> encode_auth_ok(std::uint32_t version);
std::optional<std::uint32_t> decode_auth_ok(std::span<const std::uint8_t> payload);

std::vector<std::uint8_t> encode_exec_req(const ExecRequest& req);
std::optional<ExecRequest> decode_exec_req(std::span<const std::uint8_t> payload);

std::vector<std::uint8_t> encode_resize(std::uint16_t cols, std::uint16_t rows);
std::optional<std::pair<std::uint16_t, std::uint16_t>> decode_resize(std::span<const std::uint8_t> payload);

std::vector<std::uint8_t> encode_signal(std::int32_t signum);
std::optional<std::int32_t> decode_signal(std::span<const std::uint8_t> payload);

std::vector<std::uint8_t> encode_exit(std::int32_t code);
std::optional<std::int32_t> decode_exit(std::span<const std::uint8_t> payload);

std::vector<std::uint8_t> encode_error(std::string_view msg);
std::optional<std::string> decode_error(std::span<const std::uint8_t> payload);

// Incremental frame decoder safe against arbitrary partial/fragmented reads.
class FrameDecoder {
public:
    enum class Status { Ok, NeedMore, FrameTooLarge };

    void feed(std::span<const std::uint8_t> chunk);
    Status next(Frame& out);
    void clear() noexcept { buf_.clear(); }

private:
    std::vector<std::uint8_t> buf_;
};

} // namespace ux::core::rpc
