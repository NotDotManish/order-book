// M4.1: single-threaded throughput of MatchingEngine::process.
//
// Every benchmark replays a pre-built std::vector<OrderMsg> into a fresh
// engine. Building the messages, pre-filling the book and destroying the engine
// happen with the timer paused, so the timed region is only the process() loop.
// Batches are 1e5+ messages, so the pause/resume overhead is negligible.
// Events go to a no-op EventSink (the virtual calls are still paid).
//
//   Synthetic/*  seeded, generated workloads (always available)
//   Replay/*     Nasdaq ITCH sample day, AAPL (needs data/raw/itch/AAPL.itch,
//                or LOB_ITCH_FILE=path; skipped otherwise)
//
// Run (Release build):
//   ./build/release/bench/engine_bench --benchmark_repetitions=5 \
//       --benchmark_report_aggregates_only=true \
//       --benchmark_out=results/raw/engine_bench.json --benchmark_out_format=json

#include "lob/itch_framing.hpp"
#include "lob/matching_engine.hpp"
#include "lob/replay.hpp"

#include "random_order_gen.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace lob;

struct Workload {
    std::vector<OrderMsg> setup; // applied before timing (pre-filled book)
    std::vector<OrderMsg> timed; // the measured messages
};

// Counts events, to check a workload does what it claims (outside timing).
struct CountingSink final : EventSink {
    std::uint64_t trades = 0, rejects = 0;
    void on_trade(const Trade&) override { ++trades; }
    void on_rejected(const OrderMsg&, RejectReason) override { ++rejects; }
};

struct Expect {
    std::optional<std::uint64_t> trades;
    std::optional<std::size_t> final_orders;
    bool no_rejects = true;
};

void check(benchmark::State& st, const Workload& w, const Expect& e) {
    CountingSink sink;
    MatchingEngine engine(sink);
    for (const OrderMsg& m : w.setup) {
        engine.process(m);
    }
    const std::uint64_t setup_trades = sink.trades;
    for (const OrderMsg& m : w.timed) {
        engine.process(m);
    }
    const std::uint64_t trades = sink.trades - setup_trades;
    std::string err;
    if (e.no_rejects && sink.rejects != 0) {
        err = std::to_string(sink.rejects) + " rejects";
    } else if (e.trades && trades != *e.trades) {
        err = "expected " + std::to_string(*e.trades) + " trades, got " + std::to_string(trades);
    } else if (e.final_orders && engine.book().order_count() != *e.final_orders) {
        err = "expected " + std::to_string(*e.final_orders) + " resting orders, got " +
              std::to_string(engine.book().order_count());
    }
    if (!err.empty()) {
        st.SkipWithError("workload check failed: " + err);
    }
    st.counters["trades/msg"] = static_cast<double>(trades) / static_cast<double>(w.timed.size());
}

void run(benchmark::State& st, const Workload& w) {
    EventSink null;
    for (auto _ : st) {
        st.PauseTiming();
        auto engine = std::make_unique<MatchingEngine>(null);
        for (const OrderMsg& m : w.setup) {
            engine->process(m);
        }
        st.ResumeTiming();
        for (const OrderMsg& m : w.timed) {
            engine->process(m);
        }
        st.PauseTiming();
        benchmark::DoNotOptimize(engine->book().order_count());
        engine.reset();
        st.ResumeTiming();
    }
    const auto n = static_cast<std::int64_t>(w.timed.size());
    st.SetItemsProcessed(st.iterations() * n);
    st.counters["ns/msg"] = benchmark::Counter(static_cast<double>(st.iterations() * n),
                                               benchmark::Counter::kIsRate | benchmark::Counter::kInvert);
}

// Uniform in [0, n) from raw mt19937_64 output (portable, unlike the std distributions).
std::uint64_t pick(std::mt19937_64& rng, std::uint64_t n) { return rng() % n; }

constexpr Price kMid = 1'000'000;
constexpr std::size_t kBatch = 100'000;

// `n` non-crossing limit orders, alternating sides, each at a random one of
// `levels` prices per side. Bids below kMid, asks above.
std::vector<OrderMsg> resting_adds(std::size_t n, std::uint64_t levels, std::uint64_t seed,
                                   OrderId first_id = 1) {
    std::mt19937_64 rng(seed);
    std::vector<OrderMsg> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Side side = i % 2 == 0 ? Side::Buy : Side::Sell;
        const auto offset = static_cast<Price>(1 + pick(rng, levels));
        const Price price = side == Side::Buy ? kMid - offset : kMid + offset;
        out.push_back(OrderMsg::limit(first_id + i, side, price, 10, static_cast<Timestamp>(i)));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Synthetic
// ---------------------------------------------------------------------------

// Adds into a book that grows to 100k orders over `levels` price levels per
// side. std::map insert/find is O(log levels).
void BM_Synthetic_DeepBookAdds(benchmark::State& st) {
    const auto levels = static_cast<std::uint64_t>(st.range(0));
    const Workload w{{}, resting_adds(kBatch, levels, 1)};
    check(st, w, {.trades = 0, .final_orders = kBatch});
    run(st, w);
}
BENCHMARK(BM_Synthetic_DeepBookAdds)->ArgName("levels")->Arg(1)->Arg(100)->Arg(10'000)->Unit(benchmark::kMillisecond);

// Cancel all 100k resting orders (1000 levels per side) in random order: O(1)
// through the ID index, plus erasing each level as it empties.
void BM_Synthetic_Cancels(benchmark::State& st) {
    Workload w{resting_adds(kBatch, 1'000, 2), {}};
    std::vector<OrderId> ids;
    for (const OrderMsg& m : w.setup) {
        ids.push_back(m.id);
    }
    std::mt19937_64 rng(3);
    for (std::size_t i = ids.size(); i > 1; --i) { // Fisher-Yates
        std::swap(ids[i - 1], ids[pick(rng, i)]);
    }
    for (std::size_t i = 0; i < ids.size(); ++i) {
        w.timed.push_back(OrderMsg::cancel(ids[i], static_cast<Timestamp>(i)));
    }
    check(st, w, {.trades = 0, .final_orders = 0});
    run(st, w);
}
BENCHMARK(BM_Synthetic_Cancels)->Unit(benchmark::kMillisecond);

// 100k asks, one per level; market buys that each clear `sweep` levels, until
// the book is empty. Items are market orders; see trades/s for per-fill cost.
void BM_Synthetic_Sweeps(benchmark::State& st) {
    const auto sweep = static_cast<std::size_t>(st.range(0));
    Workload w;
    for (std::size_t i = 0; i < kBatch; ++i) {
        w.setup.push_back(OrderMsg::limit(i + 1, Side::Sell, kMid + 1 + static_cast<Price>(i), 10));
    }
    for (std::size_t i = 0; i < kBatch / sweep; ++i) {
        w.timed.push_back(OrderMsg::market(kBatch + 1 + i, Side::Buy, static_cast<Qty>(10 * sweep)));
    }
    check(st, w, {.trades = kBatch, .final_orders = 0});
    run(st, w);
    st.counters["trades/s"] = benchmark::Counter(static_cast<double>(st.iterations()) * kBatch,
                                                 benchmark::Counter::kIsRate);
}
BENCHMARK(BM_Synthetic_Sweeps)->ArgName("levels_per_order")->Arg(1)->Arg(10)->Arg(100)->Unit(benchmark::kMillisecond);

// The differential test's seeded random stream: shallow book (<= 200 live
// orders), frequent crosses, 5% market, ~2% invalid (rejected) messages.
void BM_Synthetic_RandomMix(benchmark::State& st) {
    RandomOrderGen gen(Profile{.name = "default"}, 42);
    Workload w;
    for (std::size_t i = 0; i < 1'000'000; ++i) {
        w.timed.push_back(gen.next());
    }
    check(st, w, {.no_rejects = false});
    run(st, w);
}
BENCHMARK(BM_Synthetic_RandomMix)->Unit(benchmark::kMillisecond);

// ---------------------------------------------------------------------------
// Replay: Nasdaq ITCH sample day, AAPL
// ---------------------------------------------------------------------------

std::string itch_path() {
    const char* env = std::getenv("LOB_ITCH_FILE");
    return env != nullptr ? env : LOB_DEFAULT_ITCH_FILE;
}

struct DayData {
    std::vector<std::uint8_t> bytes;
    std::vector<std::span<const std::uint8_t>> frames; // messages without length prefix
    std::vector<OrderMsg> reconstruction;              // exact engine input, per mode
    std::vector<OrderMsg> matching;
};

// Loaded once; nullptr if the file is missing.
const DayData* day() {
    static const std::unique_ptr<DayData> data = []() -> std::unique_ptr<DayData> {
        std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(itch_path().c_str(), "rb"), &std::fclose);
        if (!f) {
            return nullptr;
        }
        auto d = std::make_unique<DayData>();
        std::uint8_t buf[1 << 16];
        while (const std::size_t n = std::fread(buf, 1, sizeof buf, f.get())) {
            d->bytes.insert(d->bytes.end(), buf, buf + n);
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
                throw std::runtime_error("replay of " + itch_path() + " has violations");
            }
        }
        return d;
    }();
    return data.get();
}

bool skip_without_data(benchmark::State& st) {
    if (day() == nullptr) {
        st.SkipWithMessage("no ITCH file at " + itch_path() + " (run data/fetch_itch_sample.sh AAPL)");
        return true;
    }
    return false;
}

// The engine alone, on exactly the OrderMsg stream a replay sends it.
void BM_Replay_Engine(benchmark::State& st, ReplayMode mode) {
    if (skip_without_data(st)) {
        return;
    }
    const Workload w{{}, mode == ReplayMode::Matching ? day()->matching : day()->reconstruction};
    check(st, w, {.trades = mode == ReplayMode::Matching ? std::nullopt : std::optional<std::uint64_t>(0),
                  .final_orders = 0});
    run(st, w);
}
BENCHMARK_CAPTURE(BM_Replay_Engine, reconstruction, ReplayMode::Reconstruction)->Unit(benchmark::kMillisecond);
BENCHMARK_CAPTURE(BM_Replay_Engine, matching, ReplayMode::Matching)->Unit(benchmark::kMillisecond);

// The whole replay layer from in-memory ITCH bytes: decode, filter by symbol,
// map to OrderMsg, engine, O(1) crossed-book check. No periodic full checks.
// Items are ITCH messages (not engine messages).
void BM_Replay_Full(benchmark::State& st, ReplayMode mode) {
    if (skip_without_data(st)) {
        return;
    }
    const auto& frames = day()->frames;
    EventSink null;
    for (auto _ : st) {
        st.PauseTiming();
        auto r = std::make_unique<Replayer>(mode, null, std::string{},
                                            ValidationOptions{.conservation = false, .book_check_every = 0});
        st.ResumeTiming();
        for (const auto& m : frames) {
            r->on_message(m);
        }
        st.PauseTiming();
        std::uint64_t sent = r->stats().engine_messages;
        benchmark::DoNotOptimize(sent);
        r.reset();
        st.ResumeTiming();
    }
    const auto n = static_cast<std::int64_t>(frames.size());
    st.SetItemsProcessed(st.iterations() * n);
    st.counters["ns/msg"] = benchmark::Counter(static_cast<double>(st.iterations() * n),
                                               benchmark::Counter::kIsRate | benchmark::Counter::kInvert);
}
BENCHMARK_CAPTURE(BM_Replay_Full, reconstruction, ReplayMode::Reconstruction)->Unit(benchmark::kMillisecond);
BENCHMARK_CAPTURE(BM_Replay_Full, matching, ReplayMode::Matching)->Unit(benchmark::kMillisecond);

} // namespace

BENCHMARK_MAIN();
