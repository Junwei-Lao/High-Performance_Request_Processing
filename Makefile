# WAIT_FOR_PORT falls back to /dev/tcp when nc is missing, and only bash has that
SHELL := /bin/bash

CXX := g++
CXXFLAGS := -std=c++20 -O3 -DNDEBUG -pthread -Wall -Wextra
LDFLAGS := -pthread
LDLIBS :=

USE_PG ?= 0
PG_INCLUDE ?= /usr/include/postgresql

BIN := bin
SERVER := $(BIN)/server
CLIENT := $(BIN)/client
PG_CONNECT_TEST := $(BIN)/pg_connect_test
PG_RW_TEST := $(BIN)/pg_rw_test

SRCS_SERVER := \
  src/main.cpp src/server.cpp src/worker.cpp \
  src/util_args.cpp src/mem_backend.cpp src/pg_backend.cpp

SRCS_CLIENT := src/client.cpp src/util_args.cpp
SRCS_PG_CONNECT_TEST := tests/pg_connect_test.cpp
SRCS_PG_RW_TEST := tests/pg_rw_test.cpp

HDRS := $(wildcard src/*.hpp)

HOST ?= 127.0.0.1
PORT ?= 9090
THREADS ?= 8
MODE ?= batch
BACKEND ?= pg

# Auto-enable PostgreSQL support if backend is set to pg
ifeq ($(BACKEND),pg)
  USE_PG := 1
endif
ifeq ($(USE_PG),1)
  CXXFLAGS += -DUSE_PG -I$(PG_INCLUDE)
  LDLIBS += -lpq
endif

# Named after USE_PG, so switching between BACKEND=mem and BACKEND=pg rebuilds the server
USE_PG_STAMP := $(BIN)/.use_pg_$(USE_PG)

BATCH_MAX ?= 32
LOW_WATERMARK ?= 64
BATCH_TIMEOUT_US ?= 50

PG_CONNINFO ?= "host=127.0.0.1 port=5432 dbname=perf user=perf password=perf"
PG_POOL_SIZE ?= 8
PG_CACHE_TTL_MS ?= 2000
PG_MAX_CACHE ?= 4096
PG_MAX_ROWS ?= 50

REQUESTS ?= 600000
CONCURRENCY ?= 32
SIG_SPACE ?= 1024

TRAFFIC ?= regular
BURST_SIZE ?= 1000
BURST_PAUSE_MS ?= 50

SERVER_FLAGS := \
  --host $(HOST) --port $(PORT) \
  --threads $(THREADS) \
  --mode $(MODE) \
  --backend $(BACKEND) \
  --batch-max $(BATCH_MAX) \
  --low-watermark $(LOW_WATERMARK) \
  --batch-timeout-us $(BATCH_TIMEOUT_US) \
  --pg-conninfo $(PG_CONNINFO) \
  --pg-pool-size $(PG_POOL_SIZE) \
  --pg-cache-ttl-ms $(PG_CACHE_TTL_MS) \
  --pg-max-cache $(PG_MAX_CACHE) \
  --pg-max-rows $(PG_MAX_ROWS)

CLIENT_FLAGS := \
  --requests $(REQUESTS) \
  --concurrency $(CONCURRENCY) \
  --sig-space $(SIG_SPACE)

ifeq ($(TRAFFIC),ddos)
  CLIENT_FLAGS += --ddos --burst-size $(BURST_SIZE) --burst-pause-ms $(BURST_PAUSE_MS)
endif

# ---------- helpers ----------

# Kill any process using the port
define KILL_PORT
	echo "Checking for processes on port $(PORT)..."; \
	if command -v lsof >/dev/null 2>&1; then \
	  PIDS=$$(lsof -ti:$(PORT) 2>/dev/null || true); \
	  if [ -n "$$PIDS" ]; then \
	    echo "Found processes on port $(PORT): $$PIDS"; \
	    echo $$PIDS | xargs kill -TERM 2>/dev/null || true; \
	    sleep 0.5; \
	    PIDS_STILL_ALIVE=$$(lsof -ti:$(PORT) 2>/dev/null || true); \
	    if [ -n "$$PIDS_STILL_ALIVE" ]; then \
	      echo "Force killing remaining processes: $$PIDS_STILL_ALIVE"; \
	      echo $$PIDS_STILL_ALIVE | xargs kill -KILL 2>/dev/null || true; \
	    fi; \
	  else \
	    echo "No processes found on port $(PORT)"; \
	  fi; \
	elif command -v fuser >/dev/null 2>&1; then \
	  fuser -k $(PORT)/tcp 2>/dev/null || true; \
	else \
	  echo "Warning: lsof/fuser not available, cannot check port"; \
	fi; \
	sleep 0.2
endef

# Check if port is available (non-blocking check)
define CHECK_PORT
	@if command -v lsof >/dev/null 2>&1; then \
	  if lsof -ti:$(PORT) >/dev/null 2>&1; then \
	    echo "Error: Port $(PORT) is already in use!"; \
	    echo "Run 'make kill_port' to free it, or kill the process manually"; \
	    exit 1; \
	  fi; \
	fi
endef

define WAIT_FOR_PORT
PORT_READY=0; \
for i in $$(seq 1 80); do \
  if command -v nc >/dev/null 2>&1; then \
    if nc -z $(HOST) $(PORT) >/dev/null 2>&1; then \
      PORT_READY=1; \
      break; \
    fi; \
  else \
    if (echo >/dev/tcp/$(HOST)/$(PORT)) >/dev/null 2>&1; then \
      PORT_READY=1; \
      break; \
    fi; \
  fi; \
  sleep 0.05; \
done; \
if [ $$PORT_READY -eq 0 ]; then \
  echo "Error: Timeout waiting for server on port $(PORT)"; \
  exit 1; \
fi
endef

# Comprehensive cleanup: kill server and all related processes
define CLEANUP_SERVER
	if [ -n "$$SERVER_PID" ]; then \
	  echo "Cleaning up server (PID: $$SERVER_PID)..."; \
	  if kill -0 $$SERVER_PID 2>/dev/null; then \
	    echo "Sending TERM to server $$SERVER_PID"; \
	    kill -TERM $$SERVER_PID 2>/dev/null || true; \
	    sleep 0.5; \
	    if kill -0 $$SERVER_PID 2>/dev/null; then \
	      echo "Sending KILL to server $$SERVER_PID"; \
	      kill -KILL $$SERVER_PID 2>/dev/null || true; \
	    fi; \
	  fi; \
	  pkill -TERM -P $$SERVER_PID 2>/dev/null || true; \
	  sleep 0.3; \
	  pkill -KILL -P $$SERVER_PID 2>/dev/null || true; \
	fi; \
	$(KILL_PORT)
endef

.PHONY: all build clean run bench bench_strace bench_time test_pg test_pg_rw print kill_port

all: build

$(BIN):
	mkdir -p $(BIN)

build: $(SERVER) $(CLIENT)
	@if [ "$(BACKEND)" = "pg" ] && [ "$(USE_PG)" = "1" ]; then \
	  echo "Building with PostgreSQL support (USE_PG=1)"; \
	fi

$(USE_PG_STAMP): | $(BIN)
	@rm -f $(BIN)/.use_pg_*
	@touch $@

$(SERVER): $(SRCS_SERVER) $(HDRS) $(USE_PG_STAMP) | $(BIN)
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS_SERVER) $(LDFLAGS) $(LDLIBS)

$(CLIENT): $(SRCS_CLIENT) $(HDRS) | $(BIN)
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS_CLIENT) $(LDFLAGS)

# ---------- tests ----------

test_pg: $(PG_CONNECT_TEST)
	$(PG_CONNECT_TEST) $(PG_CONNINFO)

test_pg_rw: $(PG_RW_TEST)
	$(PG_RW_TEST) $(PG_CONNINFO)

$(PG_CONNECT_TEST): $(SRCS_PG_CONNECT_TEST) | $(BIN)
	$(CXX) $(CXXFLAGS) -o $@ $^ -lpq

$(PG_RW_TEST): $(SRCS_PG_RW_TEST) | $(BIN)
	$(CXX) $(CXXFLAGS) -o $@ $^ -lpq

# ---------- run ----------

run: build
	@$(CHECK_PORT)
	$(SERVER) $(SERVER_FLAGS)

# ---------- bench ----------

# -------------------------
# Bench — server + client
# -------------------------
bench: build
	@mkdir -p results; \
	set -e; \
	SERVER_PID=""; \
	cleanup() { \
	  trap - EXIT INT TERM; \
	  $(CLEANUP_SERVER); \
	}; \
	trap cleanup EXIT INT TERM; \
	$(KILL_PORT); \
	echo "Starting server..."; \
	$(SERVER) $(SERVER_FLAGS) > results/server.log 2>&1 & \
	SERVER_PID=$$!; \
	$(WAIT_FOR_PORT) || { cleanup; exit 1; }; \
	echo "Server started (PID: $$SERVER_PID)"; \
	echo "Running client..."; \
	$(CLIENT) --host $(HOST) --port $(PORT) $(CLIENT_FLAGS) \
	  | tee results/client_$(MODE)_$(BACKEND)_$(TRAFFIC).txt || true; \
	cleanup

# -------------------------
# strace bench
# -------------------------
#bench_strace: build
#	@mkdir -p results; \
#	set -e; \
#	SERVER_PID=""; \
#	cleanup() { \
#	  trap - EXIT INT TERM; \
#	  $(CLEANUP_SERVER); \
#	}; \
#	trap cleanup EXIT INT TERM; \
#	$(KILL_PORT); \
	echo "Starting strace server (see results/server.log)..."; \
	strace -f -c -o results/strace_$(MODE)_$(BACKEND)_$(TRAFFIC).txt \
	  $(SERVER) $(SERVER_FLAGS) > results/server.log 2>&1 & \
	SERVER_PID=$$!; \
	$(WAIT_FOR_PORT) || { cleanup; exit 1; }; \
	echo "Server started (PID: $$SERVER_PID)"; \
	$(CLIENT) --host $(HOST) --port $(PORT) $(CLIENT_FLAGS) > /dev/null || true; \
	cleanup


# -------------------------
# time bench
# -------------------------
bench_time: build
	@mkdir -p results; \
	set -e; \
	SERVER_PID=""; \
	cleanup() { \
	  trap - EXIT INT TERM; \
	  $(CLEANUP_SERVER); \
	}; \
	trap cleanup EXIT INT TERM; \
	$(KILL_PORT); \
	echo "Starting server (see results/server.log)..."; \
	$(SERVER) $(SERVER_FLAGS) > results/server.log 2>&1 & \
	SERVER_PID=$$!; \
	$(WAIT_FOR_PORT) || { cleanup; exit 1; }; \
	echo "Server started (PID: $$SERVER_PID)"; \
	echo "Timing client workload..."; \
	/usr/bin/time -v -o results/time_client.txt \
	  $(CLIENT) --host $(HOST) --port $(PORT) $(CLIENT_FLAGS); \
	cleanup




clean:
	rm -rf bin results

kill_port:
	@$(KILL_PORT)

print:
	@echo "SERVER_FLAGS=$(SERVER_FLAGS)"
	@echo "CLIENT_FLAGS=$(CLIENT_FLAGS)"
