#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ux::core {

enum class IoErr {
    Ok,
    Eof,
    BrokenPipe,
    Interrupted,
    AccessDenied,
    NotFound,
    InvalidArg,
    IoFailure,
};

struct IoResult {
    std::size_t bytes = 0;
    IoErr err = IoErr::Ok;
};

class IReader {
public:
    virtual ~IReader() = default;
    virtual IoResult read(std::span<std::uint8_t> dst) = 0;
    virtual void close() {}
};

class IWriter {
public:
    virtual ~IWriter() = default;
    virtual IoResult write(std::span<const std::uint8_t> src) = 0;
    virtual void close() {}
    virtual bool is_tty() const noexcept { return false; }

    IoResult write_str(std::string_view s) {
        return write(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
    }
};

struct IoCtx {
    IReader* in = nullptr;
    IWriter* out = nullptr;
    IWriter* err = nullptr;
    std::wstring cwd;
    std::unordered_map<std::string, std::string> env;
    std::atomic<bool>* cancelled = nullptr;
    bool color_enabled = false;

    bool is_cancelled() const noexcept {
        return cancelled != nullptr && cancelled->load(std::memory_order_relaxed);
    }
};

// Bounded thread-safe ring-buffer pipe for in-process Tier 1 <-> Tier 1/2/3 streaming.
class RingBufferPipe {
public:
    explicit RingBufferPipe(std::size_t capacity = 64 * 1024);

    IReader& reader() noexcept;
    IWriter& writer() noexcept;

    void close_read() noexcept;
    void close_write() noexcept;

private:
    struct State {
        std::vector<std::uint8_t> buf;
        std::size_t head = 0;
        std::size_t tail = 0;
        std::size_t count = 0;
        bool read_closed = false;
        bool write_closed = false;
        std::mutex mu;
        std::condition_variable cv_not_empty;
        std::condition_variable cv_not_full;
    };

    class PipeReader final : public IReader {
    public:
        explicit PipeReader(std::shared_ptr<State> st) : st_(std::move(st)) {}
        IoResult read(std::span<std::uint8_t> dst) override;
        void close() override;
    private:
        std::shared_ptr<State> st_;
    };

    class PipeWriter final : public IWriter {
    public:
        explicit PipeWriter(std::shared_ptr<State> st) : st_(std::move(st)) {}
        IoResult write(std::span<const std::uint8_t> src) override;
        void close() override;
    private:
        std::shared_ptr<State> st_;
    };

    std::shared_ptr<State> state_;
    PipeReader reader_;
    PipeWriter writer_;
};

// Simple in-memory reader/writer helpers for unit tests and internal capture.
class MemoryReader final : public IReader {
public:
    explicit MemoryReader(std::string data) : data_(std::move(data)) {}
    IoResult read(std::span<std::uint8_t> dst) override;
private:
    std::string data_;
    std::size_t pos_ = 0;
};

class MemoryWriter final : public IWriter {
public:
    IoResult write(std::span<const std::uint8_t> src) override;
    const std::string& data() const noexcept { return data_; }
    void clear() noexcept { data_.clear(); }
private:
    std::string data_;
};

} // namespace ux::core
