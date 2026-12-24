// server.hpp
#pragma once
#include "util_args.hpp"

// Runs until SIGINT/SIGTERM. Returns the process exit code: 0 after a normal
// shutdown, 1 if the server could not start.
int run_server(const Config& cfg);
