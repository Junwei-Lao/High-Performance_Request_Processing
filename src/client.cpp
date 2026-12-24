#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <random>
#include <chrono>

static std::string make_http_request(uint64_t sig) {
    return
        "GET /query?sig=" + std::to_string(sig) + " HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Connection: close\r\n"
        "\r\n";
}

// Returns true if the server answered
static bool send_one_request(const std::string& host, int port, uint64_t sig) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host.c_str(), &addr.sin_addr);

    if (connect(fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return false;
    }

    std::string req = make_http_request(sig);
    send(fd, req.data(), req.size(), 0);

    // Drain response (don’t care about contents)
    char buf[1024];
    bool answered = false;
    while (recv(fd, buf, sizeof(buf), 0) > 0) answered = true;

    close(fd);
    return answered;
}

int main(int argc, char** argv) {
    // ---- Config knobs ----
    std::string host = "127.0.0.1";
    int port = 9090;

    int total_requests = 10000;
    int concurrency = 32;

    bool ddos_mode = false;
    int burst_size = 1000;
    int burst_pause_ms = 50;

    uint64_t sig_space = 1024;   // number of similarity buckets

    // ---- Parse args (minimal) ----
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--host") && i + 1 < argc) host = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--requests") && i + 1 < argc) total_requests = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--concurrency") && i + 1 < argc) concurrency = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ddos")) ddos_mode = true;
        else if (!strcmp(argv[i], "--burst-size") && i + 1 < argc) burst_size = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--burst-pause-ms") && i + 1 < argc) burst_pause_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--sig-space") && i + 1 < argc) sig_space = atoll(argv[++i]);
    }

    in_addr ip{};
    if (inet_pton(AF_INET, host.c_str(), &ip) != 1) {
        std::cerr << "[client] Invalid host '" << host << "', falling back to 127.0.0.1\n";
        host = "127.0.0.1";
    }
    if (burst_size < 1) burst_size = 1;  // an empty burst would never finish

    std::atomic<int> answered{0};

    auto worker = [&](int id) {
        // One generator per thread: they are not safe to share
        std::mt19937_64 rng(std::random_device{}() + id);
        std::uniform_int_distribution<uint64_t> sig_dist(0, sig_space - 1);

        // Split the requests evenly, the first threads take the remainder
        const int quota = total_requests / concurrency
                        + (id < total_requests % concurrency ? 1 : 0);
        int sent = 0;
        while (sent < quota) {
            int batch = ddos_mode ? burst_size : 1;

            for (int i = 0; i < batch && sent < quota; i++) {
                uint64_t sig = sig_dist(rng);
                if (send_one_request(host, port, sig)) answered++;
                sent++;
            }

            if (ddos_mode) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(burst_pause_ms));
            }
        }
    };

    // ---- Launch threads ----
    std::vector<std::thread> threads;
    for (int i = 0; i < concurrency; i++) {
        threads.emplace_back(worker, i);
    }
    for (auto& t : threads) t.join();

    std::cout << "Client finished: " << answered << " of " << total_requests
              << " requests answered\n";

    // Fail only if the server never answered: one lost connection among many
    // should not abort a benchmark
    return answered > 0 ? 0 : 1;
}
