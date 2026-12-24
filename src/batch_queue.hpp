#pragma once
#include "request.hpp"
#include "util_time.hpp"
#include <unordered_map>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <chrono>

struct Batch {
    uint64_t sig;
    std::vector<Request*> reqs;
};

class BatchQueue {
    struct BucketInfo {
        std::vector<Request*> reqs;
        uint64_t first_arrival_ns;  // timestamp of first request in this bucket
    };

    std::unordered_map<uint64_t, BucketInfo> buckets;
    std::mutex m;
    std::condition_variable cv;
    size_t pending = 0;
    int timed_waiters = 0;  // workers waiting for one of the pending buckets to be ready
    bool stopped = false;

    int batch_max;
    int low_watermark;
    uint64_t batch_timeout_us;

    // Remove a bucket and return it as a batch. Called with m held.
    Batch take(std::unordered_map<uint64_t, BucketInfo>::iterator it) {
        Batch b{it->first, std::move(it->second.reqs)};
        pending -= b.reqs.size();
        buckets.erase(it);

        // If this brought pending below low_watermark, the remaining buckets are
        // ready now, so don't let the waiting workers sleep until their timeout.
        if (timed_waiters > 0 && pending > 0 && pending < (size_t)low_watermark) {
            cv.notify_one();
        }
        return b;
    }

public:
    BatchQueue(int bm, int lw, uint64_t timeout_us)
        : batch_max(bm), low_watermark(lw), batch_timeout_us(timeout_us) {}

    void push(Request* r) {
        std::lock_guard<std::mutex> lk(m);
        auto& bucket = buckets[r->sig];

        // If this is the first request in the bucket, record its arrival time
        if (bucket.reqs.empty()) {
            bucket.first_arrival_ns = r->arrival_ns;
        }

        bucket.reqs.push_back(r);
        pending++;
        cv.notify_one();
    }

    // Call once nothing will be pushed anymore: workers drain what is left, then
    // pop() returns false.
    void stop() {
        std::lock_guard<std::mutex> lk(m);
        stopped = true;
        cv.notify_all();
    }

    // Wait for the next batch. Returns false once the queue is stopped and empty.
    bool pop(Batch& out) {
        std::unique_lock<std::mutex> lk(m);
        const uint64_t timeout_ns = batch_timeout_us * 1000ULL;  // convert us to ns

        // Start over after every wakeup: another worker may have taken the bucket
        // this one was waiting for, or emptied the queue.
        while (true) {
            // Wait until we have at least one request
            cv.wait(lk, [&]{ return pending > 0 || stopped; });
            if (pending == 0) return false;

            // Find the oldest bucket and the oldest full bucket (reached batch_max)
            auto oldest_it = buckets.begin();
            auto full_it = buckets.end();
            for (auto it = buckets.begin(); it != buckets.end(); ++it) {
                const auto& bucket = it->second;
                if (bucket.first_arrival_ns < oldest_it->second.first_arrival_ns) {
                    oldest_it = it;
                }
                if (bucket.reqs.size() >= (size_t)batch_max &&
                    (full_it == buckets.end() ||
                     bucket.first_arrival_ns < full_it->second.first_arrival_ns)) {
                    full_it = it;
                }
            }

            // Priority: full buckets > low watermark > timeout
            if (full_it != buckets.end()) {
                out = take(full_it);
                return true;
            }

            // The oldest bucket is ready if:
            // 1. Total pending is below low_watermark (low traffic - FIFO mode)
            // 2. It has waited for batch_timeout_us
            // 3. The queue is stopped, so there is nothing left to wait for
            uint64_t age_ns = now_ns() - oldest_it->second.first_arrival_ns;
            if (pending < (size_t)low_watermark || age_ns >= timeout_ns || stopped) {
                out = take(oldest_it);
                return true;
            }

            // Nothing is ready: sleep until the oldest bucket times out or a new
            // request arrives
            timed_waiters++;
            cv.wait_for(lk, std::chrono::nanoseconds(timeout_ns - age_ns));
            timed_waiters--;
        }
    }
};
