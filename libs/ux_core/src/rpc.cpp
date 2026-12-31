#include "ux/core/rpc.hpp"

#include <cstring>

namespace ux::core::rpc {
namespace {

void put_u8(std::vector<std::uint8_t>& out, std::uint8_t v) { out.push_back(v); }

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

void put_i32(std::vector<std::uint8_t>& out, std::int32_t v) {
    put_u32(out, static_cast<std::uint32_t>(v));
}

void put_str(std::vector<std::uint8_t>& out, std::string_view s) {
    put_u32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
               reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

struct Reader {
    std::span<const std::uint8_t> data;
    std::size_t pos = 0;

    bool get_u8(std::uint8_t& v) noexcept {
        if (pos + 1 > data.size()) return false;
        v = data[pos++];
        return true;
    }
    bool get_u16(std::uint16_t& v) noexcept {
        if (pos + 2 > data.size()) return false;
        v = static_cast<std::uint16_t>(data[pos]) |
            static_cast<std::uint16_t>(data[pos + 1] << 8);
        pos += 2;
        return true;
    }
    bool get_u32(std::uint32_t& v) noexcept {
        if (pos + 4 > data.size()) return false;
        v = static_cast<std::uint32_t>(data[pos]) |
            (static_cast<std::uint32_t>(data[pos + 1]) << 8) |
            (static_cast<std::uint32_t>(data[pos + 2]) << 16) |
            (static_cast<std::uint32_t>(data[pos + 3]) << 24);
        pos += 4;
        return true;
    }
    bool get_i32(std::int32_t& v) noexcept {
        std::uint32_t u = 0;
        if (!get_u32(u)) return false;
        v = static_cast<std::int32_t>(u);
        return true;
    }
    bool get_str(std::string& s) {
        std::uint32_t len = 0;
        if (!get_u32(len)) return false;
        if (pos + len > data.size()) return false;
        s.assign(reinterpret_cast<const char*>(data.data() + pos), len);
        pos += len;
        return true;
    }
};

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

bool constant_time_eq_32(
    const std::array<std::uint8_t, kTokenBytes>& a,
    const std::array<std::uint8_t, kTokenBytes>& b) noexcept {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < kTokenBytes; ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

std::string bytes_to_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (auto b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::optional<std::array<std::uint8_t, kTokenBytes>> hex_to_token32(std::string_view hex) {
    if (hex.size() != kTokenBytes * 2) return std::nullopt;
    std::array<std::uint8_t, kTokenBytes> out{};
    for (std::size_t i = 0; i < kTokenBytes; ++i) {
        int hi = hex_val(hex[i * 2]);
        int lo = hex_val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return out;
}

std::vector<std::uint8_t> encode_frame(FrameType type, std::span<const std::uint8_t> payload) {
    std::vector<std::uint8_t> out;
    out.reserve(kHeaderSize + payload.size());
    put_u32(out, static_cast<std::uint32_t>(payload.size()));
    put_u8(out, static_cast<std::uint8_t>(type));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<std::uint8_t> encode_hello_auth(const std::array<std::uint8_t, kTokenBytes>& token) {
    return std::vector<std::uint8_t>(token.begin(), token.end());
}

std::optional<std::array<std::uint8_t, kTokenBytes>> decode_hello_auth(std::span<const std::uint8_t> payload) {
    if (payload.size() != kTokenBytes) return std::nullopt;
    std::array<std::uint8_t, kTokenBytes> out{};
    std::memcpy(out.data(), payload.data(), kTokenBytes);
    return out;
}

std::vector<std::uint8_t> encode_auth_ok(std::uint32_t version) {
    std::vector<std::uint8_t> out;
    put_u32(out, version);
    return out;
}

std::optional<std::uint32_t> decode_auth_ok(std::span<const std::uint8_t> payload) {
    Reader r{payload};
    std::uint32_t v = 0;
    if (!r.get_u32(v) || r.pos != payload.size()) return std::nullopt;
    return v;
}

std::vector<std::uint8_t> encode_exec_req(const ExecRequest& req) {
    std::vector<std::uint8_t> out;
    put_u8(out, req.is_tty ? 1 : 0);
    put_u16(out, req.cols);
    put_u16(out, req.rows);
    put_str(out, req.cwd);
    put_u32(out, static_cast<std::uint32_t>(req.env_delta.size()));
    for (const auto& [k, v] : req.env_delta) {
        put_str(out, k);
        put_str(out, v);
    }
    put_u32(out, static_cast<std::uint32_t>(req.argv.size()));
    for (const auto& a : req.argv) {
        put_str(out, a);
    }
    return out;
}

std::optional<ExecRequest> decode_exec_req(std::span<const std::uint8_t> payload) {
    Reader r{payload};
    ExecRequest req;
    std::uint8_t tty = 0;
    if (!r.get_u8(tty) || !r.get_u16(req.cols) || !r.get_u16(req.rows) || !r.get_str(req.cwd)) {
        return std::nullopt;
    }
    req.is_tty = (tty != 0);

    std::uint32_t env_count = 0;
    if (!r.get_u32(env_count) || env_count > 10000) return std::nullopt;
    req.env_delta.reserve(env_count);
    for (std::uint32_t i = 0; i < env_count; ++i) {
        std::string k, v;
        if (!r.get_str(k) || !r.get_str(v)) return std::nullopt;
        req.env_delta.emplace_back(std::move(k), std::move(v));
    }

    std::uint32_t argv_count = 0;
    if (!r.get_u32(argv_count) || argv_count > 100000) return std::nullopt;
    req.argv.reserve(argv_count);
    for (std::uint32_t i = 0; i < argv_count; ++i) {
        std::string a;
        if (!r.get_str(a)) return std::nullopt;
        req.argv.push_back(std::move(a));
    }
    if (r.pos != payload.size()) return std::nullopt;
    return req;
}

std::vector<std::uint8_t> encode_resize(std::uint16_t cols, std::uint16_t rows) {
    std::vector<std::uint8_t> out;
    put_u16(out, cols);
    put_u16(out, rows);
    return out;
}

std::optional<std::pair<std::uint16_t, std::uint16_t>> decode_resize(std::span<const std::uint8_t> payload) {
    Reader r{payload};
    std::uint16_t c = 0, rows = 0;
    if (!r.get_u16(c) || !r.get_u16(rows) || r.pos != payload.size()) return std::nullopt;
    return std::make_pair(c, rows);
}

std::vector<std::uint8_t> encode_signal(std::int32_t signum) {
    std::vector<std::uint8_t> out;
    put_i32(out, signum);
    return out;
}

std::optional<std::int32_t> decode_signal(std::span<const std::uint8_t> payload) {
    Reader r{payload};
    std::int32_t s = 0;
    if (!r.get_i32(s) || r.pos != payload.size()) return std::nullopt;
    return s;
}

std::vector<std::uint8_t> encode_exit(std::int32_t code) {
    std::vector<std::uint8_t> out;
    put_i32(out, code);
    return out;
}

std::optional<std::int32_t> decode_exit(std::span<const std::uint8_t> payload) {
    Reader r{payload};
    std::int32_t c = 0;
    if (!r.get_i32(c) || r.pos != payload.size()) return std::nullopt;
    return c;
}

std::vector<std::uint8_t> encode_error(std::string_view msg) {
    std::vector<std::uint8_t> out;
    put_str(out, msg);
    return out;
}

std::optional<std::string> decode_error(std::span<const std::uint8_t> payload) {
    Reader r{payload};
    std::string m;
    if (!r.get_str(m) || r.pos != payload.size()) return std::nullopt;
    return m;
}

void FrameDecoder::feed(std::span<const std::uint8_t> chunk) {
    buf_.insert(buf_.end(), chunk.begin(), chunk.end());
}

FrameDecoder::Status FrameDecoder::next(Frame& out) {
    if (buf_.size() < kHeaderSize) return Status::NeedMore;
    const std::uint32_t len =
        static_cast<std::uint32_t>(buf_[0]) |
        (static_cast<std::uint32_t>(buf_[1]) << 8) |
        (static_cast<std::uint32_t>(buf_[2]) << 16) |
        (static_cast<std::uint32_t>(buf_[3]) << 24);
    if (len > kMaxFrameSize) {
        buf_.clear();
        return Status::FrameTooLarge;
    }
    if (buf_.size() < kHeaderSize + len) return Status::NeedMore;

    out.type = static_cast<FrameType>(buf_[4]);
    out.payload.assign(buf_.begin() + kHeaderSize, buf_.begin() + kHeaderSize + len);
    buf_.erase(buf_.begin(), buf_.begin() + kHeaderSize + len);
    return Status::Ok;
}

} // namespace ux::core::rpc
