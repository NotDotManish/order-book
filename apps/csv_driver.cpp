// Reads orders from a CSV file (or stdin with "-"), runs them through the
// matching engine, and prints trades, cancels, rejects and top-of-book changes.
//
// Usage: csv_driver <orders.csv | ->
// Exit status: 0 on success, 1 if any line failed to parse, 2 on usage/IO error.

#include "lob/csv_parser.hpp"
#include "lob/event_sink.hpp"
#include "lob/matching_engine.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using namespace lob;

void print_level(const BookLevel& l) {
    if (l.empty()) {
        std::printf("-");
    } else {
        std::printf("%lld x %lld", static_cast<long long>(l.price), static_cast<long long>(l.qty));
    }
}

// The logging EventSink: one line per event, prefixed with the message number.
class PrintingSink final : public EventSink {
public:
    std::uint64_t msg_no = 0;
    std::uint64_t trades = 0;
    std::int64_t volume = 0;
    std::uint64_t cancels = 0;
    std::uint64_t rejects = 0;

    void on_trade(const Trade& t) override {
        ++trades;
        volume += t.qty;
        std::printf("#%llu TRADE  aggressor=%llu %s resting=%llu price=%lld qty=%lld\n",
                    ull(msg_no), ull(t.aggressor_id), sv(to_string(t.aggressor_side)),
                    ull(t.resting_id), ll(t.price), ll(t.qty));
    }
    void on_cancelled(OrderId id, Qty remaining, CancelReason why) override {
        ++cancels;
        std::printf("#%llu CANCEL id=%llu remaining=%lld reason=%s\n", ull(msg_no), ull(id),
                    ll(remaining), sv(to_string(why)));
    }
    void on_reduced(OrderId id, Qty by, Qty remaining) override {
        std::printf("#%llu REDUCE id=%llu by=%lld remaining=%lld\n", ull(msg_no), ull(id), ll(by),
                    ll(remaining));
    }
    void on_rejected(const OrderMsg& m, RejectReason why) override {
        ++rejects;
        std::printf("#%llu REJECT %s id=%llu reason=%s\n", ull(msg_no), sv(to_string(m.type)),
                    ull(m.id), sv(to_string(why)));
    }
    void on_top_of_book(const TopOfBook& top) override {
        std::printf("#%llu BOOK   bid ", ull(msg_no));
        print_level(top.bid);
        std::printf(" | ask ");
        print_level(top.ask);
        std::printf("\n");
    }

private:
    static unsigned long long ull(std::uint64_t v) { return v; }
    static long long ll(std::int64_t v) { return v; }
    // to_string() returns literals, which are null-terminated.
    static const char* sv(std::string_view s) { return s.data(); }
};

void print_depth(const OrderBook& book, std::size_t n) {
    const auto bids = book.depth(Side::Buy, n);
    const auto asks = book.depth(Side::Sell, n);
    std::printf("Final book (top %zu levels)\n  %-22s %s\n", n, "BID", "ASK");
    for (std::size_t i = 0; i < n && (i < bids.size() || i < asks.size()); ++i) {
        char b[32] = "", a[32] = "";
        if (i < bids.size()) {
            std::snprintf(b, sizeof b, "%lld x %lld", static_cast<long long>(bids[i].price),
                          static_cast<long long>(bids[i].qty));
        }
        if (i < asks.size()) {
            std::snprintf(a, sizeof a, "%lld x %lld", static_cast<long long>(asks[i].price),
                          static_cast<long long>(asks[i].qty));
        }
        if (a[0] != '\0') {
            std::printf("  %-22s %s\n", b, a);
        } else {
            std::printf("  %s\n", b); // no trailing padding when the ask column is empty
        }
    }
    if (bids.empty() && asks.empty()) {
        std::printf("  (empty)\n");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <orders.csv | ->\n", argv[0]);
        return 2;
    }
    const std::string_view path = argv[1];
    std::ifstream file;
    if (path != "-") {
        file.open(argv[1]);
        if (!file) {
            std::fprintf(stderr, "error: cannot open %s\n", argv[1]);
            return 2;
        }
    }
    std::istream& in = path == "-" ? std::cin : file;

    PrintingSink sink;
    MatchingEngine engine(sink);
    std::uint64_t parse_errors = 0;

    std::string line;
    for (std::uint64_t line_no = 1; std::getline(in, line); ++line_no) {
        const CsvLine parsed = parse_csv_order(line);
        if (parsed.kind == CsvLineKind::Skip) {
            continue;
        }
        if (parsed.kind == CsvLineKind::Error) {
            ++parse_errors;
            std::fprintf(stderr, "line %llu: %.*s: %s\n", static_cast<unsigned long long>(line_no),
                         static_cast<int>(parsed.error.size()), parsed.error.data(), line.c_str());
            continue;
        }
        ++sink.msg_no;
        engine.process(parsed.msg);
    }

    std::printf("\nSummary: messages=%llu trades=%llu volume=%lld cancels=%llu rejects=%llu "
                "parse_errors=%llu resting=%zu\n",
                static_cast<unsigned long long>(sink.msg_no),
                static_cast<unsigned long long>(sink.trades), static_cast<long long>(sink.volume),
                static_cast<unsigned long long>(sink.cancels),
                static_cast<unsigned long long>(sink.rejects),
                static_cast<unsigned long long>(parse_errors), engine.book().order_count());
    print_depth(engine.book(), 5);
    return parse_errors == 0 ? 0 : 1;
}
