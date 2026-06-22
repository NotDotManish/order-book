#include "lob/itch_framing.hpp"

#include <cstdio>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace lob::itch {
namespace {

struct FileCloser {
    void operator()(std::FILE* f) const noexcept { std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, FileCloser>;

File open_fixture(const std::string& name) {
    const std::string path = std::string(LOB_FIXTURE_DIR) + "/itch/" + name;
    File f(std::fopen(path.c_str(), "rb"));
    EXPECT_TRUE(f) << "cannot open " << path;
    return f;
}

// In-memory FILE* holding `bytes` (tmpfile works on macOS and Linux).
File file_with(const std::vector<std::uint8_t>& bytes) {
    File f(std::tmpfile());
    std::fwrite(bytes.data(), 1, bytes.size(), f.get());
    std::rewind(f.get());
    return f;
}

TEST(ItchFraming, BigEndianHelpers) {
    const std::uint8_t b[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    EXPECT_EQ(be16(b), 0x0102u);
    EXPECT_EQ(be32(b), 0x01020304u);
    EXPECT_EQ(be48(b), 0x010203040506ull);
    EXPECT_EQ(be64(b), 0x0102030405060708ull);
}

TEST(ItchFraming, ReadsFixtureMessageByMessage) {
    File f = open_fixture("basic_session.itch");
    ASSERT_TRUE(f);
    FrameReader r(f.get(), 4096); // small buffer: messages straddle refills
    std::span<const std::uint8_t> msg;
    std::map<char, int> counts;
    std::vector<Header> headers;
    FrameReader::Status st;
    while ((st = r.next(msg)) == FrameReader::Status::Ok) {
        ASSERT_GE(msg.size(), kHeaderLen);
        const Header h = read_header(msg);
        EXPECT_EQ(msg.size(), message_length(h.type)) << "type " << h.type;
        ++counts[h.type];
        headers.push_back(h);
    }
    EXPECT_EQ(st, FrameReader::Status::End);
    EXPECT_EQ(r.messages_read(), 30u);
    EXPECT_EQ(r.bytes_read(), 915u); // whole file consumed
    EXPECT_EQ(counts, (std::map<char, int>{{'A', 5},
                                           {'B', 1},
                                           {'C', 1},
                                           {'D', 1},
                                           {'E', 4},
                                           {'F', 1},
                                           {'H', 3},
                                           {'I', 1},
                                           {'P', 1},
                                           {'Q', 1},
                                           {'R', 2},
                                           {'S', 6},
                                           {'U', 1},
                                           {'X', 1},
                                           {'Y', 1}}));

    // First message: start-of-messages system event at 03:05:00, locate 0.
    EXPECT_EQ(headers.front().type, 'S');
    EXPECT_EQ(headers.front().locate, 0u);
    EXPECT_EQ(headers.front().timestamp_ns,
              3ull * 3600 * 1'000'000'000 + 5ull * 60 * 1'000'000'000);
    // Timestamps never go backwards in this fixture.
    for (std::size_t i = 1; i < headers.size(); ++i) {
        EXPECT_GE(headers[i].timestamp_ns, headers[i - 1].timestamp_ns);
    }
}

TEST(ItchFraming, StockFieldStripsPadding) {
    File f = open_fixture("basic_session.itch");
    ASSERT_TRUE(f);
    FrameReader r(f.get());
    std::span<const std::uint8_t> msg;
    std::vector<std::string> symbols;
    while (r.next(msg) == FrameReader::Status::Ok) {
        if (read_header(msg).type == 'R') {
            symbols.emplace_back(stock_field(msg, 11));
        }
    }
    EXPECT_EQ(symbols, (std::vector<std::string>{"TEST", "OTHR"}));
}

TEST(ItchFraming, EmptyInputIsCleanEnd) {
    File f = file_with({});
    FrameReader r(f.get());
    std::span<const std::uint8_t> msg;
    EXPECT_EQ(r.next(msg), FrameReader::Status::End);
}

TEST(ItchFraming, TruncatedLengthPrefix) {
    File f = file_with({0x00});
    FrameReader r(f.get());
    std::span<const std::uint8_t> msg;
    EXPECT_EQ(r.next(msg), FrameReader::Status::Truncated);
}

TEST(ItchFraming, TruncatedMessageBody) {
    // Length says 12 bytes, only 5 follow.
    File f = file_with({0x00, 0x0C, 'S', 0, 0, 0, 0});
    FrameReader r(f.get());
    std::span<const std::uint8_t> msg;
    EXPECT_EQ(r.next(msg), FrameReader::Status::Truncated);
}

TEST(ItchFraming, MessageLargerThanInitialBufferRefillsCorrectly) {
    // Many 12-byte messages through the minimum 4 KiB buffer: 4096 is not a
    // multiple of 14, so frames straddle every refill boundary.
    std::vector<std::uint8_t> bytes;
    for (int i = 0; i < 2000; ++i) {
        const std::uint8_t m[14] = {0x00,
                                    0x0C,
                                    'S',
                                    0,
                                    0,
                                    0,
                                    0,
                                    0,
                                    0,
                                    0,
                                    0,
                                    static_cast<std::uint8_t>(i >> 8),
                                    static_cast<std::uint8_t>(i & 0xFF),
                                    'O'};
        bytes.insert(bytes.end(), m, m + 14);
    }
    File f = file_with(bytes);
    FrameReader r(f.get(), 4096);
    std::span<const std::uint8_t> msg;
    int n = 0;
    while (r.next(msg) == FrameReader::Status::Ok) {
        ASSERT_EQ(msg.size(), 12u);
        EXPECT_EQ(read_header(msg).timestamp_ns, static_cast<std::uint64_t>(n)) << n;
        ++n;
    }
    EXPECT_EQ(n, 2000);
}

TEST(ItchFraming, MessageLengthTableMatchesSpec) {
    EXPECT_EQ(message_length('A'), 36u);
    EXPECT_EQ(message_length('F'), 40u);
    EXPECT_EQ(message_length('U'), 35u);
    EXPECT_EQ(message_length('P'), 44u);
    EXPECT_EQ(message_length('?'), 0u);
}

} // namespace
} // namespace lob::itch
