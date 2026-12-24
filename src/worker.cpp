// worker.cpp
#include "worker.hpp"
#include <unistd.h>
#include <cerrno>
#include <exception>
#include <iostream>
#include <string>

// ----------- safe full write -----------
static bool write_full(int fd, const char* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(fd, buf + off, len - off);

        if (n > 0) {
            off += static_cast<size_t>(n);
            continue;
        }

        if (n < 0 && errno == EINTR) {
            continue; // retry
        }

        // EPIPE / ECONNRESET / other error → give up
        return false;
    }
    return true;
}

// ----------- safe backend call -----------
// A failed lookup (bad signature, lost database connection) must not take the
// whole server down. Log it and return nothing, so that only the affected clients
// are closed without an answer.
static std::vector<uint8_t> process_or_empty(Backend& b, uint64_t sig) {
    try {
        return b.process(sig);
    } catch (const std::exception& e) {
        std::cerr << "[worker] sig=" + std::to_string(sig) + ": " + e.what() + "\n";
        return {};
    }
}

// ---------------- FIFO workers ----------------

std::vector<std::thread> start_workers_fifo(int n, FIFOQueue<Request*>& q, Backend& b) {
    std::vector<std::thread> workers;
    for (int i = 0; i < n; i++) {
        workers.emplace_back([&q, &b]{
            Request* r;
            while (q.pop(r)) {
                auto out = process_or_empty(b, r->sig);

                write_full(r->fd, reinterpret_cast<const char*>(out.data()), out.size());

                ::close(r->fd);
                delete r;
            }
        });
    }
    return workers;
}

// ---------------- Batch workers ----------------

std::vector<std::thread> start_workers_batch(int n, BatchQueue& q, Backend& b) {
    std::vector<std::thread> workers;
    for (int i = 0; i < n; i++) {
        workers.emplace_back([&q, &b]{
            Batch batch;
            while (q.pop(batch)) {
                auto out = process_or_empty(b, batch.sig);

                for (auto* r : batch.reqs) {
                    write_full(r->fd, reinterpret_cast<const char*>(out.data()), out.size());
                    ::close(r->fd);
                    delete r;
                }
            }
        });
    }
    return workers;
}
