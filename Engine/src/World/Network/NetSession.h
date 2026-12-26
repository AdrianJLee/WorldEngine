#pragma once

#include "World/Core/Export.h"
#include <cstdint>
#include <cstddef>

namespace World { class Scene; }

namespace World::Network
{
    enum class Role : uint8_t { Offline, Host, Client, Server };
    enum class PathPolicy : uint8_t { Direct, PreferDirect, Relay };
    enum class NetworkPreset : uint8_t { Off, Typical, Poor };
    enum class Phase : uint8_t { Offline, Connecting, Waiting, Playing, Failed };
    enum class MessageKind : uint8_t { Request, Event, Field };
    enum class Notice : uint8_t { Connected, Members, Request, Event, Field, Removed, Scene, Disconnected, Error, RateLimited };
    enum class OperationState : uint8_t { Unknown, Pending, Succeeded, Failed, Cancelled };

    // All memory stays with WorldRuntime. Message references last through the
    // callback only. For Poll(), validity extends to the next Poll or Leave.
    struct MessageView
    {
        const uint8_t* Data;
        uint64_t Object;
        uint64_t Sequence;
        uint32_t Size;
        uint32_t Sender;
        uint32_t Id;
        Notice Type;
    };
    static_assert(sizeof(MessageView) == 40 && offsetof(MessageView, Data) == 0 &&
        offsetof(MessageView, Object) == 8 && offsetof(MessageView, Sequence) == 16 &&
        offsetof(MessageView, Size) == 24 && offsetof(MessageView, Sender) == 28 &&
        offsetof(MessageView, Id) == 32 && offsetof(MessageView, Type) == 36);
    using Receiver = void (*)(const MessageView&, void*);
    using NetOperation = uint64_t;

    // All calls belong on the game thread. No RTC worker enters a game DLL or VM.
    class WLD_API NetSession final
    {
    public:
        static NetSession& Get();
        // Offline only. TURN credentials come from the deployment environment.
        bool ConfigureTransport(PathPolicy policy, NetworkPreset preset = NetworkPreset::Off);
        // Applies to lobby operations and room signaling only. A deployment's
        // server registration secret is never routed through a game adapter.
        bool UseRoomService(const char* service);
        const char* RoomService() const;
        NetOperation Host(uint16_t port = 27777, uint32_t capacity = 8,
                          const char* bind = "127.0.0.1", bool dedicated = false);
        NetOperation Join(const char* ipv4, uint16_t port = 27777);
        NetOperation JoinTicket(const char* ipv4, uint16_t port, const char* ticket);
        NetOperation HostRoom(const char* code, const char* token, uint32_t capacity=8);
        NetOperation JoinRoom(const char* code, const char* token);
        bool Suspend();
        const char* OnlinePlayer(uint32_t player) const;
        void Drain();
        NetOperation Resume();
        OperationState Operation(NetOperation id) const;
        bool Cancel(NetOperation id);
        bool SetReady(bool ready);
        bool Kick(uint32_t player);
        void Leave();
        bool Discover(const char* address = "255.255.255.255");
        const char* NextRoom();
        Role GetRole() const;
        Phase State() const;
        uint32_t LocalId() const;
        bool IsAuthority() const;
        bool CanHost() const;
        uint16_t Port() const;
        uint32_t PlayerCount() const;
        uint32_t PlayerAt(uint32_t index) const;
        // Process-local game lifetime. A reconnect preserves it. Never send it to a peer.
        uint64_t SessionGeneration() const;
        bool CanResume() const;
        // Authority only. Includes the reconnect grace period, unlike PlayerAt.
        bool RetainsPlayer(uint32_t player) const;
        // 0 excluded, 1 authored entity, 2 spawned root. Lowest UUID breaks ties.
        uint32_t StreamingAnchorPriority(uint64_t object) const;
        bool Ready(uint32_t player) const;
        const char* Error() const;
        // Stable localization key for the current session error. CanRetry is
        // advisory only. It never retries an operation or reuses a ticket.
        const char* ErrorCode() const;
        bool CanRetry() const;
        const char* Status() const;
        uint64_t Tick() const;
        uint32_t SceneEpoch() const;
        bool NextScene();
        // Queue a non-additive catalog transition. The next frame boundary
        // loads the level, then simulation waits for acknowledged activation.
        bool Travel(const char* levelId);
        bool AdvanceTravel();

        // Declare once before the first handshake. Ids 1..65534 are project-owned.
        bool Define(uint32_t id, const char* name, MessageKind kind, uint32_t limit, bool realtime = false);
        // Bind a reliable field to a registered, writable component property.
        // Example: "World::HealthComponent.CurrentHealth", "float".
        bool BindField(uint32_t id,const char* path,const char* valueType,bool ownerOnly=false);
        // Missing optional overrides leave the authored component value intact.
        bool SetFieldOptional(uint32_t id,bool optional=true);
        // Query a remote player's negotiated layout, or the server on clients.
        // This does not imply visibility of any individual object.
        bool FieldNegotiated(uint32_t id,uint32_t player=0) const;
        bool SetReplicationBudget(uint32_t bytesPerSecond);
        // Request/event admission. Limits are per second, 0 disables each limit.
        // Priority 0..2 controls queue headroom without reordering accepted data.
        bool SetMessagePolicy(uint32_t id,uint32_t rate,uint32_t bytesPerSecond,uint32_t priority=1);
        bool On(uint32_t id, Receiver receiver, void* context);
        // Startup contract: refuse play if this handler is missing or already owned.
        bool OnRequired(uint32_t id, Receiver receiver, void* context);
        bool Poll(MessageView& message);
        bool Send(uint32_t id, const void* data, uint32_t size, uint32_t recipient = 0,
                  uint64_t object = 0, uint64_t request = 0);
        bool Publish(uint64_t object, uint32_t field, const void* data, uint32_t size,
                     uint32_t ownerOnly = 0);
        // Owner 0 means unowned. Prototypes are scene UUIDs, never client-supplied asset paths.
        uint64_t Spawn(Scene& scene, uint64_t prototype, uint32_t owner = 0, uint64_t parent = 0);
        bool TransferOwner(Scene& scene, uint64_t object, uint32_t owner);
        bool Despawn(uint64_t object);
        void ResetBindings();

        // Host lifecycle. Both a listen server and a dedicated host use the same path.
        bool StartArguments(int argc, char** argv, bool dedicated);
        bool ConfigureProject(const char* root);
        bool StopRequested() const;
        void Pump();
        void FixedStep();
        void RecordFixedStep(uint32_t microseconds);
        void SyncScene(Scene& scene);
        void Shutdown();
    private:
        NetOperation Listen(uint16_t port,uint32_t capacity,const char* bind,bool dedicated,
                            const char* room,const char* token);
        NetSession() = default;
        NetSession(const NetSession&) = delete;
        NetSession& operator=(const NetSession&) = delete;
    };
}
