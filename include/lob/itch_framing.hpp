#pragma once

// Nasdaq TotalView-ITCH 5.0: binary file framing and the common message header.
//
// File framing (Nasdaq's ITCH download files): each message is preceded by a
// 2-byte big-endian length, then that many bytes of message. Every message
// starts with the same 11-byte header:
//
//   offset 0  len 1  message type (ASCII letter)
//   offset 1  len 2  stock locate (0 for market-wide messages)
//   offset 3  len 2  tracking number
//   offset 5  len 6  timestamp, nanoseconds since midnight
//
// All integers are big-endian and unsigned. Message bodies are decoded in M3.2;
// this header only frames messages and reads the common header.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string_view>
#include <vector>

namespace lob::itch {

inline constexpr std::size_t kHeaderLen = 11;

[[nodiscard]] constexpr std::uint16_t be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}
[[nodiscard]] constexpr std::uint32_t be32(const std::uint8_t* p) noexcept {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) |
           std::uint32_t{p[3]};
}
[[nodiscard]] constexpr std::uint64_t be48(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 6; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}
[[nodiscard]] constexpr std::uint64_t be64(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

struct Header {
    char type;
    std::uint16_t locate;
    std::uint16_t tracking;
    std::uint64_t timestamp_ns;
};

// Precondition: msg.size() >= kHeaderLen.
[[nodiscard]] inline Header read_header(std::span<const std::uint8_t> msg) noexcept {
    return {static_cast<char>(msg[0]), be16(&msg[1]), be16(&msg[3]), be48(&msg[5])};
}

// Fixed length of each ITCH 5.0 message type (from the specification), or 0 if
// the type is unknown.
[[nodiscard]] constexpr std::size_t message_length(char type) noexcept {
    switch (type) {
    case 'S':
        return 12; // system event
    case 'R':
        return 39; // stock directory
    case 'H':
        return 25; // stock trading action
    case 'Y':
        return 20; // Reg SHO restriction
    case 'L':
        return 26; // market participant position
    case 'V':
        return 35; // MWCB decline level
    case 'W':
        return 12; // MWCB status
    case 'K':
        return 28; // IPO quoting period
    case 'J':
        return 35; // LULD auction collar
    case 'h':
        return 21; // operational halt
    case 'A':
        return 36; // add order, no MPID
    case 'F':
        return 40; // add order with MPID
    case 'E':
        return 31; // order executed
    case 'C':
        return 36; // order executed with price
    case 'X':
        return 23; // order cancel (partial)
    case 'D':
        return 19; // order delete
    case 'U':
        return 35; // order replace
    case 'P':
        return 44; // trade (non-cross, hidden order)
    case 'Q':
        return 40; // cross trade
    case 'B':
        return 19; // broken trade
    case 'I':
        return 50; // net order imbalance (NOII)
    case 'N':
        return 20; // retail price improvement indicator
    case 'O':
        return 48; // direct listing with capital raise
    default:
        return 0;
    }
}

// The 8-byte, space-padded stock symbol field at `offset`, with padding removed.
[[nodiscard]] inline std::string_view stock_field(std::span<const std::uint8_t> msg,
                                                  std::size_t offset) noexcept {
    std::string_view s(reinterpret_cast<const char*>(&msg[offset]), 8);
    while (!s.empty() && s.back() == ' ') {
        s.remove_suffix(1);
    }
    return s;
}

// Streams length-prefixed messages from a FILE* through a large buffer.
// The span returned by next() points into the buffer and is valid until the
// next call.
class FrameReader {
public:
    enum class Status { Ok, End, Truncated };

    explicit FrameReader(std::FILE* in, std::size_t buffer_bytes = std::size_t{1} << 20);

    // Ok: `msg` holds the next message. End: clean end of input. Truncated: the
    // input ended inside a length prefix or message.
    Status next(std::span<const std::uint8_t>& msg);

    [[nodiscard]] std::uint64_t messages_read() const noexcept { return count_; }
    [[nodiscard]] std::uint64_t bytes_read() const noexcept { return consumed_total_; }

private:
    // Ensure at least `n` unread bytes are buffered. False if the input ends first.
    bool fill(std::size_t n);

    std::FILE* in_;
    std::vector<std::uint8_t> buf_;
    std::size_t begin_ = 0; // first unread byte
    std::size_t end_ = 0;   // one past the last buffered byte
    std::uint64_t count_ = 0;
    std::uint64_t consumed_total_ = 0;
};

} // namespace lob::itch
