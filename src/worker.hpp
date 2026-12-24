// worker.hpp
#pragma once
#include "fifo_queue.hpp"
#include "batch_queue.hpp"
#include "backend.hpp"
#include <thread>
#include <vector>

// The workers run until the queue is stopped and empty. The caller must join them
// before destroying the queue or the backend.
std::vector<std::thread> start_workers_fifo(int n, FIFOQueue<Request*>& q, Backend& b);
std::vector<std::thread> start_workers_batch(int n, BatchQueue& q, Backend& b);
