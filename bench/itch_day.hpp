#pragma once

// Loads the Nasdaq ITCH sample day for one symbol (an itch_extract output) into
// memory for the benchmarks, and records the exact OrderMsg stream a replay
// sends the engine in each mode.
//
// Path: $LOB_ITCH_FILE, else data/raw/itch/AAPL.itch (not committed; see
// data/README.md).

#include "lob/replay.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace lob::bench {

struct ItchDay {
    std::string path;
    std::vector<std::uint8_t> bytes;
    std::vector<std::span<const std::uint8_t>> frames; // messages without length prefix
    std::vector<OrderMsg> reconstruction;              // engine input, per replay mode
    std::vector<OrderMsg> matching;

    [[nodiscard]] const std::vector<OrderMsg>& stream(ReplayMode m) const {
        return m == ReplayMode::Matching ? matching : reconstruction;
    }
};

inline std::string itch_path() {
    const char* env = std::getenv("LOB_ITCH_FILE");
    return env != nullptr ? env : LOB_DEFAULT_ITCH_FILE;
}

// Loaded once per process; nullptr if the file is missing. Throws if the
// replay reports violations (the streams would not be the real engine input).
inline const ItchDay* itch_day() {
    static const std::unique_ptr<ItchDay> day = []() -> std::unique_ptr<ItchDay> {
        auto d = std::make_unique<ItchDay>();
        d->path = itch_path();
        std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(d->path.c_str(), "rb"),
                                                          &std::fclose);
        if (!f) {
            return nullptr;
        }
        std::vector<std::uint8_t> buf(1 << 16);
        while (const std::size_t n = std::fread(buf.data(), 1, buf.size(), f.get())) {
            d->bytes.insert(d->bytes.end(), buf.begin(),
                            buf.begin() + static_cast<std::ptrdiff_t>(n));
        }
        for (std::size_t at = 0; at + 2 <= d->bytes.size();) {
            const std::size_t len = (std::size_t{d->bytes[at]} << 8) | d->bytes[at + 1];
            if (at + 2 + len > d->bytes.size()) {
                break;
            }
            d->frames.emplace_back(d->bytes.data() + at + 2, len);
            at += 2 + len;
        }
        for (const ReplayMode mode : {ReplayMode::Reconstruction, ReplayMode::Matching}) {
            EventSink null;
            Replayer r(mode, null, {}, {.conservation = false, .book_check_every = 0});
            r.record_to(mode == ReplayMode::Matching ? &d->matching : &d->reconstruction);
            for (const auto& m : d->frames) {
                r.on_message(m);
            }
            if (r.stats().violations() != 0) {
                throw std::runtime_error("replay of " + d->path + " has violations");
            }
        }
        return d;
    }();
    return day.get();
}

} // namespace lob::bench
