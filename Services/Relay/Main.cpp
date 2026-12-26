#include "ServerAdapter.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <conio.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace
{
    volatile std::sig_atomic_t RequestedDrain = 0;
    volatile std::sig_atomic_t RequestedHealth = 0;
    std::atomic<bool> WorkerFailed{false};

    void OnDrain(int) { RequestedDrain = 1; }
    void OnHealth(int) { RequestedHealth = 1; }

    void OnLog(juice_log_level_t level, const char*)
    {
        // Never print dependency messages. They may contain client addresses
        // and usernames, including values controlled by unauthenticated peers.
        if (level == JUICE_LOG_LEVEL_FATAL)
            WorkerFailed = true;
    }

    struct Options
    {
        const char* Bind = "127.0.0.1";
        const char* External = nullptr;
        uint32_t LocalIp = 0, ExternalIp = 0;
        uint32_t Rate = 4194304, Ttl = 900, Grace = 10;
        int Capacity = 32, Quota = 2, Peers = 16;
        uint16_t Port = 3478, First = 49152, Last = 49215;
        bool Network = false, NoStdin = false;
    };

    bool Number(std::string_view value, uint32_t low, uint32_t high, uint32_t& out)
    {
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, out);
        return parsed.ec == std::errc{} && parsed.ptr == end && out >= low && out <= high;
    }

    uint32_t Address(const char* text)
    {
        in_addr ip{};
        if (inet_pton(AF_INET, text, &ip) != 1)
            throw std::runtime_error("Expected a numeric IPv4 address");
        const uint32_t host = ntohl(ip.s_addr);
        if ((host >> 24) == 0 || (host >> 24) >= 224 || (host >> 16) == 0xa9fe)
            throw std::runtime_error("Expected a concrete unicast address");
        return ip.s_addr;
    }

    Options Parse(int argc, char** argv)
    {
        Options options;
        std::set<std::string_view> supplied;
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view key = argv[i];
            if (!supplied.insert(key).second)
                throw std::runtime_error("Repeated argument");
            if (key == "--allow-network" || key == "--no-stdin")
            {
                if (key == "--no-stdin")
                    options.NoStdin = true;
                continue;
            }
            if (++i >= argc)
                throw std::runtime_error("Missing argument");
            auto number = [&](uint32_t min, uint32_t max)
            {
                uint32_t value = 0;
                if (!Number(argv[i], min, max, value))
                    throw std::runtime_error("Invalid numeric option");
                return value;
            };
            if (key == "--bind") options.Bind = argv[i];
            else if (key == "--external") options.External = argv[i];
            else if (key == "--port") options.Port = static_cast<uint16_t>(number(0, 65535));
            else if (key == "--relay-min") options.First = static_cast<uint16_t>(number(1024, 65535));
            else if (key == "--relay-max") options.Last = static_cast<uint16_t>(number(1024, 65535));
            else if (key == "--max-allocations") options.Capacity = static_cast<int>(number(1, WE_RELAY_CAPACITY));
            else if (key == "--max-peers") options.Peers = static_cast<int>(number(1, 64));
            else if (key == "--quota") options.Quota = static_cast<int>(number(1, WE_RELAY_CAPACITY));
            else if (key == "--rate") options.Rate = number(4096, 1073741824);
            else if (key == "--ttl") options.Ttl = number(1, 86400);
            else if (key == "--drain-seconds") options.Grace = number(0, 3600);
            else throw std::runtime_error("Unknown option. Try --help");
        }
        if (!options.External)
            options.External = options.Bind;
        options.LocalIp = Address(options.Bind);
        options.ExternalIp = Address(options.External);
        options.Network = (ntohl(options.LocalIp) >> 24) != 127;
        if (options.Network != ((ntohl(options.ExternalIp) >> 24) != 127))
            throw std::runtime_error("Bind and advertised addresses must have the same network scope");
        if (options.Network)
        {
            for (const char* required : {"--allow-network", "--external", "--port", "--relay-min",
                                         "--relay-max", "--max-allocations", "--quota", "--rate", "--ttl"})
                if (!supplied.count(required))
                    throw std::runtime_error("Network binding requires explicit opt-in and limits. See --help");
            if (options.Port < 1024)
                throw std::runtime_error("Specify a fixed non-privileged UDP port");
        }
        if (options.Quota > options.Capacity || options.Last - options.First + 1 < options.Capacity ||
            (options.Port >= options.First && options.Port <= options.Last))
            throw std::runtime_error("Inconsistent quota, capacity or UDP port range");
        return options;
    }

    bool ValidCredentials(std::string_view user, std::string_view password, bool network)
    {
        constexpr auto alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-";
        return !user.empty() && user.size() <= 64 && user.find_first_not_of(alphabet) == user.npos &&
               password.size() >= (network ? 24u : 1u) && password.size() <= 128 &&
               std::all_of(password.begin(), password.end(), [](char c) { return c >= '!' && c <= '~'; });
    }

    std::string Secret(const char* name)
    {
        const char* path = std::getenv((std::string(name) + "_FILE").c_str());
        const char* value = std::getenv(name);
        if (path && !value)
        {
            std::ifstream input(path, std::ios::binary);
            char data[131];
            input.read(data, sizeof(data));
            if (!input.eof() || input.bad())
                throw std::runtime_error("Cannot read bounded credential file");
            std::string result(data, static_cast<size_t>(input.gcount()));
            if (!result.empty() && result.back() == '\n') result.pop_back();
            if (!result.empty() && result.back() == '\r') result.pop_back();
            return result;
        }
        if (value && !path)
            return value;
        throw std::runtime_error("Set WE_TURN_USER and WE_TURN_PASSWORD or their _FILE variants");
    }

    // A partial command must never block expiry, signal handling or shutdown.
    // Return -1 if idle and 0 on EOF. Terminal input is for non-secret commands.
    int ReadControl(char* data, int size)
    {
#ifdef _WIN32
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        if (!input || input == INVALID_HANDLE_VALUE)
            return 0;
        const DWORD kind = GetFileType(input);
        if (kind == FILE_TYPE_CHAR)
        {
            DWORD mode;
            if (!GetConsoleMode(input, &mode)) return 0;
            if (!_kbhit()) return -1;
            const int c = _getch();
            data[0] = c == '\r' ? '\n' : static_cast<char>(c);
            return 1;
        }
        DWORD count = 0;
        if (kind == FILE_TYPE_PIPE)
        {
            if (!PeekNamedPipe(input, nullptr, 0, nullptr, &count, nullptr)) return 0;
            if (!count) return -1;
            size = static_cast<int>(std::min<DWORD>(count, static_cast<DWORD>(size)));
        }
        if (!ReadFile(input, data, static_cast<DWORD>(size), &count, nullptr)) return 0;
        return static_cast<int>(count);
#else
        pollfd monitor{STDIN_FILENO, POLLIN, 0};
        const int ready = poll(&monitor, 1, 0);
        if (ready == 0 || (ready < 0 && errno == EINTR)) return -1;
        if (ready < 0) return 0;
        const auto count = read(STDIN_FILENO, data, static_cast<size_t>(size));
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) return -1;
        return count > 0 ? static_cast<int>(count) : 0;
#endif
    }

    void Print(std::string_view event, const we_relay_status& status)
    {
        std::cout << event << " active=" << status.active << " grants=" << status.grants
                  << " remaining_ms=" << status.remaining_ms << " udp_in=" << status.udp_in
                  << " udp_out=" << status.udp_out << " forwarded=" << status.forwarded
                  << " delivered=" << status.delivered << " auth_denied=" << status.auth_denied
                  << " quota_denied=" << status.quota_denied << " policy_denied=" << status.policy_denied
                  << " rate_denied=" << status.rate_denied << " drain_denied=" << status.drain_denied
                  << std::endl;
    }

    bool Grant(juice_server_t* server, const Options& options, std::string_view line)
    {
        const auto first = line.find(' ');
        if (first == line.npos) return false;
        const auto second = line.find(' ', first + 1);
        if (second == line.npos) return false;
        uint32_t quota = 0;
        const std::string user(line.substr(first + 1, second - first - 1));
        const std::string password(line.substr(second + 1));
        if (!Number(line.substr(0, first), 1, options.Quota, quota) ||
            !ValidCredentials(user, password, options.Network))
            return false;
        juice_server_credentials_t entry{user.c_str(), password.c_str(), static_cast<int>(quota)};
        return we_relay_grant(server, &entry) == 0;
    }

    int Run(const Options& options)
    {
        const auto user = Secret("WE_TURN_USER");
        const auto password = Secret("WE_TURN_PASSWORD");
        if (!ValidCredentials(user, password, options.Network))
            throw std::runtime_error("Invalid credential format or length");
        juice_server_credentials_t entry{user.c_str(), password.c_str(), options.Quota};
        juice_server_config_t config{};
        config.credentials = &entry;
        config.credentials_count = 1;
        config.max_allocations = options.Capacity;
        config.max_peers = options.Peers;
        config.bind_address = options.Bind;
        config.external_address = options.External;
        config.port = options.Port;
        config.relay_port_range_begin = options.First;
        config.relay_port_range_end = options.Last;
        config.realm = "worldengine";

        juice_set_log_handler(OnLog);
        juice_set_log_level(JUICE_LOG_LEVEL_FATAL);
        std::signal(SIGTERM, OnDrain);
        std::signal(SIGINT, OnDrain);
#ifndef _WIN32
        std::signal(SIGUSR1, OnHealth);
        std::signal(SIGPIPE, SIG_IGN);
#endif
        std::unique_ptr<juice_server_t, decltype(&we_relay_close)> server(
            we_relay_open(&config, options.LocalIp, options.ExternalIp, options.Rate, options.Ttl * 1000),
            &we_relay_close);
        if (!server || !we_relay_port(server.get()))
            throw std::runtime_error("Cannot start TURN listener");
        std::cout << "READY " << we_relay_port(server.get()) << std::endl;

        const auto drain = [&]() { we_relay_drain(server.get(), options.Grace * 1000); };
        const auto health = [&]()
        {
            const auto status = we_relay_snapshot(server.get());
            Print(status.failed || WorkerFailed || !status.remaining_ms ? "HEALTH unavailable" :
                  status.draining ? "HEALTH draining" : "HEALTH ready", status);
        };
        std::string line;
        bool malformed = false;
        const char* reason = "STOPPED stop";
        while (std::cout)
        {
            if (RequestedDrain)
            {
                RequestedDrain = 0;
                drain();
            }
            if (RequestedHealth)
            {
                RequestedHealth = 0;
                health();
            }
            const auto status = we_relay_snapshot(server.get());
            if (status.failed || WorkerFailed)
                throw std::runtime_error("TURN worker failed");
            if (!status.remaining_ms || (status.draining && !status.active))
            {
                reason = status.draining ? "STOPPED drained" : "STOPPED expired";
                break;
            }
            char input[256];
            const int count = options.NoStdin ? -1 : ReadControl(input, sizeof(input));
            if (count == 0)
            {
                reason = "STOPPED eof";
                break;
            }
            if (count < 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            bool stop = false;
            for (int i = 0; i < count; ++i)
            {
                if (input[i] != '\n')
                {
                    if (line.size() < 255) line.push_back(input[i]);
                    else malformed = true;
                    continue;
                }
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (malformed) std::cout << "REJECTED malformed" << std::endl;
                else if (line == "stop") { stop = true; break; }
                else if (line == "health") health();
                else if (line == "drain")
                {
                    drain();
                    std::cout << "DRAINING" << std::endl;
                }
                else if (line.compare(0, 6, "grant ") == 0)
                {
                    const bool ok = Grant(server.get(), options, std::string_view(line).substr(6));
                    std::cout << (ok ? "GRANTED" : "REJECTED grant") << std::endl;
                }
                else std::cout << "REJECTED command" << std::endl;
                line.clear();
                malformed = false;
            }
            if (stop) break;
        }
        we_relay_drain(server.get(), 0);
        const auto status = we_relay_snapshot(server.get());
        server.reset();
        Print(reason, status);
        return 0;
    }
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--help")
    {
        std::cout << "WorldRelay [--bind IPv4] [--external IPv4] [--port UDP] [--no-stdin]\n"
                     "  [--relay-min N --relay-max N] [--max-allocations N --max-peers N]\n"
                     "  [--quota N --rate bytes_per_second --ttl seconds --drain-seconds seconds]\n"
                     "Network binds require --allow-network, --external, --port, both range limits,\n"
                     "--max-allocations, --quota, --rate and --ttl. See README for secret injection.\n";
        return 0;
    }
    try
    {
        return Run(Parse(argc, argv));
    }
    catch (const std::exception& error)
    {
        std::cerr << "WorldRelay: " << error.what() << '\n';
        return 1;
    }
}
