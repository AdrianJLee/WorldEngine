#include "World/Network/ServiceClient.h"
#include "World/Network/OnlineProvider.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

namespace World::Network
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        using Json = Wui::JsonValue;
        constexpr size_t MaxOperations = 16;
        constexpr size_t MaxQueue = 32;
        constexpr size_t QueueBytes = 2 * 1024 * 1024;
        constexpr DWORD ChunkBytes = 16384;
        constexpr size_t MaxBody = 1024 * 1024;
        constexpr uint32_t MaxDownload = 64 * 1024 * 1024;
        struct Operation;
        using Operations = std::unordered_map<NetOperation, std::shared_ptr<Operation>>;
        struct Provider
        {
            OnlineProviderV1 Api;
            const DynamicLibrary* Owner;
            // Each operation is removed from this index before its client dies.
            // Only manager destruction needs to detach work across clients.
            std::unordered_map<NetOperation, Operations*> Pending;
            bool Ready;
            void (*Destroy)(void*) = nullptr;
            void Retire() noexcept
            {
                auto cleanup=Destroy;
                Destroy=nullptr;
                Ready=false;
                if(cleanup)
                    try { cleanup(Api.Context); }
                    catch (...) { /* Always drain the remaining SDKs before unloading. */ }
            }
        };
        using ProviderRef = std::shared_ptr<Provider>;
        constexpr size_t MaxProviders = 16;
        // Same owner-thread contract as GameApp and the native module hooks.
        std::unordered_map<std::string, ProviderRef> Providers;
        thread_local ProviderModules::Scope* CurrentScope = nullptr;

        bool SessionInUse()
        {
            auto& session = NetSession::Get();
            return session.GetRole() != Role::Offline || session.CanResume();
        }

        HMODULE ImageOf(const void* entry)
        {
            HMODULE image = nullptr;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<const char*>(entry), &image);
            return image;
        }

        uint32_t RequiredCapability(std::string_view method)
        {
            if (method == "Capabilities" || method == "Poll") return ~0u;
            if (method == "Guest") return Identity;
            if (method == "Invite") return Invitations;
            if (method == "FindMatch" || method == "Cancel") return Matchmaking;
            if (method == "Signal") return Signaling;
            if (method == "JoinRoom" || method == "CreateRoom" || method == "SetReady" ||
                method == "Kick" || method == "ListRooms" || method == "Leave") return Rooms;
            return 0;
        }

        struct Endpoint
        {
            std::string Host;
            std::string Path = "/";
            ServiceKind Kind = ServiceKind::Http;
            uint16_t Port = 0;
            bool Secure = false;
            uint32_t Timeout = 10000;
            uint32_t Limit = 65536;
            uint32_t DownloadLimit = 1048576;
            uint32_t Concurrency = 4;
            uint32_t Retries = 0;
        };
        using Policy = std::unordered_map<std::string, Endpoint>;

        bool Name(std::string_view s)
        {
            return !s.empty() && s.size() <= 64 &&
                s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
        }

        bool ValidPath(std::string_view path)
        {
            if (path.empty() || path.size() > 2048 || path.front() != '/' ||
                path.find_first_of("#\\") != path.npos) return false;
            const auto part = path.substr(0, path.find('?'));
            if (part.find("//") != part.npos || part.find("/.") != part.npos ||
                part.find('%') != part.npos || part.find(':') != part.npos) return false;
            return std::all_of(path.begin(), path.end(), [](unsigned char c) { return c > 32 && c < 127; });
        }

        // Bound nesting before calling the engine's recursive JSON reader. Policies
        // and Online payloads are objects and cannot contain raw control characters.
        bool ObjectText(std::string_view text)
        {
            const auto first = text.find_first_not_of(" \t\r\n");
            if (first == text.npos || text[first] != '{') return false;
            int depth = 0;
            bool quoted = false, escaped = false;
            for (unsigned char c : text)
            {
                if (quoted)
                {
                    if (c < 32) return false;
                    if (escaped) escaped = false;
                    else if (c == '\\') escaped = true;
                    else if (c == '"') quoted = false;
                }
                else if (c == '"') quoted = true;
                else if (c == '{' || c == '[') { if (++depth > 16) return false; }
                else if (c == '}' || c == ']') { if (--depth < 0) return false; }
            }
            return !depth && !quoted;
        }

        bool Integer(const Json& object, const char* key, uint32_t& out, uint32_t min, uint32_t max)
        {
            const auto* value = object.Find(key);
            if (!value) return true;
            const double n = value->AsNumber(-1.0);
            if (!(n >= min && n <= max) || std::floor(n) != n) return false;
            out = static_cast<uint32_t>(n);
            return true;
        }

        bool ReadEndpoint(const Json& value, Endpoint& ep)
        {
            const auto* protocol = value.Find("protocol");
            const auto* host = value.Find("host");
            if (!protocol || !host) return false;
            const std::string p = protocol->AsString();
            ep.Host = host->AsString();
            if (ep.Host.empty() || ep.Host.size() > 253 ||
                ep.Host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.:-") != std::string::npos) return false;
            if (p == "ws" || p == "wss") ep.Kind = ServiceKind::WebSocket;
            else if (p == "tcp") ep.Kind = ServiceKind::Stream;
            else if (p == "udp") ep.Kind = ServiceKind::Datagram;
            else if (p != "https" && p != "http") return false;
            ep.Secure = p == "https" || p == "wss";
            const auto* insecure = value.Find("allowInsecure");
            if (!ep.Secure && (!insecure || !insecure->AsBool())) return false;
            if (const auto* path = value.Find("path")) ep.Path = path->AsString();
            if (!ValidPath(ep.Path) || ep.Path.find('?') != std::string::npos) return false;
            uint32_t port = ep.Secure ? 443 : 80;
            if ((ep.Kind == ServiceKind::Stream || ep.Kind == ServiceKind::Datagram) && !value.Find("port")) return false;
            if (!Integer(value, "port", port, 1, 65535)) return false;
            ep.Port = static_cast<uint16_t>(port);
            const uint32_t limit = ep.Kind == ServiceKind::Datagram ? 65507 : static_cast<uint32_t>(MaxBody);
            ep.Limit = std::min(ep.Limit, limit);
            return Integer(value, "maxBytes", ep.Limit, 1, limit) &&
                Integer(value, "maxDownloadBytes", ep.DownloadLimit, 1, MaxDownload) &&
                Integer(value, "timeoutMs", ep.Timeout, 50, 120000) &&
                Integer(value, "concurrency", ep.Concurrency, 1, MaxOperations) &&
                Integer(value, "reconnects", ep.Retries, 0, 3);
        }

        Policy LoadPolicy()
        {
            std::ifstream file(Paths::ProjectFile("network.services.json"), std::ios::binary);
            if (!file) return {};
            std::string text(65537, '\0');
            file.read(text.data(), static_cast<std::streamsize>(text.size()));
            if (file.bad() || file.gcount() > 65536) return {};
            text.resize(static_cast<size_t>(file.gcount()));
            if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
            if (!ObjectText(text)) return {};
            std::string error;
            auto doc = Json::Parse(text, &error);
            if (!doc || doc->Object.size() != 1) return {};
            const auto* entries = doc->Find("services");
            if (!entries || entries->type != Json::Type::Object || entries->Object.size() > 64) return {};
            Policy result;
            for (const auto& entry : entries->Object)
            {
                Endpoint ep;
                if (!Name(entry.first) || !ReadEndpoint(entry.second, ep)) return {};
                const auto& fields = entry.second.Object;
                for (auto it = fields.begin(); it != fields.end(); ++it)
                    if (std::any_of(fields.begin(), it, [&](const auto& v) { return v.first == it->first; })) return {};
                if (!result.emplace(entry.first, std::move(ep)).second) return {};
            }
            return result;
        }

        bool HeadersAllowed(std::string_view lines)
        {
            if (lines.size() > 4096) return false;
            while (!lines.empty())
            {
                const auto end = lines.find("\r\n");
                const auto line = lines.substr(0, end);
                const auto colon = line.find(':');
                if (!colon || colon == line.npos ||
                    !std::all_of(line.begin(), line.end(), [](unsigned char c) { return c >= 32 && c < 127; })) return false;
                auto key = line.substr(0, colon);
                if (!Name(key) || (key != "Accept" && key != "Content-Type" && key != "Authorization" &&
                    key != "If-None-Match" && key != "Range" && key.substr(0, 2) != "X-")) return false;
                if (end == lines.npos) break;
                lines.remove_prefix(end + 2);
            }
            return true;
        }

        struct Frame
        {
            std::string Bytes;
            bool Binary = false;
        };

        struct Notification
        {
            ServiceEvent View{};
            std::string Payload;
        };

        enum class Stop : uint8_t { Running, Cancel, Close };

        struct Operation
        {
            ProviderRef Provider;
            Endpoint Ep;
            NetOperation Id = 0;
            std::string Name, Path, Method, Headers, Body;
            bool StreamResponse = false, Binary = false, Online = false;
            ServiceReceiver Receiver = nullptr;
            void* Context = nullptr;
            Clock::time_point Start = Clock::now(), Deadline;
            uint64_t Sent = 0, Received = 0;
            uint32_t Status = 0;
            std::atomic<Stop> Stopping{Stop::Running};
            std::thread Worker;
            std::mutex Mutex;
            std::condition_variable Space;
            std::deque<Frame> Out;
            std::deque<Notification> Events;
            size_t OutBytes = 0, InBytes = 0;
            bool Finished = false;

            ServiceError Check() const
            {
                if (Stopping.load() != Stop::Running) return ServiceError::Cancelled;
                return Clock::now() >= Deadline ? ServiceError::Timeout : ServiceError::None;
            }
            void Touch() { Deadline = Clock::now() + std::chrono::milliseconds(Ep.Timeout); }
            bool Pop(Frame& message)
            {
                std::lock_guard<std::mutex> lock(Mutex);
                if (Out.empty()) return false;
                message = std::move(Out.front());
                Out.pop_front();
                OutBytes -= message.Bytes.size();
                return true;
            }

            void PushLocked(ServiceNotice notice, std::string payload, bool binary, ServiceError error)
            {
                auto state = OperationState::Pending;
                if (notice == ServiceNotice::Finished)
                    state = error == ServiceError::None ? OperationState::Succeeded :
                            error == ServiceError::Cancelled ? OperationState::Cancelled : OperationState::Failed;
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - Start).count();
                InBytes += payload.size();
                Events.push_back({{Id, nullptr, Sent, Received, static_cast<uint32_t>(payload.size()),
                    static_cast<uint32_t>(elapsed), Status, notice, error, state, binary}, std::move(payload)});
            }

            ServiceError Emit(ServiceNotice notice, std::string bytes = {}, bool binary = false)
            {
                std::unique_lock<std::mutex> lock(Mutex);
                if (notice == ServiceNotice::Progress && !Events.empty() &&
                    Events.back().View.Notice == notice) Events.pop_back();
                // Slow consumers throttle the producer. Bound both empty frames and bytes.
                if (!Space.wait_until(lock, Deadline, [&] {
                    return Stopping.load() != Stop::Running || (Events.size() < MaxQueue && InBytes + bytes.size() <= QueueBytes);
                })) return ServiceError::Backpressure;
                if (auto e = Check(); e != ServiceError::None) return e;
                PushLocked(notice, std::move(bytes), binary, ServiceError::None);
                return ServiceError::None;
            }
        };

        ServiceError HttpError(DWORD code)
        {
            switch (code)
            {
                case ERROR_WINHTTP_TIMEOUT: return ServiceError::Timeout;
                case ERROR_WINHTTP_CANNOT_CONNECT: return ServiceError::Connect;
                case ERROR_WINHTTP_NAME_NOT_RESOLVED: return ServiceError::Resolve;
                case ERROR_WINHTTP_SECURE_FAILURE:
                case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
                case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
                case ERROR_WINHTTP_SECURE_INVALID_CA:
                case ERROR_WINHTTP_SECURE_INVALID_CERT: return ServiceError::Certificate;
                case ERROR_WINHTTP_CONNECTION_ERROR:
                case ERROR_WINHTTP_OPERATION_CANCELLED: return ServiceError::Disconnected;
                default: return ServiceError::Protocol;
            }
        }

        struct InternetHandle
        {
            HINTERNET Value = nullptr;
            ~InternetHandle() { if (Value) WinHttpCloseHandle(Value); }
        };

        // Exactly one outstanding read and (for websockets) one outstanding
        // write. Keep all buffers and the callback context until HANDLE_CLOSING.
        struct AsyncHandle
        {
            HINTERNET Value = nullptr;
            std::mutex Mutex;
            std::condition_variable Changed;
            DWORD Ready = 0, Error = 0, Read = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE Type{};
            bool Socket = false;
            std::array<char, ChunkBytes> Buffer{};
            Frame Sending;

            ~AsyncHandle()
            {
                if (!Value || !WinHttpCloseHandle(Value)) return;
                std::unique_lock<std::mutex> lock(Mutex);
                Changed.wait(lock, [&] { return Ready & WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING; });
            }

            static void CALLBACK Callback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length)
            {
                if (!context || status == WINHTTP_CALLBACK_STATUS_HANDLE_CREATED) return;
                auto& io = *reinterpret_cast<AsyncHandle*>(context);
                std::lock_guard<std::mutex> lock(io.Mutex);
                if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)
                    io.Error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
                else if (status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE)
                {
                    if (io.Socket)
                    {
                        const auto& ws = *static_cast<WINHTTP_WEB_SOCKET_STATUS*>(info);
                        io.Read = ws.dwBytesTransferred;
                        io.Type = ws.eBufferType;
                    }
                    else io.Read = length;
                }
                io.Ready |= status;
                io.Changed.notify_one();
            }

            ServiceError Wait(Operation& op, DWORD status)
            {
                std::unique_lock<std::mutex> lock(Mutex);
                for (;;)
                {
                    if (auto e = op.Check(); e != ServiceError::None) return e;
                    if (Error) return HttpError(Error);
                    if (Ready & status)
                    {
                        Ready &= ~status;
                        return ServiceError::None;
                    }
                    Changed.wait_for(lock, 10ms);
                }
            }
        };

        std::wstring Wide(const std::string& value)
        {
            // Policy, target and header validation limit these fields to ASCII.
            return std::wstring(value.begin(), value.end());
        }

        ServiceError WebSocketLoop(Operation& op, AsyncHandle& io)
        {
            op.Touch();
            if (auto e = op.Emit(ServiceNotice::Open); e != ServiceError::None) return e;
            bool reading = false, writing = false;
            std::string message;
            // Only a caller-supplied subscription may be replayed after reconnect.
            bool subscribe = !op.Body.empty();
            for (;;)
            {
                if (op.Stopping.load() == Stop::Close)
                {
                    if (!writing && WinHttpWebSocketShutdown(io.Value, 1000, nullptr, 0) == ERROR_SUCCESS)
                    {
                        std::unique_lock<std::mutex> lock(io.Mutex);
                        io.Changed.wait_for(lock, 200ms, [&] {
                            return io.Error || (io.Ready & WINHTTP_CALLBACK_STATUS_SHUTDOWN_COMPLETE);
                        });
                    }
                    return ServiceError::None;
                }
                if (auto e = op.Check(); e != ServiceError::None) return e;
                if (!writing && (subscribe || op.Pop(io.Sending)))
                {
                    if (subscribe)
                    {
                        io.Sending = {op.Body, op.Binary};
                        subscribe = false;
                    }
                    const auto type = io.Sending.Binary ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE :
                                                         WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
                    const auto rc = WinHttpWebSocketSend(io.Value, type, io.Sending.Bytes.data(),
                        static_cast<DWORD>(io.Sending.Bytes.size()));
                    if (rc) return HttpError(rc);
                    writing = true;
                }
                if (!reading)
                {
                    const auto rc = WinHttpWebSocketReceive(io.Value, io.Buffer.data(), ChunkBytes, nullptr, nullptr);
                    if (rc) return HttpError(rc);
                    reading = true;
                }
                std::unique_lock<std::mutex> lock(io.Mutex);
                constexpr DWORD completed = WINHTTP_CALLBACK_STATUS_READ_COMPLETE | WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE;
                if (!io.Changed.wait_for(lock, 10ms, [&] { return io.Error || (io.Ready & completed); })) continue;
                if (io.Error) return HttpError(io.Error);
                if (io.Ready & WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE)
                {
                    io.Ready &= ~WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE;
                    op.Sent += io.Sending.Bytes.size();
                    writing = false;
                }
                if (!(io.Ready & WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) continue;
                io.Ready &= ~WINHTTP_CALLBACK_STATUS_READ_COMPLETE;
                reading = false;
                lock.unlock();
                if (io.Type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return ServiceError::Disconnected;
                if (message.size() + io.Read > op.Ep.Limit) return ServiceError::TooLarge;
                message.append(io.Buffer.data(), io.Read);
                op.Received += io.Read;
                if (io.Type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE ||
                    io.Type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) continue;
                op.Touch();
                const bool binary = io.Type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
                if (auto e = op.Emit(ServiceNotice::Message, std::move(message), binary); e != ServiceError::None) return e;
                message.clear();
            }
        }

        ServiceError Http(Operation& op, std::string& response)
        {
            const bool ws = op.Ep.Kind == ServiceKind::WebSocket;
            InternetHandle session{WinHttpOpen(L"WorldEngine/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC)};
            if (!session.Value) return HttpError(GetLastError());
            if (WinHttpSetStatusCallback(session.Value, AsyncHandle::Callback,
                    WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES |
                    WINHTTP_CALLBACK_STATUS_SHUTDOWN_COMPLETE, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
                return ServiceError::Internal;
            const int timeout = static_cast<int>(op.Ep.Timeout);
            if (!WinHttpSetTimeouts(session.Value, timeout, timeout, timeout, timeout)) return ServiceError::Internal;
            InternetHandle connection{WinHttpConnect(session.Value, Wide(op.Ep.Host).c_str(), op.Ep.Port, 0)};
            if (!connection.Value) return HttpError(GetLastError());
            const auto headers = Wide(op.Headers);
            AsyncHandle request;
            InternetHandle raw{WinHttpOpenRequest(connection.Value, Wide(op.Method).c_str(), Wide(op.Path).c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, op.Ep.Secure ? WINHTTP_FLAG_SECURE : 0)};
            if (!raw.Value) return HttpError(GetLastError());
            DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&request);
            if (!WinHttpSetOption(raw.Value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) return ServiceError::Internal;
            request.Value = raw.Value;
            raw.Value = nullptr;
            DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
            if (!WinHttpSetOption(request.Value, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable))) return ServiceError::Internal;
            if (ws && !WinHttpSetOption(request.Value, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
                return HttpError(GetLastError());
            const DWORD size = ws ? 0 : static_cast<DWORD>(op.Body.size());
            if (!WinHttpSendRequest(request.Value, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                    static_cast<DWORD>(headers.size()), size ? op.Body.data() : WINHTTP_NO_REQUEST_DATA, size, size, context))
                return HttpError(GetLastError());
            if (auto e = request.Wait(op, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE); e != ServiceError::None) return e;
            op.Sent += size;
            if (!WinHttpReceiveResponse(request.Value, nullptr)) return HttpError(GetLastError());
            if (auto e = request.Wait(op, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE); e != ServiceError::None) return e;
            DWORD length = sizeof(op.Status);
            if (!WinHttpQueryHeaders(request.Value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    nullptr, &op.Status, &length, nullptr)) return ServiceError::Protocol;
            if (ws)
            {
                if (op.Status != 101) return ServiceError::HttpStatus;
                AsyncHandle socket;
                socket.Socket = true;
                socket.Value = WinHttpWebSocketCompleteUpgrade(request.Value, reinterpret_cast<DWORD_PTR>(&socket));
                if (!socket.Value) return HttpError(GetLastError());
                // The HTTP upgrade request is not yet a WebSocket. Some Windows
                // versions reject this option on it. Leave the OS heartbeat in
                // place if the upgraded socket cannot change its interval.
                DWORD heartbeat = WINHTTP_WEB_SOCKET_MIN_KEEPALIVE_VALUE;
                WinHttpSetOption(socket.Value, WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL, &heartbeat, sizeof(heartbeat));
                return WebSocketLoop(op, socket);
            }

            const uint32_t limit = op.StreamResponse ? op.Ep.DownloadLimit : op.Ep.Limit;
            DWORD expected = 0;
            length = sizeof(expected);
            const bool hasLength = op.Method != "HEAD" && op.Status != 304 && op.Status != 204 &&
                WinHttpQueryHeaders(request.Value, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                    nullptr, &expected, &length, nullptr);
            if (hasLength && expected > limit) return ServiceError::TooLarge;
            for (;;)
            {
                if (!WinHttpReadData(request.Value, request.Buffer.data(), ChunkBytes, nullptr)) return HttpError(GetLastError());
                if (auto e = request.Wait(op, WINHTTP_CALLBACK_STATUS_READ_COMPLETE); e != ServiceError::None) return e;
                if (!request.Read) break;
                if (op.Received + request.Read > limit) return ServiceError::TooLarge;
                op.Received += request.Read;
                if (op.StreamResponse)
                {
                    if (auto e = op.Emit(ServiceNotice::Chunk, std::string(request.Buffer.data(), request.Read), true);
                        e != ServiceError::None) return e;
                }
                else
                {
                    response.append(request.Buffer.data(), request.Read);
                    if (auto e = op.Emit(ServiceNotice::Progress); e != ServiceError::None) return e;
                }
            }
            if (hasLength && op.Received != expected) return ServiceError::Disconnected;
            return op.Status >= 200 && op.Status < 300 ? ServiceError::None : ServiceError::HttpStatus;
        }

        ServiceError RunHttp(Operation& op, std::string& result)
        {
            for (uint32_t attempt = 0;; ++attempt)
            {
                const auto error = Http(op, result);
                if (op.Ep.Kind != ServiceKind::WebSocket || attempt >= op.Ep.Retries ||
                    (error != ServiceError::Disconnected && error != ServiceError::Connect && error != ServiceError::Timeout))
                    return error;
                op.Touch();
                if (auto e = op.Emit(ServiceNotice::Reconnecting); e != ServiceError::None) return e;
                const auto next = Clock::now() + 100ms * (1 << attempt);
                while (Clock::now() < next)
                {
                    if (op.Stopping.load() != Stop::Running) return ServiceError::Cancelled;
                    std::this_thread::sleep_for(10ms);
                }
                op.Touch();
                op.Status = 0;
            }
        }

        struct SocketRuntime
        {
            WSADATA Data{};
            bool Valid = WSAStartup(MAKEWORD(2, 2), &Data) == 0;
            ~SocketRuntime() { if (Valid) WSACleanup(); }
        };

        struct SocketHandle
        {
            SOCKET Value = INVALID_SOCKET;
            ~SocketHandle() { if (Value != INVALID_SOCKET) closesocket(Value); }
        };

        struct Addresses
        {
            PADDRINFOEXW List = nullptr;
            ~Addresses() { if (List) FreeAddrInfoExW(List); }
        };

        ServiceError Resolve(Operation& op, Addresses& addresses, bool datagram)
        {
            ADDRINFOEXW hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = datagram ? SOCK_DGRAM : SOCK_STREAM;
            hints.ai_protocol = datagram ? IPPROTO_UDP : IPPROTO_TCP;
            OVERLAPPED pending{};
            pending.hEvent = WSACreateEvent();
            if (pending.hEvent == WSA_INVALID_EVENT) return ServiceError::Internal;
            HANDLE cancel = nullptr;
            const auto host = Wide(op.Ep.Host), port = std::to_wstring(op.Ep.Port);
            int rc = GetAddrInfoExW(host.c_str(), port.c_str(), NS_DNS, nullptr, &hints, &addresses.List,
                nullptr, &pending, nullptr, &cancel);
            if (rc == WSA_IO_PENDING)
            {
                while (WaitForSingleObject(pending.hEvent, 10) == WAIT_TIMEOUT)
                {
                    if (op.Check() != ServiceError::None)
                    {
                        GetAddrInfoExCancel(&cancel);
                        WaitForSingleObject(pending.hEvent, INFINITE);
                        break;
                    }
                }
                rc = GetAddrInfoExOverlappedResult(&pending);
            }
            WSACloseEvent(pending.hEvent);
            if (auto e = op.Check(); e != ServiceError::None) return e;
            return rc == 0 && addresses.List ? ServiceError::None : ServiceError::Resolve;
        }

        ServiceError ConnectSocket(Operation& op, SocketHandle& sock, bool datagram)
        {
            Addresses addresses;
            if (auto e = Resolve(op, addresses, datagram); e != ServiceError::None) return e;
            for (auto* ai = addresses.List; ai; ai = ai->ai_next)
            {
                SocketHandle candidate{socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol)};
                u_long nonblocking = 1;
                if (candidate.Value == INVALID_SOCKET || ioctlsocket(candidate.Value, FIONBIO, &nonblocking)) continue;
                if (connect(candidate.Value, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == SOCKET_ERROR)
                {
                    if (WSAGetLastError() != WSAEWOULDBLOCK) continue;
                    WSAPOLLFD fd{candidate.Value, POLLWRNORM, 0};
                    while (WSAPoll(&fd, 1, 10) == 0)
                        if (auto e = op.Check(); e != ServiceError::None) return e;
                    int error = 0, size = sizeof(error);
                    if (!(fd.revents & POLLWRNORM) || getsockopt(candidate.Value, SOL_SOCKET, SO_ERROR,
                            reinterpret_cast<char*>(&error), &size) || error) continue;
                }
                sock.Value = candidate.Value;
                candidate.Value = INVALID_SOCKET;
                return ServiceError::None;
            }
            return ServiceError::Connect;
        }

        ServiceError SocketLoop(Operation& op)
        {
            SocketRuntime runtime;
            if (!runtime.Valid) return ServiceError::Internal;
            SocketHandle handle;
            const bool datagram = op.Ep.Kind == ServiceKind::Datagram;
            if (auto e = ConnectSocket(op, handle, datagram); e != ServiceError::None) return e;
            const SOCKET sock = handle.Value;
            op.Touch();
            if (auto e = op.Emit(ServiceNotice::Open); e != ServiceError::None) return e;
            Frame outgoing;
            bool writing = false;
            size_t offset = 0;
            std::vector<char> buffer(datagram ? op.Ep.Limit : ChunkBytes);
            std::string incoming;
            for (;;)
            {
                if (auto e = op.Check(); e != ServiceError::None) return e;
                if (!writing && op.Pop(outgoing))
                {
                    if (!datagram)
                    {
                        const uint32_t size = htonl(static_cast<uint32_t>(outgoing.Bytes.size()));
                        outgoing.Bytes.insert(0, reinterpret_cast<const char*>(&size), sizeof(size));
                    }
                    offset = 0;
                    writing = true;
                }
                WSAPOLLFD fd{sock, static_cast<short>(POLLRDNORM | (writing ? POLLWRNORM : 0)), 0};
                const int ready = WSAPoll(&fd, 1, 10);
                if (ready < 0) return ServiceError::Disconnected;
                if (!ready) continue;
                if (writing && (fd.revents & POLLWRNORM))
                {
                    const int left = static_cast<int>(outgoing.Bytes.size() - offset);
                    const int count = send(sock, outgoing.Bytes.data() + offset, left, 0);
                    if (count == SOCKET_ERROR)
                    {
                        if (WSAGetLastError() != WSAEWOULDBLOCK) return ServiceError::Disconnected;
                    }
                    else
                    {
                        if (datagram && count != left) return ServiceError::Protocol;
                        offset += count;
                        if (offset == outgoing.Bytes.size())
                        {
                            op.Sent += datagram ? offset : offset - 4;
                            writing = false;
                        }
                    }
                }
                // A FIN can be reported with readable bytes. Drain them before
                // deciding whether the peer closed in the middle of a frame.
                if (!(fd.revents & POLLRDNORM))
                {
                    if (fd.revents & (POLLERR | POLLHUP | POLLNVAL))
                        return incoming.empty() ? ServiceError::Disconnected : ServiceError::Protocol;
                    continue;
                }
                const int count = recv(sock, buffer.data(), static_cast<int>(buffer.size()), 0);
                if (count == SOCKET_ERROR)
                {
                    const int error = WSAGetLastError();
                    if (error == WSAEWOULDBLOCK) continue;
                    return error == WSAEMSGSIZE ? ServiceError::TooLarge : ServiceError::Disconnected;
                }
                if (datagram)
                {
                    op.Touch();
                    op.Received += count;
                    if (auto e = op.Emit(ServiceNotice::Message, std::string(buffer.data(), count), true);
                        e != ServiceError::None) return e;
                    continue;
                }
                if (!count) return incoming.empty() ? ServiceError::Disconnected : ServiceError::Protocol;
                incoming.append(buffer.data(), count);
                size_t consumed = 0;
                while (incoming.size() - consumed >= 4)
                {
                    uint32_t length;
                    std::memcpy(&length, incoming.data() + consumed, 4);
                    length = ntohl(length);
                    if (length > op.Ep.Limit) return ServiceError::TooLarge;
                    if (incoming.size() - consumed - 4 < length) break;
                    op.Touch();
                    op.Received += length;
                    if (auto e = op.Emit(ServiceNotice::Message, incoming.substr(consumed + 4, length), true);
                        e != ServiceError::None) return e;
                    consumed += 4 + length;
                }
                incoming.erase(0, consumed);
            }
        }

        void Work(Operation& op)
        {
            ServiceError error = ServiceError::Internal;
            std::string result;
            try
            {
                if (op.Ep.Kind == ServiceKind::Http || op.Ep.Kind == ServiceKind::WebSocket)
                    error = RunHttp(op, result);
                else error = SocketLoop(op);
                // Bound the parse on the owner thread before publishing Online
                // responses. A non-JSON reverse proxy error keeps its HTTP status.
                if (op.Online && (error == ServiceError::None || error == ServiceError::HttpStatus))
                {
                    std::string detail;
                    if (!ObjectText(result) || !Json::Parse(result, &detail))
                    {
                        if (error == ServiceError::None) error = ServiceError::Protocol;
                        else result.clear();
                    }
                }
            }
            catch (...) { error = ServiceError::Internal; }
            std::lock_guard<std::mutex> lock(op.Mutex);
            const auto stop = op.Stopping.load();
            if (stop != Stop::Running)
                error = stop == Stop::Close ? ServiceError::None : ServiceError::Cancelled;
            if (error != ServiceError::None && error != ServiceError::HttpStatus) result.clear();
            op.PushLocked(ServiceNotice::Finished, std::move(result), op.Binary, error);
            op.Finished = true;
        }

        ServiceError Configure(const ServiceRequest& req, const Policy& policy, Operation& op)
        {
            if (!req.Service || !Name(req.Service) || (req.Size && !req.Data)) return ServiceError::Invalid;
            const auto it = policy.find(req.Service);
            const bool online = req.Kind == ServiceKind::Online;
            op.Online = online;
            if (it == policy.end() || it->second.Kind != (online ? ServiceKind::Http : req.Kind))
                return ServiceError::Denied;
            op.Name = req.Service;
            op.Ep = it->second;
            // Online operations can carry admission and identity tokens. A
            // plaintext test fixture must use a literal loopback endpoint.
            if (online && !op.Ep.Secure && op.Ep.Host != "127.0.0.1" && op.Ep.Host != "::1")
                return ServiceError::Denied;
            if (req.Size > op.Ep.Limit) return ServiceError::TooLarge;
            if (req.TimeoutMs) op.Ep.Timeout = std::min(op.Ep.Timeout, req.TimeoutMs);
            if (op.Ep.Timeout < 50) return ServiceError::Invalid;
            op.Touch();
            const bool http = req.Kind == ServiceKind::Http;
            const bool ws = req.Kind == ServiceKind::WebSocket;
            op.Binary = req.Binary;
            op.StreamResponse = req.StreamResponse;
            if (req.Size) op.Body.assign(static_cast<const char*>(req.Data), req.Size);
            if (req.StreamResponse && !http) return ServiceError::Invalid;
            if (!http && !ws && !online)
            {
                if (req.Method || req.Headers || req.Target) return ServiceError::Invalid;
                if (req.Size)
                {
                    op.OutBytes = req.Size;
                    op.Out.push_back({std::move(op.Body), true});
                }
                return ServiceError::None;
            }
            op.Method = req.Method ? req.Method : "GET";
            if (op.Method != "GET" && (!http || (op.Method != "POST" && op.Method != "PUT" &&
                op.Method != "PATCH" && op.Method != "DELETE" && op.Method != "HEAD"))) return ServiceError::Invalid;
            if (http && req.Size && (op.Method == "GET" || op.Method == "HEAD")) return ServiceError::Invalid;
            if (req.Headers) op.Headers = req.Headers;
            if (!HeadersAllowed(op.Headers)) return ServiceError::Denied;
            std::string target = req.Target ? req.Target : "";
            if (online)
            {
                if (!Name(target) || req.Method || req.Headers || !ObjectText(op.Body)) return ServiceError::Invalid;
                std::string error;
                if (!Json::Parse(op.Body, &error)) return ServiceError::Invalid;
                target = "/v1/" + target;
                op.Method = "POST";
                op.Headers = "Content-Type: application/json\r\nAccept: application/json";
            }
            op.Path = op.Ep.Path;
            if (!target.empty())
            {
                if (!ValidPath(target)) return ServiceError::Denied;
                if (op.Path.back() == '/') op.Path.pop_back();
                op.Path += target;
            }
            return ValidPath(op.Path) ? ServiceError::None : ServiceError::Denied;
        }
    }

    const char* ServiceErrorName(ServiceError e)
    {
        static constexpr const char* names[]{"None", "Denied", "Invalid", "Busy", "TooLarge", "Cancelled",
            "Timeout", "Resolve", "Connect", "Certificate", "Disconnected", "Protocol", "HttpStatus", "Backpressure", "Internal"};
        const auto index = static_cast<size_t>(e);
        return index < std::size(names) ? names[index] : "Internal";
    }

    const char* ServiceNoticeName(ServiceNotice notice)
    {
        static constexpr const char* names[]{"Open", "Message", "Chunk", "Progress", "Reconnecting", "Finished"};
        const auto index = static_cast<size_t>(notice);
        return index < std::size(names) ? names[index] : "Unknown";
    }

    bool ProviderModules::CanUnload(const DynamicLibrary* owner, std::string* error)
    {
        if (!owner) return true;
        for (auto* scope = CurrentScope; scope; scope = scope->Previous)
            if (scope->Owner == owner)
            {
                if (error) *error = "module registration or teardown is in progress";
                return false;
            }
        for (const auto& [name, provider] : Providers)
        {
            if (provider->Owner != owner) continue;
            const bool busy = !provider->Pending.empty() || provider.use_count() != 1;
            if (!busy && !SessionInUse()) continue;
            if (error) *error = "online provider '" + name + (busy
                ? "' has active requests; cancel and pump, or shut down the client before unloading"
                : "' is locked by an active or resumable session; leave before unloading");
            return false;
        }
        return true;
    }

    ProviderModules::Scope::Scope(const DynamicLibrary* owner, const void* entry)
        : Owner(owner), Entry(entry), Previous(CurrentScope)
    {
        CurrentScope = this;
        if (Entry || !Owner) return;
        // Normal unload has already passed CanUnload. A manager destroyed before
        // its clients must also revoke outstanding operations, without invoking
        // their receivers. Leave HTTP and other modules' operations untouched.
        std::array<ProviderRef, MaxProviders> draining;
        size_t count = 0;
        for (auto& [name, provider] : Providers)
            if (provider->Owner == Owner)
            {
                provider->Ready = false;
                if (!provider->Pending.empty()) draining[count++] = provider;
            }
        for (size_t i = 0; i < count; ++i)
        {
            auto& provider = *draining[i];
            while (!provider.Pending.empty())
            {
                auto pending = provider.Pending.begin();
                const auto id = pending->first;
                pending->second->erase(id);
                provider.Pending.erase(pending);
                try { provider.Api.Cancel(provider.Api.Context, id); }
                catch (...) {} // A misbehaving SDK must not strand other clients.
            }
        }
    }

    void ProviderModules::Scope::Commit()
    {
        for (const auto& [name, provider] : Providers)
            if (provider->Owner == Owner) provider->Ready = true;
        Committed = true;
    }

    ProviderModules::Scope::~Scope()
    {
        if (Owner && !Committed)
        {
            Entry=nullptr; // Reject re-registration even while rolling back a failed Register.
            // Remove every entry first. A cleanup hook may query providers
            // or call the normal unregister path while releasing its SDK.
            std::array<ProviderRef, MaxProviders> retired;
            size_t count=0;
            for (auto it = Providers.begin(); it != Providers.end(); )
            {
                if (it->second->Owner != Owner) { ++it; continue; }
                retired[count++]=std::move(it->second);
                it=Providers.erase(it);
            }
            for(size_t i=0;i<count;++i) retired[i]->Retire();
        }
        CurrentScope = Previous;
    }

    bool RegisterOnlineProvider(const char* name, const OnlineProviderV1& provider)
    {
        if (!name || !Name(name) || provider.Size != sizeof(provider) || provider.Version != 1 ||
            !provider.Context || !provider.Start || !provider.Poll || !provider.Cancel ||
            !provider.Capabilities || (provider.Capabilities & ~31u) || provider.Reserved ||
            Providers.size() >= MaxProviders || SessionInUse() ||
            (CurrentScope && (!CurrentScope->Entry || CurrentScope->Committed))) return false;
        // A DLL cannot register outside a managed load, or lend another DLL's
        // callbacks to a longer-lived owner. SDK implementations use local thunks.
        const auto image = CurrentScope ? ImageOf(CurrentScope->Entry) : GetModuleHandleW(nullptr);
        if (!image || ImageOf(reinterpret_cast<const void*>(provider.Start)) != image ||
            ImageOf(reinterpret_cast<const void*>(provider.Poll)) != image ||
            ImageOf(reinterpret_cast<const void*>(provider.Cancel)) != image) return false;
        for(const auto& entry:Providers)
            if(entry.second->Destroy && entry.second->Api.Context==provider.Context) return false;
        const auto* owner = CurrentScope ? CurrentScope->Owner : nullptr;
        return Providers.emplace(name, std::make_shared<Provider>(Provider{provider, owner, {}, !owner})).second;
    }

    bool RegisterManagedOnlineProvider(const char* name,const OnlineProviderV1& provider,void (*destroy)(void*))
    {
        if(!destroy || !CurrentScope || !CurrentScope->Owner || !CurrentScope->Entry ||
           ImageOf(reinterpret_cast<const void*>(destroy))!=ImageOf(CurrentScope->Entry)) return false;
        for(const auto& entry:Providers)
            if(entry.second->Api.Context==provider.Context) return false;
        if(!RegisterOnlineProvider(name,provider)) return false;
        Providers.at(name)->Destroy=destroy;
        return true;
    }

    bool UnregisterOnlineProvider(const char* name, void* context)
    {
        auto it = name ? Providers.find(name) : Providers.end();
        if (it == Providers.end() || it->second->Api.Context != context || it->second.use_count() != 1 ||
            !it->second->Pending.empty() || (CurrentScope && CurrentScope->Owner != it->second->Owner) ||
            SessionInUse()) return false;
        auto retired=std::move(it->second);
        Providers.erase(it);
        retired->Retire();
        return true;
    }

    uint32_t OnlineCapabilities(const char* name)
    {
        auto it = name ? Providers.find(name) : Providers.end();
        return it == Providers.end() || !it->second->Ready ? 0 : it->second->Api.Capabilities;
    }

    struct ServiceClient::Impl
    {
        Policy Endpoints = LoadPolicy();
        Operations Active;
        ServiceError Last = ServiceError::None;
        bool Pumping = false;

        bool RequestStop(NetOperation id, Stop reason)
        {
            auto it = Active.find(id);
            if (it == Active.end()) return false;
            auto& op = *it->second;
            std::lock_guard<std::mutex> lock(op.Mutex);
            if (op.Finished || op.Stopping.load() != Stop::Running ||
                (reason == Stop::Close && op.Ep.Kind == ServiceKind::Http)) return false;
            op.Stopping.store(reason);
            op.Events.clear();
            op.InBytes = 0;
            op.Space.notify_one();
            return true;
        }
    };

    ServiceClient::ServiceClient() : m_Impl(new Impl) {}
    ServiceClient::~ServiceClient()
    {
        Shutdown();
        delete m_Impl;
    }

    NetOperation ServiceClient::Start(const ServiceRequest& request, ServiceReceiver receiver, void* context)
    {
        auto& impl = *m_Impl;
        if (!receiver)
        {
            impl.Last = ServiceError::Invalid;
            return 0;
        }
        if (impl.Active.size() >= MaxOperations)
        {
            impl.Last = ServiceError::Busy;
            return 0;
        }
        auto op = std::make_shared<Operation>();
        impl.Last = ServiceError::None;
        const std::string_view service = request.Service ? request.Service : "";
        if (request.Kind == ServiceKind::Online && service.substr(0,9) == "platform:")
        {
            const auto name = service.substr(9);
            const std::string_view method = request.Target ? request.Target : "";
            const auto provider = Providers.find(std::string(name));
            if (!Name(name) || provider == Providers.end() || !provider->second->Ready ||
                !(RequiredCapability(method) & provider->second->Api.Capabilities))
            {
                impl.Last = ServiceError::Denied;
                return 0;
            }
            if (request.Method || request.Headers || request.Binary || request.StreamResponse ||
                !request.Data || request.Size > 65536 ||
                (request.TimeoutMs && (request.TimeoutMs < 50 || request.TimeoutMs > 120000)))
            {
                impl.Last = ServiceError::Invalid;
                return 0;
            }
            op->Body.assign(static_cast<const char*>(request.Data), request.Size);
            std::string error;
            if (!ObjectText(op->Body) || !Json::Parse(op->Body, &error))
            {
                impl.Last = ServiceError::Invalid;
                return 0;
            }
            op->Provider = provider->second;
            op->Name = service;
            op->Path = method;
            if (request.TimeoutMs) op->Ep.Timeout = request.TimeoutMs;
            op->Touch();
        }
        else impl.Last = Configure(request, impl.Endpoints, *op);
        if (impl.Last != ServiceError::None) return 0;
        const auto running = std::count_if(impl.Active.begin(), impl.Active.end(),
            [&](const auto& pair) { return pair.second->Name == op->Name; });
        if (running >= op->Ep.Concurrency)
        {
            impl.Last = ServiceError::Busy;
            return 0;
        }
        static std::atomic<NetOperation> next{1};
        op->Id = next.fetch_add(1);
        op->Receiver = receiver;
        op->Context = context;
        impl.Active.emplace(op->Id, op);
        if (op->Provider)
        {
            auto& p = op->Provider->Api;
            op->Provider->Pending.emplace(op->Id, &impl.Active);
            if (p.Start(p.Context, op->Id, op->Path.c_str(), op->Body.data(), request.Size)) return op->Id;
            op->Provider->Pending.erase(op->Id);
            impl.Active.erase(op->Id);
            impl.Last = ServiceError::Denied;
            return 0;
        }
        try { op->Worker = std::thread(Work, std::ref(*op)); }
        catch (...)
        {
            impl.Active.erase(op->Id);
            impl.Last = ServiceError::Internal;
            return 0;
        }
        return op->Id;
    }

    ServiceError ServiceClient::LastError() const { return m_Impl->Last; }
    bool ServiceClient::Cancel(NetOperation id) { return m_Impl->RequestStop(id, Stop::Cancel); }
    bool ServiceClient::Close(NetOperation id) { return m_Impl->RequestStop(id, Stop::Close); }

    bool ServiceClient::Send(NetOperation id, const void* data, uint32_t size, bool binary)
    {
        auto it = m_Impl->Active.find(id);
        if (it == m_Impl->Active.end() || (size && !data)) return false;
        auto& op = *it->second;
        std::lock_guard<std::mutex> lock(op.Mutex);
        if (op.Ep.Kind == ServiceKind::Http || op.Finished || op.Stopping.load() != Stop::Running ||
            size > op.Ep.Limit || op.Out.size() >= MaxQueue || op.OutBytes + size > QueueBytes) return false;
        op.Out.push_back({size ? std::string(static_cast<const char*>(data), size) : std::string(), binary});
        op.OutBytes += size;
        return true;
    }

    void ServiceClient::Pump()
    {
        auto& impl = *m_Impl;
        if (impl.Pumping || impl.Active.empty()) return;
        impl.Pumping = true;
        struct Reset { bool& Flag; ~Reset() { Flag = false; } } reset{impl.Pumping};
        std::vector<std::shared_ptr<Operation>> snapshot;
        for (const auto& entry : impl.Active) snapshot.push_back(entry.second);
        for (const auto& ptr : snapshot)
        {
            auto& op = *ptr;
            if (op.Provider && impl.Active.count(op.Id))
            {
                const auto& p = op.Provider->Api;
                ServiceEvent result{};
                result.Id = op.Id;
                result.Notice = ServiceNotice::Finished;
                result.Sent = op.Body.size();
                result.Error = op.Check();
                std::string payload;
                if (result.Error != ServiceError::None) p.Cancel(p.Context, op.Id);
                else
                {
                    const char* data = nullptr;
                    if (!p.Poll(p.Context, op.Id, &data, &result.Size, &result.Status)) continue;
                    if (!data || result.Size > 65536 || result.Status < 100 || result.Status > 599)
                        result.Error = ServiceError::Protocol;
                    else
                    {
                        payload.assign(data, result.Size);
                        std::string error;
                        if (!ObjectText(payload) || !Json::Parse(payload, &error))
                            result.Error = ServiceError::Protocol;
                        else if (result.Status < 200 || result.Status >= 300)
                            result.Error = ServiceError::HttpStatus;
                    }
                }
                if (result.Error == ServiceError::Protocol) payload.clear();
                result.Data = payload.data();
                result.Size = static_cast<uint32_t>(payload.size());
                result.Received = result.Size;
                result.ElapsedMs = static_cast<uint32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - op.Start).count());
                result.State = result.Error == ServiceError::None ? OperationState::Succeeded :
                    result.Error == ServiceError::Cancelled ? OperationState::Cancelled : OperationState::Failed;
                auto provider = std::move(op.Provider); // Protect the image through the receiver.
                provider->Pending.erase(op.Id);
                impl.Active.erase(op.Id);
                op.Receiver(result, op.Context);
                continue;
            }
            for (int budget = 8; budget && impl.Active.count(op.Id); --budget)
            {
                Notification event;
                {
                    std::lock_guard<std::mutex> lock(op.Mutex);
                    if (op.Events.empty()) break;
                    event = std::move(op.Events.front());
                    op.Events.pop_front();
                    op.InBytes -= event.Payload.size();
                    op.Space.notify_one();
                }
                if (event.View.Notice == ServiceNotice::Finished)
                {
                    // The terminal event is published only after all OS I/O has
                    // drained. Retire before invoking reentrant owner callbacks.
                    op.Worker.join();
                    impl.Active.erase(op.Id);
                }
                event.View.Data = event.Payload.data();
                op.Receiver(event.View, op.Context);
            }
        }
    }

    void ServiceClient::Shutdown()
    {
        for (auto& entry : m_Impl->Active) Cancel(entry.first);
        for (auto& entry : m_Impl->Active)
        {
            auto& op = *entry.second;
            if (op.Provider)
            {
                auto provider = std::move(op.Provider);
                provider->Pending.erase(op.Id);
                provider->Api.Cancel(provider->Api.Context, op.Id);
            }
            else if (op.Worker.joinable()) op.Worker.join();
        }
        m_Impl->Active.clear();
    }
}
