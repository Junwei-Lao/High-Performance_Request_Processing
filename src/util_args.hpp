#pragma once
#include <string>

struct Config {
    std::string host = "0.0.0.0";
    int port = 9090;

    bool batch = false;
    int threads = 4;

    int batch_max = 32;
    int low_watermark = 64;
    int batch_timeout_us = 200;
    

    // Backend selection
    std::string backend = "mem";   // "mem" or "pg"

    // PostgreSQL config
    std::string pg_conninfo =
        "host=127.0.0.1 port=5432 dbname=perf user=perf password=perf";
    int pg_pool_size = 8;
    int pg_cache_ttl_ms = 2000;
    int pg_max_cache_entries = 4096;
    int pg_max_rows_per_sig = 50;  // 0 = unlimited
};

Config parse_args(int argc, char** argv);
