#include "util_args.hpp"
#include <cstring>
#include <cstdlib>

Config parse_args(int argc, char** argv) {
    Config c;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--mode") && i + 1 < argc)
            c.batch = strcmp(argv[++i], "batch") == 0;

        else if (!strcmp(argv[i], "--threads") && i + 1 < argc)
            c.threads = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--batch-max") && i + 1 < argc)
            c.batch_max = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--low-watermark") && i + 1 < argc)
            c.low_watermark = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--batch-timeout-us") && i + 1 < argc)
            c.batch_timeout_us = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--backend") && i + 1 < argc)
            c.backend = argv[++i];

        else if (!strcmp(argv[i], "--pg-conninfo") && i + 1 < argc)
            c.pg_conninfo = argv[++i];

        else if (!strcmp(argv[i], "--pg-pool-size") && i + 1 < argc)
            c.pg_pool_size = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--pg-cache-ttl-ms") && i + 1 < argc)
            c.pg_cache_ttl_ms = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--pg-max-cache") && i + 1 < argc)
            c.pg_max_cache_entries = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--pg-max-rows") && i + 1 < argc)
            c.pg_max_rows_per_sig = atoi(argv[++i]);

        else if (!strcmp(argv[i], "--host") && i + 1 < argc)
            c.host = argv[++i];
            
        else if (!strcmp(argv[i], "--port") && i + 1 < argc)
            c.port = std::stoi(argv[++i]);

    }

    // Without a worker, no request would ever be answered
    if (c.threads < 1) c.threads = 1;
    if (c.batch_timeout_us < 0) c.batch_timeout_us = 0;
    return c;
}
