// M4.2: per-message latency of MatchingEngine::process, as percentiles.
//
//   latency_bench [--passes N] [--section engine|queue|all] [--smoke]
//
// Section "engine" (M4.2):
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
// Section "queue" (M4.6): push -> processed latency through the two-thread
// pipeline (run_spsc). Each message is stamped when the intake thread emits it;
// the matching thread records push -> pop (handoff plus time spent queued) and
// push -> processed. The producer is paced at a fixed rate (spinning to each
// deadline) to show the handoff cost and how queueing delay grows with load,
// then run unpaced (saturated), where latency is queue depth x service time.
//
// Release builds only: timings of unoptimised code are meaningless.

#include "itch_day.hpp"
#include "lob/latency_histogram.hpp"
#include "lob/matching_engine.hpp"
#include "lob/pipeline.hpp"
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
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
            .count());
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
    std::printf("  %-22s %12s %7s %7s %7s %7s %7s %8s %8s %9s\n", "", "messages", "mean", "p50",
                "p90", "p99", "p99.9", "p99.99", "max", "timed/msg");
}

void print_row(std::string_view name, const LatencyHistogram& h, double timed_ns_per_msg) {
    std::printf("  %-22.*s %12llu %7.1f %7llu %7llu %7llu %7llu %8llu %8llu",
                static_cast<int>(name.size()), name.data(),
                static_cast<unsigned long long>(h.count()), h.mean(),
                static_cast<unsigned long long>(h.percentile(50)),
                static_cast<unsigned long long>(h.percentile(90)),
                static_cast<unsigned long long>(h.percentile(99)),
                static_cast<unsigned long long>(h.percentile(99.9)),
                static_cast<unsigned long long>(h.percentile(99.99)),
                static_cast<unsigned long long>(h.max()));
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
                static_cast<unsigned long long>(resolution), read_ns,
                static_cast<unsigned long long>(sink & 1));
    std::printf(
        "Empty timed region (measurement floor): p50 %llu ns, p99 %llu ns, p99.9 %llu ns\n\n",
        static_cast<unsigned long long>(floor.percentile(50)),
        static_cast<unsigned long long>(floor.percentile(99)),
        static_cast<unsigned long long>(floor.percentile(99.9)));
}

// --- queue latency (M4.6) ---------------------------------------------------

struct Stamped {
    OrderMsg msg;
    std::uint64_t pushed_ns;
};

struct QueueResult {
    LatencyHistogram to_pop;  // push -> popped by the matching thread
    LatencyHistogram to_done; // push -> process() returned
    double achieved_rate = 0; // messages per microsecond
    PipelineStats stats;
};

// rate_per_us == 0: unpaced (the producer pushes as fast as the queue allows).
std::unique_ptr<QueueResult> queue_run(const std::vector<OrderMsg>& msgs, std::size_t capacity,
                                       double rate_per_us, bool record = true) {
    auto r = std::make_unique<QueueResult>();
    EventSink null;
    auto engine = std::make_unique<MatchingEngine>(null);
    const auto period_ns = rate_per_us > 0 ? static_cast<std::uint64_t>(1000.0 / rate_per_us) : 0;
    const std::uint64_t start = now_ns();
    r->stats = run_spsc<Stamped>(
        capacity,
        [&](auto&& emit) {
            std::uint64_t next = now_ns();
            for (const OrderMsg& m : msgs) {
                if (period_ns != 0) {
                    while (now_ns() < next) {
                        cpu_relax();
                    }
                    next += period_ns; // fixed schedule: a late message does not shift later ones
                }
                emit(Stamped{m, now_ns()});
            }
        },
        [&](const Stamped& s) {
            const std::uint64_t popped = now_ns();
            engine->process(s.msg);
            const std::uint64_t done = now_ns();
            if (record) {
                // steady_clock is one system-wide counter, so stamps from the two
                // cores are comparable; popped >= pushed (the push happened-before the pop).
                r->to_pop.record(popped - s.pushed_ns);
                r->to_done.record(done - s.pushed_ns);
            }
        });
    r->achieved_rate =
        static_cast<double>(msgs.size()) / (static_cast<double>(now_ns() - start) / 1000.0);
    return r;
}

void queue_section(const std::vector<OrderMsg>& msgs, std::string_view name) {
    std::printf("Queue latency through the pipeline (%.*s, %zu messages per run)\n"
                "Stamped when the intake thread emits; push->pop includes time queued.\n\n",
                static_cast<int>(name.size()), name.data(), msgs.size());
    (void)queue_run(msgs, 4096, 0, false); // warm-up
    std::printf("  %-26s %9s %8s | %-26s | %-26s\n", "", "achieved", "queue", "push -> pop (ns)",
                "push -> processed (ns)");
    std::printf("  %-26s %9s %8s | %8s %8s %8s | %8s %8s %8s\n", "load", "M msg/s", "full/msg",
                "p50", "p99", "p99.9", "p50", "p99", "p99.9");
    struct Config {
        const char* label;
        std::size_t capacity;
        double rate;
    };
    for (const Config& c :
         {Config{"paced 1 M msg/s, cap 4096", 4096, 1.0},
          Config{"paced 5 M msg/s, cap 4096", 4096, 5.0},
          Config{"paced 8 M msg/s, cap 4096", 4096, 8.0}, Config{"saturated, cap 64", 64, 0},
          Config{"saturated, cap 4096", 4096, 0}, Config{"saturated, cap 65536", 65536, 0}}) {
        const auto r = queue_run(msgs, c.capacity, c.rate);
        const auto pct = [](const LatencyHistogram& h, double p) {
            return static_cast<unsigned long long>(h.percentile(p));
        };
        std::printf("  %-26s %9.2f %8.3f | %8llu %8llu %8llu | %8llu %8llu %8llu\n", c.label,
                    r->achieved_rate,
                    static_cast<double>(r->stats.producer_waits) /
                        static_cast<double>(r->stats.messages),
                    pct(r->to_pop, 50), pct(r->to_pop, 99), pct(r->to_pop, 99.9),
                    pct(r->to_done, 50), pct(r->to_done, 99), pct(r->to_done, 99.9));
    }
    std::printf("\n");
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
        std::fprintf(stderr, "latency_bench: build with the release preset (NDEBUG not set; "
                             "timings would be meaningless)\n");
        return 2;
    }
    int passes = 5;
    bool smoke = false;
    std::string_view section = "all";
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--passes" && i + 1 < argc) {
            passes = std::max(1, std::atoi(argv[++i]));
        } else if (a == "--section" && i + 1 < argc) {
            section = argv[++i];
            if (section != "engine" && section != "queue" && section != "all") {
                std::fprintf(stderr, "unknown section\n");
                return 2;
            }
        } else if (a == "--smoke") {
            smoke = true;
        } else {
            std::fprintf(stderr, "usage: %s [--passes N] [--section engine|queue|all] [--smoke]\n",
                         argv[0]);
            return 2;
        }
    }
#ifdef __APPLE__
    // Ask for a performance core (macOS has no hard affinity API).
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif

    if (smoke) {
        const auto mix = random_mix(10'000);
        const auto r = measure(mix, 1);
        print_header();
        report("Random mix (smoke)", *r);
        const auto q = queue_run(mix, 64, 5.0);
        return r->all.count() == 10'000 && q->to_done.count() == 10'000 ? 0 : 1;
    }

    report_clock();
    const bench::ItchDay* day = bench::itch_day();
    if (section == "queue") {
        if (day != nullptr) {
            queue_section(day->reconstruction, "AAPL day, reconstruction stream");
        } else {
            queue_section(random_mix(1'000'000), "random mix");
        }
        return 0;
    }
    std::printf(
        "Latency per message in ns: %d timed passes after 1 warm-up pass, fresh engine per pass.\n"
        "Percentiles are histogram bucket upper bounds; timed/msg is wall time per message\n"
        "including the two clock reads.\n\n",
        passes);
    print_header();

    if (day != nullptr) {
        for (const ReplayMode mode : {ReplayMode::Reconstruction, ReplayMode::Matching}) {
            const auto r = measure(day->stream(mode), passes);
            report("AAPL day, " + std::string(to_string(mode)) + " stream", *r);
        }
    } else {
        std::printf("(AAPL replay skipped: no ITCH file at %s)\n", bench::itch_path().c_str());
    }
    const auto r = measure(random_mix(1'000'000), passes);
    report("Random mix (differential-test stream)", *r);
    if (section == "all") {
        std::printf("\n");
        if (day != nullptr) {
            queue_section(day->reconstruction, "AAPL day, reconstruction stream");
        } else {
            queue_section(random_mix(1'000'000), "random mix");
        }
    }
    return 0;
}
