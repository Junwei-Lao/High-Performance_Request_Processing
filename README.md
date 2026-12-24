# High-Performance Request Processing Server

## Overview

This project compares two approaches for handling many similar TCP requests:

- FIFO processing: handle requests in arrival order, one-by-one.
- Batch processing: group "similar" requests together and satisfy them with a single database fetch.

The batch processing mode is implemented to accelerate many concurrent GET requests that ask for the same data signature. When the server receives multiple GETs whose query string contains an identical signature, it collects them into a batch and issues a single PostgreSQL fetch that returns up to 50 matching contents. Responses are then distributed to the grouped clients.

## Key components

- `server.cpp`, `server.hpp` — main server implementation.
- `client.cpp` — test client used to generate requests.
- `fifo_queue.hpp` — FIFO request queue implementation.
- `batch_queue.hpp` — batching queue that groups similar requests by signature.
- `pg_backend.*` — PostgreSQL backend used by the batch mode to fetch matching rows.
- `mem_backend.*` — in-memory backend used for local testing.
- `worker.cpp`, `worker.hpp` — worker threads that handle requests from queues.

## Build

The repository includes a `Makefile` with targets to build the client and server. From the project root run:

```sh
make build                # with PostgreSQL support (needs libpq)
make build BACKEND=mem    # without PostgreSQL
```

Binaries are placed in `bin/` as `server` and `client`.

## Configuration and tuning

- `Makefile` exposes a `BATCH_TIMEOUT_US` parameter (server flag `--batch-timeout-us`) used to control how long the batcher waits to collect similar requests before issuing a DB fetch. Adjusting it affects throughput and latency trade-offs; larger values increase batching (better throughput) but add latency for individual requests.
- `LOW_WATERMARK` (`--low-watermark`) turns that wait off in low traffic: while fewer requests than this are queued, the oldest signature is served immediately. The wait therefore only happens if `CONCURRENCY` is at least `LOW_WATERMARK`; with the defaults (32 and 64) it never does.
- `PG_MAX_ROWS` (`--pg-max-rows`) limits the DB fetch size. By default up to 50 items are fetched per signature per batch; 0 means unlimited.

## Running

Start a PostgreSQL server (if using the `pg_backend`) and ensure the schema under `sql/schema.sql` is applied. Then start the server and run clients to generate load:

```sh
# start server (background), with --mode fifo or --mode batch
bin/server --backend pg --mode batch &

# run a client workload
bin/client --requests 10000 --concurrency 32
```

Or let `make` start the server, run the client and stop the server again:

```sh
make bench MODE=fifo
make bench MODE=batch
```

Replace flags as needed — see `util_args.*` for the server options and `client.cpp` for the client options.


## Design notes

- Batching is signature-driven. The signature is carried in the GET query string (`/query?sig=...`); identical signatures are batched together.
- The current batch backend supports only PostgreSQL queries for fetching similar items; the design separates queueing from backend so additional backends can be added.
- Batch size is limited (50 results per fetch) to avoid overly large DB responses and to keep response distribution manageable.

## Extending or testing

- To test behavior without PostgreSQL, use the in-memory backend (`mem_backend.*`), e.g. `make bench BACKEND=mem`.
- To vary batching behavior, change `BATCH_TIMEOUT_US` and re-run the experiments, e.g. `make bench LOW_WATERMARK=16 BATCH_TIMEOUT_US=200`.
- There are small tests in `tests/` that exercise PG connectivity and basic read/write — useful when validating the DB backend.

