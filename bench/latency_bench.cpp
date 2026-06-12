// M4.2: per-message latency of MatchingEngine::process, as percentiles.
//
//   latency_bench [--passes N] [--smoke]
//
// Every message is timed on its own: t0 = now(); process(m); t1 = now().
// Each workload gets one untimed warm-up pass, then N timed passes (default
// 5), each on a fresh engine. Durations go into a log-linear histogram
// (lob/latency_histogram.hpp); the report shows p50 .. p99.99 and max, overall
// and per message type.
//
// Workloads: the Nasdaq ITCH sample day for AAPL in both replay modes (needs
// data/raw/itch/AAPL.itch or LOB_ITCH_FILE; skipped otherwise) and the
// differential test's seeded random stream. --smoke runs a tiny random stream
// only (for ctest).
//
// Clock: std::chrono::steady_clock. Its resolution and read cost are measured
// and printed first; on Apple Silicon it ticks at 24 MHz (41.7 ns), which
// bounds what the low percentiles can resolve.
//
// Release builds only: timings of unoptimised code are meaningless.

#include "lob/latency_histogram.hpp"
#include "lob/matching_engine.hpp"

#include "itch_day.hpp"
#include "random_order_gen.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifdef __APPLE__
#include <pthread.h>
#include <sys/qos.h>
#endif

namespace {

using namespace lob;

using Clock = std::chrono::steady_clock;

inline std::uint64_t now_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

constexpr std::size_t kMsgTypes = 4;

struct Result {
    LatencyHistogram all;
    std::array<LatencyHistogram, kMsgTypes> by_type;
    std::uint64_t elapsed_ns = 0; // wall time of the timed passes (timer overhead included)
};

// One pass over `msgs` on a fresh engine. Records into `r` if non-null.
void pass(const std::vector<OrderMsg>& msgs, Result* r) {
    EventSink null;
    auto engine = std::make_unique<MatchingEngine>(null);
    const std::uint64_t start = now_ns();
    for (const OrderMsg& m : msgs) {
        const std::uint64_t t0 = now_ns();
        engine->process(m);
        const std::uint64_t t1 = now_ns();
        if (r != nullptr) {
            const std::uint64_t d = t1 - t0;
            r->all.record(d);
            r->by_type[static_cast<std::size_t>(m.type)].record(d);
        }
    }
    if (r != nullptr) {
        r->elapsed_ns += now_ns() - start;
    }
}

std::unique_ptr<Result> measure(const std::vector<OrderMsg>& msgs, int passes) {
    auto r = std::make_unique<Result>();
    pass(msgs, nullptr); // warm-up: allocator, page tables, caches, branch predictors
    for (int i = 0; i < passes; ++i) {
        pass(msgs, r.get());
    }
    return r;
}

void print_header() {
    std::printf("  %-22s %12s %7s %7s %7s %7s %7s %8s %8s %9s\n", "", "messages", "mean", "p50", "p90", "p99",
                "p99.9", "p99.99", "max", "timed/msg");
}

void print_row(std::string_view name, const LatencyHistogram& h, double timed_ns_per_msg) {
    std::printf("  %-22.*s %12llu %7.1f %7llu %7llu %7llu %7llu %8llu %8llu", static_cast<int>(name.size()),
                name.data(), static_cast<unsigned long long>(h.count()), h.mean(),
                static_cast<unsigned long long>(h.percentile(50)), static_cast<unsigned long long>(h.percentile(90)),
                static_cast<unsigned long long>(h.percentile(99)), static_cast<unsigned long long>(h.percentile(99.9)),
                static_cast<unsigned long long>(h.percentile(99.99)), static_cast<unsigned long long>(h.max()));
    if (timed_ns_per_msg > 0) {
        std::printf(" %9.1f", timed_ns_per_msg);
    }
    std::printf("\n");
}

void report(std::string_view name, const Result& r) {
    std::printf("%.*s\n", static_cast<int>(name.size()), name.data());
    print_row("all", r.all, static_cast<double>(r.elapsed_ns) / static_cast<double>(r.all.count()));
    for (std::size_t t = 0; t < kMsgTypes; ++t) {
        if (r.by_type[t].count() != 0) {
            print_row(to_string(static_cast<MsgType>(t)), r.by_type[t], 0);
        }
    }
}

// Resolution: the smallest non-zero difference between two reads. Read cost:
// average time per read over many back-to-back reads. Floor: the distribution
// of an empty timed region, i.e. what a zero-cost process() would report.
void report_clock() {
    constexpr int kN = 2'000'000;
    std::uint64_t resolution = ~std::uint64_t{0};
    LatencyHistogram floor;
    for (int i = 0; i < kN; ++i) {
        const std::uint64_t t0 = now_ns();
        const std::uint64_t t1 = now_ns();
        floor.record(t1 - t0);
        if (t1 > t0) {
            resolution = std::min(resolution, t1 - t0);
        }
    }
    const std::uint64_t a = now_ns();
    std::uint64_t sink = 0;
    for (int i = 0; i < kN; ++i) {
        sink += now_ns();
    }
    const double read_ns = static_cast<double>(now_ns() - a) / kN;
    std::printf("Clock: steady_clock, resolution %llu ns, read cost %.1f ns (checksum %llu)\n",
                static_cast<unsigned long long>(resolution), read_ns, static_cast<unsigned long long>(sink & 1));
    std::printf("Empty timed region (measurement floor): p50 %llu ns, p99 %llu ns, p99.9 %llu ns\n\n",
                static_cast<unsigned long long>(floor.percentile(50)),
                static_cast<unsigned long long>(floor.percentile(99)),
                static_cast<unsigned long long>(floor.percentile(99.9)));
}

std::vector<OrderMsg> random_mix(std::size_t n) {
    RandomOrderGen gen(Profile{.name = "default"}, 42);
    std::vector<OrderMsg> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(gen.next());
    }
    return out;
}

} // namespace

#ifdef NDEBUG
constexpr bool kOptimisedBuild = true;
#else
constexpr bool kOptimisedBuild = false;
#endif

int main(int argc, char** argv) {
    if (!kOptimisedBuild) {
        std::fprintf(stderr, "latency_bench: build with the release preset (NDEBUG not set; timings would be meaningless)\n");
        return 2;
    }
    int passes = 5;
    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--passes" && i + 1 < argc) {
            passes = std::max(1, std::atoi(argv[++i]));
        } else if (a == "--smoke") {
            smoke = true;
        } else {
            std::fprintf(stderr, "usage: %s [--passes N] [--smoke]\n", argv[0]);
            return 2;
        }
    }
#ifdef __APPLE__
    // Ask for a performance core (macOS has no hard affinity API).
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif

    if (smoke) {
        const auto r = measure(random_mix(10'000), 1);
        print_header();
        report("Random mix (smoke)", *r);
        return r->all.count() == 10'000 ? 0 : 1;
    }

    report_clock();
    std::printf("Latency per message in ns: %d timed passes after 1 warm-up pass, fresh engine per pass.\n"
                "Percentiles are histogram bucket upper bounds; timed/msg is wall time per message\n"
                "including the two clock reads.\n\n",
                passes);
    print_header();

    if (const bench::ItchDay* day = bench::itch_day()) {
        for (const ReplayMode mode : {ReplayMode::Reconstruction, ReplayMode::Matching}) {
            const auto r = measure(day->stream(mode), passes);
            report("AAPL day, " + std::string(to_string(mode)) + " stream", *r);
        }
    } else {
        std::printf("(AAPL replay skipped: no ITCH file at %s)\n", bench::itch_path().c_str());
    }
    const auto r = measure(random_mix(1'000'000), passes);
    report("Random mix (differential-test stream)", *r);
    return 0;
}
