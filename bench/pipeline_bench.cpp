// M4.6: end-to-end throughput, single-threaded vs the two-thread pipeline.
//
// Same input and the same work in both: the Nasdaq ITCH sample day for AAPL,
// held in memory (no disk I/O), decoded, mapped to OrderMsgs by
// itch::OrderMapper and matched by the engine.
//
//   EndToEnd/single_thread      decode + map + match on one thread
//   EndToEnd/pipeline/cap:N     decode + map on the intake thread, match on this one
//   PreMapped/single_thread     the OrderMsg stream straight into the engine
//   PreMapped/pipeline/cap:N    the same stream pushed through the queue:
//                               intake does nothing else, so the difference
//                               is the cost of the queue and the handoff
//
// Wall-clock time (UseRealTime): CPU time of the main thread would hide the
// intake thread's work. Items are ITCH messages for EndToEnd and engine
// messages for PreMapped. Needs data/raw/itch/AAPL.itch (or LOB_ITCH_FILE);
// skipped otherwise.

#include "itch_day.hpp"
#include "lob/itch_decoder.hpp"
#include "lob/matching_engine.hpp"
#include "lob/order_mapper.hpp"
#include "lob/pipeline.hpp"

#include <benchmark/benchmark.h>
#include <cstdint>
#include <memory>
#include <string>

#ifdef __APPLE__
#include <pthread.h>
#include <sys/qos.h>
#endif

namespace {

using namespace lob;

bool skip_without_data(benchmark::State& st) {
    if (bench::itch_day() == nullptr) {
        st.SkipWithMessage("no ITCH file at " + bench::itch_path() +
                           " (run data/fetch_itch_sample.sh AAPL)");
        return true;
    }
    return false;
}

void set_counters(benchmark::State& st, std::size_t items, const PipelineStats* ps = nullptr) {
    const auto n = static_cast<double>(items);
    st.SetItemsProcessed(st.iterations() * static_cast<std::int64_t>(items));
    st.counters["ns/msg"] =
        benchmark::Counter(static_cast<double>(st.iterations()) * n,
                           benchmark::Counter::kIsRate | benchmark::Counter::kInvert);
    if (ps != nullptr) {
        // Per message, from the last iteration: how often each side had to wait.
        const auto msgs = static_cast<double>(ps->messages);
        st.counters["full/msg"] = static_cast<double>(ps->producer_waits) / msgs;
        st.counters["empty/msg"] = static_cast<double>(ps->consumer_waits) / msgs;
    }
}

// --- End to end: ITCH bytes -> engine --------------------------------------

void BM_EndToEnd_SingleThread(benchmark::State& st) {
    if (skip_without_data(st)) {
        return;
    }
    const auto& frames = bench::itch_day()->frames;
    EventSink null;
    for (auto _ : st) {
        st.PauseTiming();
        auto engine = std::make_unique<MatchingEngine>(null);
        auto mapper = std::make_unique<itch::OrderMapper>();
        st.ResumeTiming();
        for (const auto& f : frames) {
            const itch::BookOps ops = mapper->map(itch::decode(f));
            for (const OrderMsg& m : ops.view()) {
                engine->process(m);
            }
        }
        st.PauseTiming();
        engine.reset();
        mapper.reset();
        st.ResumeTiming();
    }
    set_counters(st, frames.size());
}
BENCHMARK(BM_EndToEnd_SingleThread)
    ->Name("EndToEnd/single_thread")
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);

void BM_EndToEnd_Pipeline(benchmark::State& st) {
    if (skip_without_data(st)) {
        return;
    }
    const auto capacity = static_cast<std::size_t>(st.range(0));
    const auto& frames = bench::itch_day()->frames;
    EventSink null;
    PipelineStats ps;
    for (auto _ : st) {
        st.PauseTiming();
        auto engine = std::make_unique<MatchingEngine>(null);
        auto mapper = std::make_unique<itch::OrderMapper>();
        st.ResumeTiming();
        ps = run_pipeline(*engine, capacity, [&](auto&& emit) {
            for (const auto& f : frames) {
                const itch::BookOps ops = mapper->map(itch::decode(f));
                for (const OrderMsg& m : ops.view()) {
                    emit(m);
                }
            }
        });
        st.PauseTiming();
        engine.reset();
        mapper.reset();
        st.ResumeTiming();
    }
    set_counters(st, frames.size(), &ps);
}
BENCHMARK(BM_EndToEnd_Pipeline)
    ->Name("EndToEnd/pipeline")
    ->ArgName("cap")
    ->Arg(64)
    ->Arg(1024)
    ->Arg(4096)
    ->Arg(65536)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);

// --- Pre-mapped: OrderMsg stream -> engine ---------------------------------

void BM_PreMapped_SingleThread(benchmark::State& st) {
    if (skip_without_data(st)) {
        return;
    }
    const auto& msgs = bench::itch_day()->reconstruction;
    EventSink null;
    for (auto _ : st) {
        st.PauseTiming();
        auto engine = std::make_unique<MatchingEngine>(null);
        st.ResumeTiming();
        for (const OrderMsg& m : msgs) {
            engine->process(m);
        }
        st.PauseTiming();
        engine.reset();
        st.ResumeTiming();
    }
    set_counters(st, msgs.size());
}
BENCHMARK(BM_PreMapped_SingleThread)
    ->Name("PreMapped/single_thread")
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);

void BM_PreMapped_Pipeline(benchmark::State& st) {
    if (skip_without_data(st)) {
        return;
    }
    const auto capacity = static_cast<std::size_t>(st.range(0));
    const auto& msgs = bench::itch_day()->reconstruction;
    EventSink null;
    PipelineStats ps;
    for (auto _ : st) {
        st.PauseTiming();
        auto engine = std::make_unique<MatchingEngine>(null);
        st.ResumeTiming();
        ps = run_pipeline(*engine, capacity, [&](auto&& emit) {
            for (const OrderMsg& m : msgs) {
                emit(m);
            }
        });
        st.PauseTiming();
        engine.reset();
        st.ResumeTiming();
    }
    set_counters(st, msgs.size(), &ps);
}
BENCHMARK(BM_PreMapped_Pipeline)
    ->Name("PreMapped/pipeline")
    ->ArgName("cap")
    ->Arg(64)
    ->Arg(4096)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);

} // namespace

int main(int argc, char** argv) {
#ifdef __APPLE__
    // Performance cores for this thread and (inherited) the intake thread.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
        return 1;
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
