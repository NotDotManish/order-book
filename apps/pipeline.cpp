// Two-thread pipeline: an intake thread reads and parses orders and pushes
// them through the lock-free SPSC queue; the main thread runs the matching
// engine on them.
//
//   pipeline <file | -> [--format itch|csv] [--symbol SYM] [--capacity N] [--depth N]
//
//   itch  (default; csv if the file name ends in .csv): one symbol of a Nasdaq
//         ITCH 5.0 stream, mapped as in replay_cli's reconstruction mode
//   csv   csv_driver's order format
//
// Stdout is deterministic (counts and the final book); queue waits and timing
// depend on thread scheduling and go to stderr.
// Exit status: 0 ok; 1 if any input line or feed event could not be applied
// (CSV parse errors; for ITCH, unresolved replaces or engine rejects); 2 usage
// or I/O error.

#include "lob/pipeline.hpp"

#include "book_print.hpp"
#include "lob/csv_parser.hpp"
#include "lob/itch_framing.hpp"
#include "lob/order_mapper.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace {

using namespace lob;

enum class Format { Itch, Csv };

struct Options {
    std::string path;
    std::optional<Format> format;
    std::string symbol;
    std::size_t capacity = 4096;
    std::size_t depth = 5;
};

int usage(const char* argv0) {
    std::fprintf(
        stderr,
        "usage: %s <file | -> [--format itch|csv] [--symbol SYM] [--capacity N] [--depth N]\n",
        argv0);
    return 2;
}

std::optional<Options> parse_args(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        const bool has_value = i + 1 < argc;
        if (a == "--format" && has_value) {
            const std::string_view v = argv[++i];
            if (v == "itch") {
                o.format = Format::Itch;
            } else if (v == "csv") {
                o.format = Format::Csv;
            } else {
                return std::nullopt;
            }
        } else if (a == "--symbol" && has_value) {
            o.symbol = argv[++i];
        } else if (a == "--capacity" && has_value) {
            o.capacity = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
            if (o.capacity == 0) {
                return std::nullopt;
            }
        } else if (a == "--depth" && has_value) {
            o.depth = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (o.path.empty() && (a == "-" || !a.starts_with("--"))) {
            o.path = std::string(a);
        } else {
            return std::nullopt;
        }
    }
    if (o.path.empty()) {
        return std::nullopt;
    }
    if (!o.format) {
        o.format = o.path.ends_with(".csv") ? Format::Csv : Format::Itch;
    }
    return o;
}

// Matching-thread sink: counts only.
struct CountingSink final : EventSink {
    std::uint64_t trades = 0, rejects = 0;
    Qty trade_shares = 0;
    void on_trade(const Trade& t) override {
        ++trades;
        trade_shares += t.qty;
    }
    void on_rejected(const OrderMsg&, RejectReason) override { ++rejects; }
};

} // namespace

int main(int argc, char** argv) {
    const std::optional<Options> opt = parse_args(argc, argv);
    if (!opt) {
        return usage(argv[0]);
    }
    const Options& o = *opt;
    const bool itch_input = *o.format == Format::Itch;

    std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(nullptr, &std::fclose);
    std::ifstream csv_file;
    if (o.path != "-") {
        if (itch_input) {
            file.reset(std::fopen(o.path.c_str(), "rb"));
        } else {
            csv_file.open(o.path);
        }
        if (itch_input ? !file : !csv_file) {
            std::fprintf(stderr, "error: cannot open %s\n", o.path.c_str());
            return 2;
        }
    }

    CountingSink sink;
    MatchingEngine engine(sink);

    // Intake-thread state. Read by main only after run_pipeline returns (the
    // thread join orders it).
    itch::OrderMapper mapper(o.symbol);
    std::uint64_t feed_messages = 0, csv_lines = 0, csv_errors = 0;
    bool truncated = false;

    const auto t0 = std::chrono::steady_clock::now();
    PipelineStats stats;
    if (itch_input) {
        stats = run_pipeline(engine, o.capacity, [&](auto&& emit) {
            itch::FrameReader reader(file ? file.get() : stdin, std::size_t{4} << 20);
            std::span<const std::uint8_t> msg;
            itch::FrameReader::Status st;
            while ((st = reader.next(msg)) == itch::FrameReader::Status::Ok) {
                ++feed_messages;
                const itch::BookOps ops = mapper.map(itch::decode(msg));
                for (const OrderMsg& m : ops.view()) {
                    emit(m);
                }
            }
            truncated = st == itch::FrameReader::Status::Truncated;
        });
    } else {
        stats = run_pipeline(engine, o.capacity, [&](auto&& emit) {
            std::istream& in = csv_file.is_open() ? static_cast<std::istream&>(csv_file) : std::cin;
            std::string line;
            while (std::getline(in, line)) {
                ++csv_lines;
                const CsvLine parsed = parse_csv_order(line);
                if (parsed.kind == CsvLineKind::Order) {
                    emit(parsed.msg);
                } else if (parsed.kind == CsvLineKind::Error) {
                    ++csv_errors;
                    std::fprintf(stderr, "line %llu: %.*s\n",
                                 static_cast<unsigned long long>(csv_lines),
                                 static_cast<int>(parsed.error.size()), parsed.error.data());
                }
            }
        });
    }
    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    using ull = unsigned long long;
    const OrderBook& book = engine.book();
    if (itch_input) {
        std::printf("Pipeline: itch, symbol %s, queue capacity %zu\n",
                    mapper.symbol().empty() ? "(not found)" : mapper.symbol().c_str(), o.capacity);
        std::printf("  intake      %llu feed messages, %llu for the symbol, %llu unresolved\n",
                    ull(feed_messages), ull(mapper.symbol_messages), ull(mapper.unresolved));
    } else {
        std::printf("Pipeline: csv, queue capacity %zu\n", o.capacity);
        std::printf("  intake      %llu lines, %llu parse errors\n", ull(csv_lines),
                    ull(csv_errors));
    }
    std::printf("  matching    %llu messages, %llu trades (%lld shares), %llu rejects\n",
                ull(stats.messages), ull(sink.trades), static_cast<long long>(sink.trade_shares),
                ull(sink.rejects));
    std::printf("  final book  orders %zu, bid levels %zu, ask levels %zu\n", book.order_count(),
                book.level_count(Side::Buy), book.level_count(Side::Sell));
    if (truncated) {
        std::printf("warning: input ended in the middle of a message\n");
    }
    apps::print_book(book, o.depth, itch_input ? &apps::dollars : &apps::ticks);

    std::fprintf(
        stderr,
        "%llu messages in %.3f s (%.1f M msg/s); queue full %llu time(s), empty %llu time(s)\n",
        ull(stats.messages), secs, static_cast<double>(stats.messages) / secs / 1e6,
        ull(stats.producer_waits), ull(stats.consumer_waits));

    const bool failed =
        itch_input ? (mapper.unresolved != 0 || sink.rejects != 0 || truncated) : csv_errors != 0;
    return failed ? 1 : 0;
}
