// CQLab's simulator: one simulation, driven over a local socket, one JSON object a line.
// It grew out of the CQTwin engine and is CQLab's own since version 0.11.
#include <iostream>
#include <string>

#include <csignal>

#include "adapters/env/ndjson_server.h"
#include "adapters/env/online_env.h"

int main(int argc, char* argv[]) {
    if (argc < 3 || std::string(argv[1]) != "serve") {
        std::cerr << "Usage: cqlab-engine serve <config.json> [--port 0]\n";
        return 1;
    }
    int port = 0;                                  // 0: any free one; the first line printed says which
    for (int i = 3; i + 1 < argc; i += 2)
        if (std::string(argv[i]) == "--port") port = std::stoi(argv[i + 1]);
    try {
        OnlineEnv env(OnlineEnvConfig::from_file(argv[2]));
        std::signal(SIGINT, SIG_IGN);      // Ctrl-C is for whoever started us: they close the connection when they are done
        return run_ndjson_server(env, "127.0.0.1", port);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
