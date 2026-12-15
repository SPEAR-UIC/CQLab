#include "ndjson_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <iostream>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "online_env.h"

using json = nlohmann::json;

namespace {

bool send_line(int fd, const json& j) {
    std::string s = j.dump();
    s.push_back('\n');
    std::size_t sent = 0;
    while (sent < s.size()) {
        ssize_t n = ::send(fd, s.data() + sent, s.size() - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

int run_ndjson_server(OnlineEnv& env, const std::string& host, int port) {
    int server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { std::perror("socket"); return 1; }

    int opt = 1;
    ::setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        std::cerr << "online-serve: invalid host: " << host << "\n";
        ::close(server_fd);
        return 1;
    }

    if (::bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::perror("bind");
        ::close(server_fd);
        return 1;
    }

    socklen_t alen = sizeof(addr);
    ::getsockname(server_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
    int actual_port = ntohs(addr.sin_port);

    if (::listen(server_fd, 1) < 0) {
        std::perror("listen");
        ::close(server_fd);
        return 1;
    }

    // Handshake line the launcher reads to learn the (possibly ephemeral) port.
    std::cout << "LISTENING " << actual_port << std::endl;
    std::cout.flush();

    int client = ::accept(server_fd, nullptr, nullptr);
    if (client < 0) { std::perror("accept"); ::close(server_fd); return 1; }

    std::string buf;
    char chunk[4096];
    bool running = true;

    while (running) {
        std::size_t nl;
        while ((nl = buf.find('\n')) == std::string::npos) {
            ssize_t n = ::recv(client, chunk, sizeof(chunk), 0);
            if (n <= 0) { running = false; break; }
            buf.append(chunk, static_cast<std::size_t>(n));
        }
        if (!running) break;

        std::string line = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        if (line.empty()) continue;

        json req;
        try {
            req = json::parse(line);
        } catch (const std::exception&) {
            send_line(client, { { "error", "invalid json" } });
            continue;
        }

        std::string cmd = req.value("cmd", std::string());
        try {
            if (cmd == "reset") {
                send_line(client, env.reset());
            } else if (cmd == "step" && env.action_space() == ActionSpace::Job) {
                // {"cmd":"step","job":<id or -1 to wait>,"allocator":"...","nodes":[...]}
                JobAction action;
                action.job_id    = req.at("job").get<int>();
                action.allocator = req.value("allocator", std::string());
                if (req.contains("nodes")) action.nodes = req["nodes"].get<std::vector<int>>();
                send_line(client, env.step(action));
            } else if (cmd == "run") {
                // {"cmd":"run","rule":<tree, absent = the oldest job>,"allocator":"...","started":<stop after>,"arrived":<or when this one comes>}; with "lots":<seed> by lot
                std::optional<JobRule> rule;
                if (req.contains("rule")) rule.emplace(req["rule"]);
                send_line(client, env.run(rule ? &*rule : nullptr, req.value("allocator", std::string()), req.value("started", 0L), req.value("arrived", -1L), req.value("lots", -1L)));
            } else if (cmd == "step") {
                int action;
                if (req.contains("action")) {
                    action = req["action"].get<int>();
                } else if (req.contains("policy")) {
                    action = env.policy_index(req["policy"].get<std::string>());
                    if (action < 0)
                        throw std::runtime_error("policy not in pool: " + req["policy"].get<std::string>());
                } else {
                    throw std::runtime_error("step requires 'action' or 'policy'");
                }
                send_line(client, env.step(action));
            } else if (cmd == "ask_when") {
                // {"cmd":"ask_when","every":s,"gap":s,"on":["sent","ended","cut","nodes"],"when":[trees]}
                Calls calls;
                calls.every = req.value("every", 0.0);
                calls.gap   = req.value("gap", 0.0);
                for (const std::string& kind : req.value("on", std::vector<std::string>())) {
                    if (kind == "sent")       calls.kinds |= Calls::Sent;
                    else if (kind == "ended") calls.kinds |= Calls::Ended;
                    else if (kind == "cut")   calls.kinds |= Calls::Cut;
                    else if (kind == "nodes") calls.kinds |= Calls::Nodes;
                    else throw std::runtime_error("ask_when: unknown event '" + kind + "'");
                }
                if (req.contains("when")) for (const json& tree : req["when"]) calls.when.emplace_back(tree);
                env.ask_when(std::move(calls));
                send_line(client, { { "ok", true } });
            } else if (cmd == "go") {
                // {"cmd":"go","select":{"first":[{"job":3,"allocator":".."}],"only":false,"rule":<tree>,"lots":<seed>,"allocator":".."},"started":n,"until":t}
                if (req.contains("select")) {
                    const json& s = req["select"];
                    Selection chosen;
                    if (s.contains("first")) for (const json& a : s["first"]) chosen.first.push_back(JobAction{a.at("job").get<int>(), a.value("allocator", std::string()), {}});
                    chosen.only = s.value("only", false);
                    if (s.contains("rule")) chosen.rule.emplace(s["rule"]);
                    chosen.lots = s.value("lots", -1L);
                    chosen.allocator = s.value("allocator", std::string());
                    env.select(std::move(chosen));
                }
                std::optional<SimTime> until;
                if (req.contains("until")) until = req["until"].get<double>();
                send_line(client, env.go(req.value("started", 0L), until));
            } else if (cmd == "limit_users") {
                send_line(client, env.limit_users(std::max(0, req.value("jobs", 0)), std::max(0, req.value("procs", 0))));
            } else if (cmd == "mark") {
                // From now on only the jobs number first to last count, and the machine is measured while they are sent.
                env.mark(req.at("first").get<long>(), req.at("last").get<long>(), req.value("skip", 0L), req.value("count", 0L));
                send_line(client, { { "ok", true } });
            } else if (cmd == "marks") {
                send_line(client, env.marks());
            } else if (cmd == "outcomes") {
                send_line(client, env.outcomes());
            } else if (cmd == "recording") {
                send_line(client, env.recording());
            } else if (cmd == "submit_job") {
                // Stream-mode ingestion: one "job" object or a "jobs" batch.
                // Returns { accepted:[ids], rejected:[{job_id,reason,...}] }.
                send_line(client, env.submit_jobs(req));
            } else if (cmd == "stream_advance") {
                if (!req.contains("until"))
                    throw std::runtime_error("stream_advance requires 'until'");
                send_line(client, env.stream_advance(req["until"].get<double>()));
            } else if (cmd == "stream_end") {
                send_line(client, env.stream_end());
            } else if (cmd == "close") {
                send_line(client, { { "ok", true } });
                running = false;
            } else {
                send_line(client, { { "error", "unknown cmd: " + cmd } });
            }
        } catch (const std::exception& e) {
            if (!send_line(client, { { "error", e.what() } })) running = false;
        }
    }

    ::close(client);
    ::close(server_fd);
    return 0;
}
