#include "util_args.hpp"
#include "server.hpp"

int main(int argc, char** argv) {
    auto cfg = parse_args(argc, argv);
    return run_server(cfg);
}
