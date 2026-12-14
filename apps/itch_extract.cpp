// Extracts one symbol from a full-day Nasdaq ITCH 5.0 file.
//
//   gunzip -c 01302019.NASDAQ_ITCH50.gz | itch_extract AAPL > AAPL.itch
//
// Keeps, in original order and framing:
//   - market-wide messages (stock locate 0: system events, MWCB, ...)
//   - every message whose stock locate belongs to SYMBOL (learned from its
//     Stock Directory 'R' message, which Nasdaq sends before any order activity)
// Writes a per-type message count for the kept messages to stderr.
//
// Exit status: 0 ok, 1 symbol not found or bad input, 2 usage/IO error.

#include "lob/itch_framing.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string_view>

namespace {

using namespace lob::itch;

bool write_frame(std::span<const std::uint8_t> msg) {
    const std::uint8_t len[2] = {static_cast<std::uint8_t>(msg.size() >> 8),
                                 static_cast<std::uint8_t>(msg.size() & 0xFF)};
    return std::fwrite(len, 1, 2, stdout) == 2 &&
           std::fwrite(msg.data(), 1, msg.size(), stdout) == msg.size();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s SYMBOL < full_day.itch > symbol.itch\n", argv[0]);
        return 2;
    }
    const std::string_view symbol = argv[1];
    if (symbol.empty() || symbol.size() > 8) {
        std::fprintf(stderr, "error: symbol must be 1-8 characters\n");
        return 2;
    }

    FrameReader reader(stdin, std::size_t{4} << 20);
    std::optional<std::uint16_t> locate;
    std::array<std::uint64_t, 128> kept{};
    std::uint64_t kept_total = 0;
    std::uint64_t bad_length = 0;

    std::span<const std::uint8_t> msg;
    FrameReader::Status st;
    while ((st = reader.next(msg)) == FrameReader::Status::Ok) {
        if (msg.size() < kHeaderLen) {
            ++bad_length;
            continue;
        }
        const Header h = read_header(msg);
        const std::size_t expected = message_length(h.type);
        if (expected != 0 && expected != msg.size()) {
            ++bad_length;
        }
        if (!locate && h.type == 'R' && msg.size() >= 19 && stock_field(msg, 11) == symbol) {
            locate = h.locate;
        }
        if (h.locate == 0 || (locate && h.locate == *locate)) {
            if (!write_frame(msg)) {
                std::fprintf(stderr, "error: write failed\n");
                return 2;
            }
            ++kept[static_cast<unsigned char>(h.type) & 0x7F];
            ++kept_total;
        }
    }

    std::fprintf(stderr, "read %llu messages (%llu bytes)%s\n",
                 static_cast<unsigned long long>(reader.messages_read()),
                 static_cast<unsigned long long>(reader.bytes_read()),
                 st == FrameReader::Status::Truncated ? " -- INPUT TRUNCATED" : "");
    if (bad_length != 0) {
        std::fprintf(stderr, "warning: %llu messages had an unexpected length\n",
                     static_cast<unsigned long long>(bad_length));
    }
    if (!locate) {
        std::fprintf(stderr, "error: no Stock Directory message for %.*s\n",
                     static_cast<int>(symbol.size()), symbol.data());
        return 1;
    }
    std::fprintf(stderr, "%.*s: stock locate %u, kept %llu messages\n",
                 static_cast<int>(symbol.size()), symbol.data(), *locate,
                 static_cast<unsigned long long>(kept_total));
    for (int t = 0; t < 128; ++t) {
        if (kept[t] != 0) {
            std::fprintf(stderr, "  %c %12llu\n", t, static_cast<unsigned long long>(kept[t]));
        }
    }
    return st == FrameReader::Status::Truncated || bad_length != 0 ? 1 : 0;
}
