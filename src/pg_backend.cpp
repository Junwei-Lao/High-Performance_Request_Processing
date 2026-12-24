#include "pg_backend.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <thread>

static inline void append_u64(std::vector<uint8_t>& out, uint64_t x) {
    for (int i = 0; i < 8; i++) {
        out.push_back(static_cast<uint8_t>(x & 0xFF));
        x >>= 8;
    }
}

uint64_t PgBackend::now_ns() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

PgBackend::PgBackend(Options opt) : opt_(std::move(opt)) {
#ifndef USE_PG
    (void)opt_;
    throw std::runtime_error("PgBackend requires USE_PG=1 (compile with -DUSE_PG and link -lpq).");
#else
    if (opt_.pool_size <= 0) opt_.pool_size = 1;
    if (opt_.cache_ttl_ms < 0) opt_.cache_ttl_ms = 0;
    if (opt_.max_cache_entries == 0) opt_.max_cache_entries = 1;

    pool_free_.reserve(static_cast<size_t>(opt_.pool_size));
    pool_all_.reserve(static_cast<size_t>(opt_.pool_size));

    // Create pool connections
    for (int i = 0; i < opt_.pool_size; i++) {
        PGconn* conn = PQconnectdb(opt_.conninfo.c_str());
        if (!conn || PQstatus(conn) != CONNECTION_OK) {
            std::string err = conn ? PQerrorMessage(conn) : "PQconnectdb returned null";
            if (conn) PQfinish(conn);
            // Clean up any already-created conns
            for (PGconn* c : pool_all_) PQfinish(c);
            throw std::runtime_error("PostgreSQL connect failed: " + err);
        }

        pool_all_.push_back(conn);
        pool_free_.push_back(conn);

        // Prepare statements on this connection
        try {
            prepare_statements(conn);
        } catch (...) {
            for (PGconn* c : pool_all_) PQfinish(c);
            throw;
        }
    }
#endif
}

PgBackend::~PgBackend() {
#ifdef USE_PG
    // Close all connections
    for (PGconn* c : pool_all_) {
        PQfinish(c);
    }
    pool_all_.clear();
    pool_free_.clear();
#endif
}

#ifdef USE_PG
void PgBackend::ConnHandle::release() {
    if (conn && owner) {
        std::lock_guard<std::mutex> lk(owner->pool_mu_);
        owner->pool_free_.push_back(conn);
        owner->pool_cv_.notify_one();
        conn = nullptr;
        owner = nullptr;
    }
}
#endif

bool PgBackend::cache_get(uint64_t sig, std::vector<uint8_t>& out) {
    const uint64_t ttl_ns = static_cast<uint64_t>(opt_.cache_ttl_ms) * 1000ULL * 1000ULL;

    std::lock_guard<std::mutex> lk(cache_mu_);
    auto it = cache_.find(sig);
    if (it == cache_.end()) return false;

    if (ttl_ns > 0) {
        // Read the clock with the lock held: an earlier time could be older than
        // last_refresh_ns, and the unsigned age would wrap around to a huge value
        uint64_t age = now_ns() - it->second.last_refresh_ns;
        if (age > ttl_ns) return false;
    }

    out = it->second.value;
    return true;
}

void PgBackend::cache_evict_if_needed_locked() {
    // Called with cache_mu_ held.
    if (cache_.size() <= opt_.max_cache_entries) return;

    // Evict oldest entries until size fits.
    // Simple O(n) scan is fine for small projects.
    while (cache_.size() > opt_.max_cache_entries) {
        auto victim = cache_.begin();
        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (it->second.last_refresh_ns < victim->second.last_refresh_ns) {
                victim = it;
            }
        }
        cache_.erase(victim);
    }
}

void PgBackend::cache_put(uint64_t sig, std::vector<uint8_t> value) {
    const uint64_t t = now_ns();
    std::lock_guard<std::mutex> lk(cache_mu_);
    cache_[sig] = CacheEntry{std::move(value), t};
    cache_evict_if_needed_locked();
}

#ifdef USE_PG
PgBackend::ConnHandle PgBackend::acquire_conn() {
    std::unique_lock<std::mutex> lk(pool_mu_);
    pool_cv_.wait(lk, [&]{ return !pool_free_.empty(); });

    PGconn* conn = pool_free_.back();
    pool_free_.pop_back();
    return ConnHandle(conn, this);
}

void PgBackend::prepare_statements(PGconn* conn) {
    // Prepared statement: select bucket by sig, optional limit
    // We prepare two statements: unlimited and limited (if enabled).
    {
        const char* name = "sel_bucket_unlimited";
        const char* sql  = "SELECT payload FROM items WHERE sig = $1";
        PGresult* r = PQprepare(conn, name, sql, 1, nullptr);
        if (!r || PQresultStatus(r) != PGRES_COMMAND_OK) {
            std::string err = PQerrorMessage(conn);
            if (r) PQclear(r);
            throw std::runtime_error("PQprepare failed (unlimited): " + err);
        }
        PQclear(r);
    }

    {
        const char* name = "sel_bucket_limited";
        const char* sql  = "SELECT payload FROM items WHERE sig = $1 LIMIT $2";
        PGresult* r = PQprepare(conn, name, sql, 2, nullptr);
        if (!r || PQresultStatus(r) != PGRES_COMMAND_OK) {
            std::string err = PQerrorMessage(conn);
            if (r) PQclear(r);
            throw std::runtime_error("PQprepare failed (limited): " + err);
        }
        PQclear(r);
    }
}

std::vector<uint8_t> PgBackend::query_bucket(PGconn* conn, uint64_t sig) {
    // We return a compact "result buffer" that represents the bucket.
    // To keep it simple and fast:
    // - concatenate lengths + bytes (up to a cap), OR
    // - compute a rolling hash.
    //
    // Here we do a rolling hash over all payload bytes and return 8 bytes.
    // This keeps response small, so network isn't the bottleneck.

    std::string sig_str = std::to_string(sig);

    const char* values_unlimited[1] = { sig_str.c_str() };
    int lengths_unlimited[1] = { static_cast<int>(sig_str.size()) };
    int formats_unlimited[1] = { 0 }; // text

    PGresult* res = nullptr;

    if (opt_.max_rows_per_sig > 0) {
        std::string lim_str = std::to_string(opt_.max_rows_per_sig);
        const char* values[2] = { sig_str.c_str(), lim_str.c_str() };
        int lengths[2] = { (int)sig_str.size(), (int)lim_str.size() };
        int formats[2] = { 0, 0 };

        res = PQexecPrepared(conn, "sel_bucket_limited", 2, values, lengths, formats, 1 /*binary results?*/);
        // Note: even with resultFormat=1, BYTEA comes as raw binary in getvalue().
    } else {
        res = PQexecPrepared(conn, "sel_bucket_unlimited", 1, values_unlimited, lengths_unlimited, formats_unlimited, 1);
    }

    if (!res) {
        throw std::runtime_error("PQexecPrepared returned null: " + std::string(PQerrorMessage(conn)));
    }

    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        std::string err = PQerrorMessage(conn);
        PQclear(res);
        throw std::runtime_error("Query failed: " + err);
    }

    int rows = PQntuples(res);
    // Rolling hash
    uint64_t h = 1469598103934665603ULL; // FNV offset basis
    for (int r = 0; r < rows; r++) {
        // Column 0 is payload BYTEA; in binary mode (resultFormat=1), value is raw bytes.
        const unsigned char* p = (const unsigned char*)PQgetvalue(res, r, 0);
        int len = PQgetlength(res, r, 0);
        for (int i = 0; i < len; i++) {
            h ^= (uint64_t)p[i];
            h *= 1099511628211ULL; // FNV prime
        }
    }

    PQclear(res);

    std::vector<uint8_t> out;
    out.reserve(16);
    append_u64(out, sig);
    append_u64(out, h);
    return out;
}
#endif

std::vector<uint8_t> PgBackend::process(uint64_t sig) {
#ifndef USE_PG
    (void)sig;
    throw std::runtime_error("PgBackend::process called but USE_PG is not enabled.");
#else
    // 1) Cache hit?
    std::vector<uint8_t> cached;
    if (cache_get(sig, cached)) {
        return cached;
    }

    // 2) Cache miss -> acquire conn, query bucket
    auto handle = acquire_conn();
    if (PQstatus(handle.conn) != CONNECTION_OK) {
        // Lost during an earlier query (e.g. database restart): reconnect
        PQreset(handle.conn);
        prepare_statements(handle.conn);
    }
    std::vector<uint8_t> out = query_bucket(handle.conn, sig);

    // 3) Store in cache and return
    cache_put(sig, out);
    return out;
#endif
}
