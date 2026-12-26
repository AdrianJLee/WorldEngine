#pragma once

#include "World/Network/NetSession.h"

namespace World::Network
{
    enum class ServiceKind : uint8_t { Http, WebSocket, Stream, Datagram, Online };
    enum class ServiceNotice : uint8_t { Open, Message, Chunk, Progress, Reconnecting, Finished };
    enum class ServiceError : uint8_t
    {
        None, Denied, Invalid, Busy, TooLarge, Cancelled, Timeout, Resolve, Connect, Certificate,
        Disconnected, Protocol, HttpStatus, Backpressure, Internal
    };

    // All request bytes are copied before Start returns. Headers are CRLF-separated
    // name/value pairs. Target is a relative HTTP path or an Online operation name.
    struct ServiceRequest
    {
        const char* Service = nullptr;
        const char* Target = nullptr;
        const char* Method = nullptr;
        const char* Headers = nullptr;
        const void* Data = nullptr;
        uint32_t Size = 0;
        uint32_t TimeoutMs = 0; // 0 = project default
        ServiceKind Kind = ServiceKind::Http;
        bool Binary = false;
        bool StreamResponse = false;
    };
    static_assert(sizeof(ServiceRequest) == 56 && offsetof(ServiceRequest, Service) == 0 &&
        offsetof(ServiceRequest, Target) == 8 && offsetof(ServiceRequest, Method) == 16 &&
        offsetof(ServiceRequest, Headers) == 24 && offsetof(ServiceRequest, Data) == 32 &&
        offsetof(ServiceRequest, Size) == 40 && offsetof(ServiceRequest, TimeoutMs) == 44 &&
        offsetof(ServiceRequest, Kind) == 48 && offsetof(ServiceRequest, Binary) == 49 &&
        offsetof(ServiceRequest, StreamResponse) == 50);

    // Data is valid only while the callback is running. Only Finished is terminal.
    struct ServiceEvent
    {
        NetOperation Id;
        const char* Data;
        uint64_t Sent;
        uint64_t Received;
        uint32_t Size;
        uint32_t ElapsedMs;
        uint32_t Status;
        ServiceNotice Notice;
        ServiceError Error;
        OperationState State;
        bool Binary;
    };
    static_assert(sizeof(ServiceEvent) == 48 && offsetof(ServiceEvent, Id) == 0 &&
        offsetof(ServiceEvent, Data) == 8 && offsetof(ServiceEvent, Sent) == 16 &&
        offsetof(ServiceEvent, Received) == 24 && offsetof(ServiceEvent, Size) == 32 &&
        offsetof(ServiceEvent, ElapsedMs) == 36 && offsetof(ServiceEvent, Status) == 40 &&
        offsetof(ServiceEvent, Notice) == 44 && offsetof(ServiceEvent, Error) == 45 &&
        offsetof(ServiceEvent, State) == 46 && offsetof(ServiceEvent, Binary) == 47);
    using ServiceReceiver = void (*)(const ServiceEvent&, void*);
    WLD_API const char* ServiceErrorName(ServiceError error);
    WLD_API const char* ServiceNoticeName(ServiceNotice notice);

    // Owner-thread API. Load the project policy at construction. Pump is the
    // only call that invokes user code. Shutdown joins workers without callbacks.
    class WLD_API ServiceClient final
    {
    public:
        ServiceClient();
        ~ServiceClient();
        ServiceClient(const ServiceClient&) = delete;
        ServiceClient& operator=(const ServiceClient&) = delete;
        NetOperation Start(const ServiceRequest& request, ServiceReceiver receiver, void* context = nullptr);
        ServiceError LastError() const; // synchronous rejection if Start returns 0
        bool Send(NetOperation id, const void* data, uint32_t size, bool binary = false);
        bool Cancel(NetOperation id);
        bool Close(NetOperation id);
        void Pump();
        void Shutdown();
    private:
        struct Impl;
        Impl* m_Impl;
    };
    static_assert(sizeof(ServiceClient) == sizeof(void*));
}
