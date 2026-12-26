// Standalone, short-lived TURN interoperability test node. Only the metered
// endpoint is advertised. libjuice owns the actual TURN service and relay ports.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <conio.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <juice/juice.h>
#include "RelayMeter.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    constexpr int MaxAllocations = 8;
    constexpr std::size_t MaxClients = 32;
    constexpr auto FixtureLifetime = 15min;
    constexpr int MaxDatagram = 4096; // libjuice server.c BUFFER_SIZE

#ifdef _WIN32
    using Handle = SOCKET;
    using AddressLength = int;
    constexpr Handle Invalid = INVALID_SOCKET;
    struct Winsock
    {
        Winsock()
        {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
                throw std::runtime_error("WSAStartup failed");
        }
        ~Winsock() { WSACleanup(); }
    };
#else
    using Handle = int;
    using AddressLength = socklen_t;
    constexpr Handle Invalid = -1;
#endif

    // Nonblocking UDP can drop a datagram under pressure. Do not count it as
    // forwarded. A peer may also close its port while the relay is still active.
    bool TransientSocketError()
    {
#ifdef _WIN32
        const int error = WSAGetLastError();
        return error == WSAEWOULDBLOCK || error == WSAEINTR || error == WSAECONNRESET ||
               error == WSAEMSGSIZE || error == WSAENOBUFS;
#else
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ||
               errno == ECONNREFUSED || errno == EMSGSIZE || errno == ENOBUFS;
#endif
    }

    struct Socket
    {
        Handle Value = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

        Socket() = default;
        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;
        ~Socket()
        {
            if (Value != Invalid)
#ifdef _WIN32
                closesocket(Value);
#else
                close(Value);
#endif
        }

        void Bind(const sockaddr_in& address)
        {
            if (Value == Invalid || ::bind(Value, reinterpret_cast<const sockaddr*>(&address),
                                            sizeof(address)) != 0)
                throw std::runtime_error("UDP bind failed");
#ifdef _WIN32
            u_long nonblocking = 1;
            if (ioctlsocket(Value, FIONBIO, &nonblocking) != 0)
#else
            const int flags = fcntl(Value, F_GETFL);
            if (flags < 0 || fcntl(Value, F_SETFL, flags | O_NONBLOCK) != 0)
#endif
                throw std::runtime_error("Cannot enable nonblocking UDP");
        }

        std::uint16_t Port() const
        {
            sockaddr_in address{};
            AddressLength length = sizeof(address);
            if (getsockname(Value, reinterpret_cast<sockaddr*>(&address), &length) != 0 ||
                address.sin_port == 0)
                throw std::runtime_error("Cannot determine UDP port");
            return ntohs(address.sin_port);
        }
    };

    // Keep the control stream nonblocking even if the parent only wrote part of
    // a line. This also lets a forgotten fixture expire with all credentials.
    class Control
    {
    public:
        bool Stopped()
        {
            char input[128];
#ifdef _WIN32
            const HANDLE handle = GetStdHandle(STD_INPUT_HANDLE);
            if (!handle || handle == INVALID_HANDLE_VALUE)
                return true;
            const auto type = GetFileType(handle);
            if (type == FILE_TYPE_CHAR)
            {
                DWORD mode;
                if (!GetConsoleMode(handle, &mode)) // NUL
                    return true;
                while (_kbhit())
                {
                    const int key = _getch();
                    if (key == 26 || Consume(key == '\r' ? '\n' : static_cast<char>(key)))
                        return true;
                }
                return false;
            }
            DWORD available = sizeof(input);
            if (type == FILE_TYPE_PIPE)
            {
                if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr))
                {
                    if (GetLastError() == ERROR_BROKEN_PIPE)
                        return true;
                    throw std::runtime_error("Cannot inspect control pipe");
                }
                if (!available)
                    return false;
            }
            DWORD count = 0;
            if (!ReadFile(handle, input, std::min<DWORD>(available, sizeof(input)), &count, nullptr))
            {
                if (GetLastError() == ERROR_BROKEN_PIPE)
                    return true;
                throw std::runtime_error("Cannot read control stream");
            }
#else
            pollfd control{STDIN_FILENO, POLLIN, 0};
            const int ready = poll(&control, 1, 0);
            if (ready < 0 && errno != EINTR)
                throw std::runtime_error("Cannot poll control stream");
            if (ready <= 0)
                return false;
            const auto count = read(STDIN_FILENO, input, sizeof(input));
            if (count < 0)
            {
                if (errno == EINTR || errno == EAGAIN)
                    return false;
                throw std::runtime_error("Cannot read control stream");
            }
#endif
            for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i)
                if (Consume(input[i]))
                    return true;
            return count == 0;
        }

    private:
        bool Consume(char c)
        {
            if (c == '\n')
            {
                const bool stop = m_Line == "stop";
                m_Line.clear();
                return stop;
            }
            if (c != '\r' && m_Line.size() < 5)
                m_Line += c;
            return false;
        }
        std::string m_Line;
    };

    struct Client
    {
        Socket Upstream;
        sockaddr_in Address{};
        Clock::time_point AllocationUntil{};
        Clock::time_point RetainUntil{};
        std::array<std::uint8_t, 12> AuthTransaction{};
        bool AuthPending = false;
    };

    class Relay
    {
    public:
        explicit Relay(const sockaddr_in& bindAddress)
            : m_Server(bindAddress)
        {
            m_Listener.Bind(bindAddress);
            if (m_Server.sin_addr.s_addr == INADDR_ANY)
                m_Server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }

        int Run(std::uint16_t serverPort, Clock::time_point deadline)
        {
            Control control;
            m_Server.sin_port = htons(serverPort);
            std::cout << "READY " << m_Listener.Port() << std::endl;
            while (!control.Stopped())
            {
                const auto now = Clock::now();
                if (now >= deadline)
                {
                    std::cerr << "Test relay lifetime expired\n";
                    return 1;
                }
                m_Clients.erase(std::remove_if(m_Clients.begin(), m_Clients.end(),
                    [now](const auto& client) { return now >= client->RetainUntil; }), m_Clients.end());
                Poll();
            }
            return 0;
        }

        void PrintStats() const
        {
            std::cout << "STATS " << m_ToServer.DatagramBytes << ' ' << m_ToClients.DatagramBytes
                      << ' ' << m_ToServer.PayloadBytes << ' ' << m_ToClients.PayloadBytes
                      << ' ' << m_Allocations << ' ' << m_AuthFailures << std::endl;
        }

    private:
        Client* FindOrCreate(const sockaddr_in& source, std::uint16_t type)
        {
            for (const auto& client : m_Clients)
                if (client->Address.sin_addr.s_addr == source.sin_addr.s_addr &&
                    client->Address.sin_port == source.sin_port)
                    return client.get();

            constexpr std::uint16_t BindingRequest = 0x0001;
            if (m_Clients.size() >= MaxClients ||
                (type != BindingRequest && type != RelayMeter::AllocateRequest))
                return nullptr;

            // Each source needs a stable, different 5-tuple at the inner TURN
            // server. A connected socket also filters unrelated UDP responses.
            auto client = std::make_unique<Client>();
            client->Address = source;
            auto local = m_Server;
            local.sin_port = 0;
            client->Upstream.Bind(local);
            if (connect(client->Upstream.Value, reinterpret_cast<const sockaddr*>(&m_Server),
                        sizeof(m_Server)) != 0)
                throw std::runtime_error("Cannot connect upstream UDP socket");
            m_Clients.emplace_back(std::move(client));
            return m_Clients.back().get();
        }

        void Poll()
        {
            std::array<pollfd, MaxClients + 1> sockets{};
            sockets[0] = {m_Listener.Value, POLLIN, 0};
            for (std::size_t i = 0; i < m_Clients.size(); ++i)
                sockets[i + 1] = {m_Clients[i]->Upstream.Value, POLLIN, 0};
            const auto count = m_Clients.size() + 1;
#ifdef _WIN32
            const int ready = WSAPoll(sockets.data(), static_cast<ULONG>(count), 20);
#else
            const int ready = poll(sockets.data(), count, 20);
#endif
            if (ready < 0 && !TransientSocketError())
                throw std::runtime_error("UDP poll failed");
            if (ready <= 0)
                return;
            // Service existing upstreams first. New clients appear next poll.
            for (std::size_t i = count; i-- > 0; )
            {
                if (sockets[i].revents & (POLLNVAL | POLLHUP))
                    throw std::runtime_error("UDP socket closed unexpectedly");
                if (sockets[i].revents & (POLLIN | POLLERR))
                    Forward(sockets[i].fd, i ? m_Clients[i - 1].get() : nullptr);
            }
        }

        void Forward(Handle source, Client* upstream)
        {
            // Bound each batch so busy peers cannot starve shutdown or other clients.
            for (int batch = 0; batch < 32; ++batch)
            {
                std::uint8_t packet[MaxDatagram + 1];
                auto* bytes = reinterpret_cast<char*>(packet);
                sockaddr_in address{};
                AddressLength length = sizeof(address);
                const int size = static_cast<int>(upstream
                    ? recv(source, bytes, sizeof(packet), 0)
                    : recvfrom(source, bytes, sizeof(packet), 0,
                               reinterpret_cast<sockaddr*>(&address), &length));
                if (size < 0)
                {
                    if (TransientSocketError())
                        return;
                    throw std::runtime_error("UDP receive failed");
                }
                RelayMeter::Frame frame;
                if (size > MaxDatagram || !RelayMeter::Decode(packet, size, frame))
                    continue;

                const auto now = Clock::now();
                Client* client = upstream ? upstream : FindOrCreate(address, frame.Type);
                if (!client)
                    continue;
                if (upstream && (frame.Type == RelayMeter::AllocateSuccess ||
                                 frame.Type == RelayMeter::RefreshSuccess))
                {
                    client->AllocationUntil = now + std::chrono::seconds(frame.LifetimeSeconds);
                    client->RetainUntil = client->AllocationUntil + 10s;
                }

                if ((!upstream && frame.Type == RelayMeter::DataIndication) ||
                    (upstream && frame.Type == RelayMeter::SendIndication) ||
                    (frame.PayloadBytes && now >= client->AllocationUntil))
                    continue;

                // Do not recycle a source port while libjuice may still own
                // an allocation, even if its success reply was lost.
                const auto hold = !upstream && frame.HasIntegrity &&
                    (frame.Type == RelayMeter::AllocateRequest ||
                     frame.Type == RelayMeter::RefreshRequest) ? 610s : 30s;
                client->RetainUntil = std::max(client->RetainUntil, now + hold);
                const auto sent = upstream
                    ? sendto(m_Listener.Value, bytes, size, 0,
                             reinterpret_cast<const sockaddr*>(&client->Address), sizeof(client->Address))
                    : send(client->Upstream.Value, bytes, size, 0);
                if (sent < 0 && TransientSocketError())
                    continue;
                if (sent != size)
                    throw std::runtime_error("UDP forward failed");
                // The initial 401 challenge is normal. Only count a rejection
                // matching an Allocate transaction that included integrity.
                if (!upstream && frame.Type == RelayMeter::AllocateRequest && frame.HasIntegrity)
                {
                    std::copy_n(packet + 8, client->AuthTransaction.size(), client->AuthTransaction.begin());
                    client->AuthPending = true;
                }
                if (upstream && frame.Type == RelayMeter::AllocateSuccess)
                {
                    ++m_Allocations;
                    client->AuthPending = false;
                }
                if (upstream && frame.Type == RelayMeter::AllocateError && frame.ErrorCode == 401 &&
                    client->AuthPending &&
                    std::equal(client->AuthTransaction.begin(), client->AuthTransaction.end(), packet + 8))
                {
                    ++m_AuthFailures;
                    client->AuthPending = false;
                }
                auto& traffic = upstream ? m_ToClients : m_ToServer;
                traffic.DatagramBytes += size;
                traffic.PayloadBytes += frame.PayloadBytes;
            }
        }

        Socket m_Listener;
        sockaddr_in m_Server;
        std::vector<std::unique_ptr<Client>> m_Clients;
        RelayMeter::Traffic m_ToServer;
        RelayMeter::Traffic m_ToClients;
        std::uint64_t m_Allocations = 0;
        std::uint64_t m_AuthFailures = 0;
    };

    std::string Credential(const char* variable)
    {
#ifdef _WIN32
        char buffer[514];
        const auto length = GetEnvironmentVariableA(variable, buffer, sizeof(buffer));
        if (length && length < sizeof(buffer))
            return {buffer, length};
#else
        if (const char* value = std::getenv(variable))
        {
            const std::string_view credential(value);
            if (!credential.empty() && credential.size() <= 513)
                return std::string(credential);
        }
#endif
        throw std::runtime_error("Require temporary WE_TURN_USER and WE_TURN_PASSWORD (1-513 bytes)");
    }

    int Run(int argc, char** argv)
    {
        const char* bindAddress = "127.0.0.1";
        const char* external = nullptr;
        std::uint16_t port = 0;
        for (int i = 1; i < argc; i += 2)
        {
            if (i + 1 == argc)
                throw std::runtime_error("Missing option value");
            const std::string_view option(argv[i]);
            const char* value = argv[i + 1];
            if (option == "--bind")
                bindAddress = value;
            else if (option == "--external")
                external = value;
            else if (option == "--port")
            {
                const auto* end = value + std::char_traits<char>::length(value);
                const auto parsed = std::from_chars(value, end, port);
                if (parsed.ec != std::errc{} || parsed.ptr != end)
                    throw std::runtime_error("Invalid UDP port");
            }
            else
                throw std::runtime_error("Expected --bind, --port or --external");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        in_addr advertised{};
        if (inet_pton(AF_INET, bindAddress, &address.sin_addr) != 1 ||
            (external && (inet_pton(AF_INET, external, &advertised) != 1 ||
                          advertised.s_addr == INADDR_ANY)))
            throw std::runtime_error("Expected numeric IPv4 addresses");

        const auto username = Credential("WE_TURN_USER");
        const auto password = Credential("WE_TURN_PASSWORD");
        juice_server_credentials_t credentials{username.c_str(), password.c_str(), MaxAllocations};
        juice_server_config_t config{};
        config.credentials = &credentials;
        config.credentials_count = 1;
        config.max_allocations = MaxAllocations;
        config.max_peers = 16;
        config.bind_address = bindAddress;
        config.external_address = external;
        config.realm = "worldengine.test";

        // Scope credentials to the lifetime of the entire server. No outstanding
        // allocation can outlive its credential, even on timeout or EOF.
        Relay relay(address);
        const auto deadline = Clock::now() + FixtureLifetime;
        juice_set_log_level(JUICE_LOG_LEVEL_NONE);
        std::unique_ptr<juice_server_t, decltype(&juice_server_destroy)> server(
            juice_server_create(&config), &juice_server_destroy);
        const auto serverPort = server ? juice_server_get_port(server.get()) : 0;
        if (!serverPort)
            throw std::runtime_error("Cannot start libjuice TURN server");
        const int status = relay.Run(serverPort, deadline);
        server.reset();
        relay.PrintStats();
        return status;
    }
}

int main(int argc, char** argv)
{
    try
    {
#ifdef _WIN32
        Winsock winsock;
#endif
        return Run(argc, argv);
    }
    catch (const std::exception& error)
    {
        std::cerr << "WorldNetRelay: " << error.what() << '\n';
        return 1;
    }
}
