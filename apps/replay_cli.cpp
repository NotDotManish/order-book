// Replays one symbol of a Nasdaq ITCH 5.0 stream through the matching engine
// and prints statistics, validation results and the final book.
//
//   replay_cli <file.itch | -> [--symbol SYM] [--mode reconstruction|matching|both]
//              [--check fast|full|strict] [--until HH:MM:SS] [--depth N]
//
//   gunzip -c 01302019.NASDAQ_ITCH50.gz | replay_cli - --symbol AAPL
//   replay_cli data/raw/itch/AAPL.itch --mode matching --until 12:00:00
//
// Reports go to stdout (deterministic); elapsed time goes to stderr.
// Exit status: 0 no violations, 1 violations found, 2 usage or I/O error.

#include "lob/itch_framing.hpp"
#include "lob/replay.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace lob;

struct Options {
    std::string path;
    std::string symbol;
    bool reconstruction = true;
    bool matching = true;
    ValidationOptions validation{};
    std::optional<Timestamp> until;
    std::size_t depth = 5;
};

int usage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s <file.itch | -> [--symbol SYM] [--mode reconstruction|matching|both]\n"
                 "       [--check fast|full|strict] [--until HH:MM:SS] [--depth N]\n",
                 argv0);
    return 2;
}

std::optional<Timestamp> parse_hms(std::string_view s) {
    int h = 0, m = 0, sec = 0;
    if (std::sscanf(std::string(s).c_str(), "%d:%d:%d", &h, &m, &sec) != 3 || h < 0 || h > 23 ||
        m < 0 || m > 59 || sec < 0 || sec > 59) {
        return std::nullopt;
    }
    return ((static_cast<Timestamp>(h) * 60 + m) * 60 + sec) * 1'000'000'000;
}

std::optional<Options> parse_args(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        const auto value = [&]() -> std::optional<std::string_view> {
            if (i + 1 >= argc) {
                return std::nullopt;
            }
            return std::string_view(argv[++i]);
        };
        if (a == "--symbol") {
            const auto v = value();
            if (!v) return std::nullopt;
            o.symbol = std::string(*v);
        } else if (a == "--mode") {
            const auto v = value();
            if (!v) return std::nullopt;
            o.reconstruction = *v == "reconstruction" || *v == "both";
            o.matching = *v == "matching" || *v == "both";
            if (!o.reconstruction && !o.matching) return std::nullopt;
        } else if (a == "--check") {
            const auto v = value();
            if (!v) return std::nullopt;
            if (*v == "fast") {
                o.validation = {.conservation = false, .book_check_every = 10'000};
            } else if (*v == "full") {
                o.validation = {.conservation = true, .book_check_every = 10'000};
            } else if (*v == "strict") {
                o.validation = {.conservation = true, .book_check_every = 1};
            } else {
                return std::nullopt;
            }
        } else if (a == "--until") {
            const auto v = value();
            if (!v) return std::nullopt;
            o.until = parse_hms(*v);
            if (!o.until) return std::nullopt;
        } else if (a == "--depth") {
            const auto v = value();
            if (!v) return std::nullopt;
            o.depth = static_cast<std::size_t>(std::strtoul(std::string(*v).c_str(), nullptr, 10));
        } else if (o.path.empty() && (a == "-" || a.substr(0, 2) != "--")) {
            o.path = std::string(a);
        } else {
            return std::nullopt;
        }
    }
    if (o.path.empty()) {
        return std::nullopt;
    }
    return o;
}

// Prices are ITCH Price(4) ticks: print as dollars with 4 decimals.
std::string dollars(Price p) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld.%04lld", static_cast<long long>(p / 10'000),
                  static_cast<long long>(p % 10'000));
    return buf;
}

void print_book(const OrderBook& book, std::size_t n) {
    const auto bids = book.depth(Side::Buy, n);
    const auto asks = book.depth(Side::Sell, n);
    std::printf("Book (top %zu levels, price x shares)\n  %-26s %s\n", n, "BID", "ASK");
    if (bids.empty() && asks.empty()) {
        std::printf("  (empty)\n");
    }
    for (std::size_t i = 0; i < bids.size() || i < asks.size(); ++i) {
        std::string b, a;
        if (i < bids.size()) {
            b = dollars(bids[i].price) + " x " + std::to_string(bids[i].qty);
        }
        if (i < asks.size()) {
            a = dollars(asks[i].price) + " x " + std::to_string(asks[i].qty);
        }
        if (a.empty()) {
            std::printf("  %s\n", b.c_str());
        } else {
            std::printf("  %-26s %s\n", b.c_str(), a.c_str());
        }
    }
}

bool same_book(const OrderBook& x, const OrderBook& y) {
    for (const Side s : {Side::Buy, Side::Sell}) {
        const auto& lx = x.levels(s);
        const auto& ly = y.levels(s);
        if (lx.size() != ly.size()) {
            return false;
        }
        for (auto ix = lx.begin(), iy = ly.begin(); ix != lx.end(); ++ix, ++iy) {
            if (ix->first != iy->first || ix->second.order_count() != iy->second.order_count()) {
                return false;
            }
            for (auto ox = ix->second.begin(), oy = iy->second.begin(); ox != ix->second.end(); ++ox, ++oy) {
                if (ox->id != oy->id || ox->qty != oy->qty) {
                    return false;
                }
            }
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const std::optional<Options> opt = parse_args(argc, argv);
    if (!opt) {
        return usage(argv[0]);
    }
    const Options& o = *opt;

    std::FILE* in = stdin;
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(nullptr, &std::fclose);
    if (o.path != "-") {
        file.reset(std::fopen(o.path.c_str(), "rb"));
        if (!file) {
            std::fprintf(stderr, "error: cannot open %s\n", o.path.c_str());
            return 2;
        }
        in = file.get();
    }

    EventSink null_rec, null_mat;
    std::vector<std::unique_ptr<Replayer>> replayers;
    if (o.reconstruction) {
        replayers.push_back(std::make_unique<Replayer>(ReplayMode::Reconstruction, null_rec, o.symbol, o.validation));
    }
    if (o.matching) {
        replayers.push_back(std::make_unique<Replayer>(ReplayMode::Matching, null_mat, o.symbol, o.validation));
    }
    const bool both = replayers.size() == 2;
    std::uint64_t comparisons = 0, divergences = 0;
    const auto compare = [&] {
        if (both) {
            ++comparisons;
            divergences += same_book(replayers[0]->book(), replayers[1]->book()) ? 0 : 1;
        }
    };

    itch::FrameReader reader(in, std::size_t{4} << 20);
    std::span<const std::uint8_t> msg;
    itch::FrameReader::Status st;
    const auto t0 = std::chrono::steady_clock::now();
    while ((st = reader.next(msg)) == itch::FrameReader::Status::Ok) {
        const itch::Event e = itch::decode(msg);
        if (o.until && e.kind != itch::EventKind::Malformed && e.ts > *o.until) {
            break;
        }
        for (auto& r : replayers) {
            r->apply(e);
        }
        if (both && replayers[0]->stats().messages % 10'000 == 0) {
            compare();
        }
    }
    for (auto& r : replayers) {
        r->finish();
    }
    compare();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    if (st == itch::FrameReader::Status::Truncated) {
        std::printf("warning: input ended in the middle of a message\n");
    }
    std::uint64_t violations = 0;
    for (std::size_t i = 0; i < replayers.size(); ++i) {
        if (i != 0) {
            std::printf("\n");
        }
        print_report(stdout, *replayers[i]);
        print_book(replayers[i]->book(), o.depth);
        violations += replayers[i]->stats().violations();
    }
    if (both) {
        std::printf("\nReconstruction vs matching books: compared %llu time(s), %s\n",
                    static_cast<unsigned long long>(comparisons),
                    divergences == 0 ? "identical every time"
                                     : (std::to_string(divergences) + " differed").c_str());
        violations += divergences;
    }
    std::fprintf(stderr, "replayed %llu messages in %.2f s\n",
                 static_cast<unsigned long long>(replayers.front()->stats().messages), secs);
    return violations == 0 && st != itch::FrameReader::Status::Truncated ? 0 : 1;
}
