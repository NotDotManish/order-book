#pragma once

// Two-thread pipeline: an intake thread produces OrderMsgs and pushes them
// through an SpscQueue; the calling thread pops them and runs the engine.
//
//   intake thread:   produce(emit) ── emit(msg) ──► [SpscQueue<OrderMsg>]
//   calling thread:                                   └──► engine.process(msg)
//
// The engine stays single-threaded and does no I/O: it is only ever touched by
// the calling thread. Its EventSink callbacks run on the calling thread too.
//
// Back-pressure: a full queue makes the producer wait, an empty queue makes the
// consumer wait, both with Backoff (spin with a CPU pause hint, then yield the
// thread). Nothing is dropped.
//
// Shutdown: after produce() returns (or throws), the intake thread sets `done`
// with release. The consumer stops only when it sees `done` (acquire) and then
// finds the queue empty. Every push happened before the release store, so after
// the acquire load an empty queue really is drained.

#include "lob/matching_engine.hpp"
#include "lob/platform.hpp"
#include "lob/spsc_queue.hpp"
#include "lob/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <thread>
#include <utility>

namespace lob {

// Spin briefly (the other side is usually only nanoseconds away), then give the
// core back to the OS so a waiting thread does not burn a core for long.
class Backoff {
public:
    static constexpr int kSpins = 64;

    void pause() noexcept {
        if (spins_ < kSpins) {
            ++spins_;
            cpu_relax();
        } else {
            std::this_thread::yield();
        }
    }
    void reset() noexcept { spins_ = 0; }

private:
    int spins_ = 0;
};

struct PipelineStats {
    std::uint64_t messages = 0;       // pushed by intake == processed by the engine
    std::uint64_t producer_waits = 0; // pushes that found the queue full
    std::uint64_t consumer_waits = 0; // times the consumer found the queue empty and had to wait
};

// Runs `produce(emit)` on a new intake thread, where `emit(const OrderMsg&)`
// pushes one message (waiting while the queue is full), and processes every
// message on the calling thread. Returns when both are done. An exception from
// `produce` is rethrown here after the messages emitted before it are processed.
template <class Produce>
PipelineStats run_pipeline(MatchingEngine& engine, std::size_t capacity, Produce&& produce) {
    SpscQueue<OrderMsg> queue(capacity);
    std::atomic<bool> done{false};
    std::exception_ptr intake_error;
    std::uint64_t producer_waits = 0; // intake thread only; read after join()

    std::thread intake([&] {
        try {
            produce([&](const OrderMsg& m) {
                if (!queue.try_push(m)) {
                    ++producer_waits;
                    Backoff backoff;
                    do {
                        backoff.pause();
                    } while (!queue.try_push(m));
                }
            });
        } catch (...) {
            intake_error = std::current_exception();
        }
        done.store(true, std::memory_order_release);
    });

    PipelineStats stats;
    OrderMsg m{};
    Backoff backoff;
    bool waiting = false;
    for (;;) {
        if (queue.try_pop(m)) {
            engine.process(m);
            ++stats.messages;
            backoff.reset();
            waiting = false;
            continue;
        }
        if (done.load(std::memory_order_acquire)) {
            while (queue.try_pop(m)) { // pushed just before `done`
                engine.process(m);
                ++stats.messages;
            }
            break;
        }
        if (!waiting) {
            ++stats.consumer_waits;
            waiting = true;
        }
        backoff.pause();
    }
    intake.join(); // also makes `producer_waits` and `intake_error` visible here

    stats.producer_waits = producer_waits;
    if (intake_error) {
        std::rethrow_exception(intake_error);
    }
    return stats;
}

} // namespace lob
