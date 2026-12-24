#pragma once
#include <queue>
#include <mutex>
#include <condition_variable>

template<typename T>
class FIFOQueue {
    std::queue<T> q;
    std::mutex m;
    std::condition_variable cv;
    bool stopped = false;

public:
    void push(T v) {
        std::lock_guard<std::mutex> lk(m);
        q.push(v);
        cv.notify_one();
    }

    // Call once nothing will be pushed anymore: workers drain what is left, then
    // pop() returns false.
    void stop() {
        std::lock_guard<std::mutex> lk(m);
        stopped = true;
        cv.notify_all();
    }

    // Wait for the next item. Returns false once the queue is stopped and empty.
    bool pop(T& out) {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&]{ return !q.empty() || stopped; });
        if (q.empty()) return false;
        out = q.front();
        q.pop();
        return true;
    }

    size_t size() {
        std::lock_guard<std::mutex> lk(m);
        return q.size();
    }
};
