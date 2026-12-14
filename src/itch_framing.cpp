#include "lob/itch_framing.hpp"

#include <cstring>

namespace lob::itch {

FrameReader::FrameReader(std::FILE* in, std::size_t buffer_bytes)
    : in_(in), buf_(buffer_bytes < 4096 ? 4096 : buffer_bytes) {}

bool FrameReader::fill(std::size_t n) {
    if (end_ - begin_ >= n) {
        return true;
    }
    // Move the unread tail to the front, then read as much as fits.
    const std::size_t unread = end_ - begin_;
    if (begin_ != 0) {
        std::memmove(buf_.data(), buf_.data() + begin_, unread);
        begin_ = 0;
        end_ = unread;
    }
    while (end_ - begin_ < n) {
        const std::size_t got = std::fread(buf_.data() + end_, 1, buf_.size() - end_, in_);
        if (got == 0) {
            return false;
        }
        end_ += got;
    }
    return true;
}

FrameReader::Status FrameReader::next(std::span<const std::uint8_t>& msg) {
    if (!fill(2)) {
        return end_ == begin_ ? Status::End : Status::Truncated;
    }
    // A 2-byte length is at most 65535, far below the buffer size, so fill() can
    // always satisfy it.
    const std::size_t len = be16(buf_.data() + begin_);
    if (!fill(2 + len)) {
        return Status::Truncated;
    }
    msg = std::span<const std::uint8_t>(buf_.data() + begin_ + 2, len);
    begin_ += 2 + len;
    consumed_total_ += 2 + len;
    ++count_;
    return Status::Ok;
}

} // namespace lob::itch
