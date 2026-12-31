#include "ux/core/io.hpp"

#include <algorithm>
#include <cstring>

namespace ux::core {

RingBufferPipe::RingBufferPipe(std::size_t capacity)
    : state_(std::make_shared<State>()),
      reader_(state_),
      writer_(state_) {
    state_->buf.resize(capacity > 0 ? capacity : 64 * 1024);
}

IReader& RingBufferPipe::reader() noexcept { return reader_; }
IWriter& RingBufferPipe::writer() noexcept { return writer_; }

void RingBufferPipe::close_read() noexcept { reader_.close(); }
void RingBufferPipe::close_write() noexcept { writer_.close(); }

IoResult RingBufferPipe::PipeReader::read(std::span<std::uint8_t> dst) {
    if (dst.empty()) return {0, IoErr::Ok};
    std::unique_lock<std::mutex> lock(st_->mu);
    st_->cv_not_empty.wait(lock, [&] {
        return st_->count > 0 || st_->write_closed || st_->read_closed;
    });
    if (st_->read_closed) return {0, IoErr::Eof};
    if (st_->count == 0 && st_->write_closed) return {0, IoErr::Eof};

    const std::size_t to_read = std::min(dst.size(), st_->count);
    const std::size_t cap = st_->buf.size();
    const std::size_t first = std::min(to_read, cap - st_->head);
    std::memcpy(dst.data(), st_->buf.data() + st_->head, first);
    if (to_read > first) {
        std::memcpy(dst.data() + first, st_->buf.data(), to_read - first);
    }
    st_->head = (st_->head + to_read) % cap;
    st_->count -= to_read;
    lock.unlock();
    st_->cv_not_full.notify_all();
    return {to_read, IoErr::Ok};
}

void RingBufferPipe::PipeReader::close() {
    std::lock_guard<std::mutex> lock(st_->mu);
    st_->read_closed = true;
    st_->cv_not_full.notify_all();
    st_->cv_not_empty.notify_all();
}

IoResult RingBufferPipe::PipeWriter::write(std::span<const std::uint8_t> src) {
    if (src.empty()) return {0, IoErr::Ok};
    std::size_t written = 0;
    const std::size_t cap = st_->buf.size();

    while (written < src.size()) {
        std::unique_lock<std::mutex> lock(st_->mu);
        st_->cv_not_full.wait(lock, [&] {
            return st_->count < cap || st_->read_closed || st_->write_closed;
        });
        if (st_->read_closed || st_->write_closed) {
            return {written, IoErr::BrokenPipe};
        }
        const std::size_t avail = cap - st_->count;
        const std::size_t chunk = std::min(src.size() - written, avail);
        const std::size_t first = std::min(chunk, cap - st_->tail);
        std::memcpy(st_->buf.data() + st_->tail, src.data() + written, first);
        if (chunk > first) {
            std::memcpy(st_->buf.data(), src.data() + written + first, chunk - first);
        }
        st_->tail = (st_->tail + chunk) % cap;
        st_->count += chunk;
        written += chunk;
        lock.unlock();
        st_->cv_not_empty.notify_all();
    }
    return {written, IoErr::Ok};
}

void RingBufferPipe::PipeWriter::close() {
    std::lock_guard<std::mutex> lock(st_->mu);
    st_->write_closed = true;
    st_->cv_not_empty.notify_all();
    st_->cv_not_full.notify_all();
}

IoResult MemoryReader::read(std::span<std::uint8_t> dst) {
    if (pos_ >= data_.size()) return {0, IoErr::Eof};
    const std::size_t n = std::min(dst.size(), data_.size() - pos_);
    std::memcpy(dst.data(), data_.data() + pos_, n);
    pos_ += n;
    return {n, IoErr::Ok};
}

IoResult MemoryWriter::write(std::span<const std::uint8_t> src) {
    data_.append(reinterpret_cast<const char*>(src.data()), src.size());
    return {src.size(), IoErr::Ok};
}

} // namespace ux::core
