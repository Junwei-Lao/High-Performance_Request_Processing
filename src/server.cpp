// server.cpp
#include "server.hpp"
#include "fifo_queue.hpp"
#include "batch_queue.hpp"
#include "worker.hpp"
#include "mem_backend.hpp"
#include "pg_backend.hpp"
#include "util_time.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>

// ---------- graceful shutdown ----------
static std::atomic<bool> g_stop{false};
static int g_listen_fd = -1;

static void handle_signal(int) {
    g_stop.store(true, std::memory_order_relaxed);
    if (g_listen_fd >= 0) {
        ::close(g_listen_fd); // unblock accept()
        g_listen_fd = -1;
    }
}

int run_server(const Config& cfg) {
    std::cout << "[server] Starting...\n" << std::flush;

    // Writing to a client that already disconnected must fail with EPIPE instead
    // of killing the process
    std::signal(SIGPIPE, SIG_IGN);

    // -------------------------
    // Backend selection
    // (before the port opens, so clients never reach a server without a backend)
    // -------------------------
    std::unique_ptr<Backend> backend;

    if (cfg.backend == "pg") {
#ifdef USE_PG
        PgBackend::Options popt;
        popt.conninfo = cfg.pg_conninfo;
        popt.pool_size = cfg.pg_pool_size;
        popt.cache_ttl_ms = cfg.pg_cache_ttl_ms;
        popt.max_cache_entries = cfg.pg_max_cache_entries;
        popt.max_rows_per_sig = cfg.pg_max_rows_per_sig;

        try {
            backend = std::make_unique<PgBackend>(popt);
        } catch (const std::exception& e) {
            std::cerr << "[server] " << e.what() << "\n";
            return 1;
        }
        std::cout << "[server] Using PostgreSQL backend\n";
#else
        std::cerr << "[server] Built without PostgreSQL support\n";
        return 1;
#endif
    } else {
        backend = std::make_unique<MemBackend>();
        std::cout << "[server] Using in-memory backend\n";
    }

    std::cout << std::flush;

    // -------------------------
    // Socket setup
    // -------------------------
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        perror("socket");
        return 1;
    }
    g_listen_fd = s;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    int opt = 1;

    // allow fast restart after benchmark runs (not SO_REUSEPORT: it would let a second
    // server share the port and take part of the requests)
    if (::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt(SO_REUSEADDR)");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(cfg.port));

    // ---------- bind host handling ----------
    if (cfg.host == "0.0.0.0" || cfg.host.empty() || cfg.host == "*") {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else {
        if (::inet_pton(AF_INET, cfg.host.c_str(), &addr.sin_addr) != 1) {
            std::cerr << "[server] Invalid host '" << cfg.host
                      << "', falling back to INADDR_ANY\n";
            addr.sin_addr.s_addr = INADDR_ANY;
        }
    }

    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        perror("bind");
        ::close(s);
        g_listen_fd = -1;
        return 1;
    }

    if (::listen(s, SOMAXCONN) < 0) {
        perror("listen");
        ::close(s);
        g_listen_fd = -1;
        return 1;
    }

    std::cout << "[server] Bound and listening on "
              << cfg.host << ":" << cfg.port << "\n" << std::flush;

    // -------------------------
    // Queues
    // -------------------------
    FIFOQueue<Request*> fifo;
    BatchQueue batch(cfg.batch_max, cfg.low_watermark, cfg.batch_timeout_us);

    // -------------------------
    // Workers
    // -------------------------
    auto workers = cfg.batch
        ? start_workers_batch(cfg.threads, batch, *backend)
        : start_workers_fifo(cfg.threads, fifo, *backend);

    std::cout << "[server] Workers started\n" << std::flush;

    // -------------------------
    // Accept loop
    // -------------------------
    while (!g_stop.load(std::memory_order_relaxed)) {
        int fd = ::accept(s, nullptr, nullptr);

        if (fd < 0) {
            if (g_stop.load()) break;
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }

        // Requests are read on this thread, so don't let a client that connects
        // but sends nothing block everyone else forever
        timeval read_timeout{1, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &read_timeout, sizeof(read_timeout));

        char buf[1024];
        int n = static_cast<int>(::read(fd, buf, sizeof(buf) - 1));

        if (n <= 0) {
            ::close(fd);
            continue;
        }

        buf[n] = '\0';

        char* p = std::strstr(buf, "sig=");
        uint64_t sig = 0;
        if (p) sig = std::strtoull(p + 4, nullptr, 10);

        auto* r = new Request{sig, fd, now_ns()};

        if (cfg.batch)
            batch.push(r);
        else
            fifo.push(r);
    }

    if (g_listen_fd >= 0) {
        ::close(g_listen_fd);
        g_listen_fd = -1;
    }

    // The workers use the queues and the backend, which are destroyed on return, so
    // let them answer what is still queued and wait for them to finish
    batch.stop();
    fifo.stop();
    for (auto& t : workers) t.join();

    std::cout << "[server] Shutdown\n" << std::flush;
    return 0;
}
