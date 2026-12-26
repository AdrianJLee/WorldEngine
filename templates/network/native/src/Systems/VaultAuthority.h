#pragma once

#include "Components/CoopKeyComponent.h"
#include "World/Core/Log.h"
#include "World/Network/NetSession.h"
#include "World/Scene/Components.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Scene.h"
#include <cmath>
#include <string>
#include <string_view>

namespace World::Game::Vault
{
    // Protocol definitions are loaded from network.protocol.json before the level starts.
    constexpr uint32_t Action = 4101, Result = 4102, State = 4103, Inventory = 4104;
    constexpr uint64_t Key = 996000000000000005ull;
    using Network::MessageView;
    using Network::NetSession;

    inline std::string_view Body(const MessageView& message)
    {
        return message.Size ? std::string_view(reinterpret_cast<const char*>(message.Data), message.Size)
                            : std::string_view{};
    }

    inline void LogEvent(const std::string& text)
    {
        if (auto logger = Log::GetCoreLogger())
        {
            logger->info("[Vault] {}", text);
            logger->flush(); // The dedicated host can run for hours between log flushes.
        }
    }

    // Scene owns this system until DetachProjectSystems. Receive runs on the game
    // thread at a fixed step, including for requests made by the listen host.
    class Authority final : public ISystem
    {
    public:
        std::string_view Name() const override { return "VaultAuthority"; }
        explicit Authority(Scene& scene) : m_Scene(&scene)
        {
            m_Bound = NetSession::Get().OnRequired(Action, [](const MessageView& message, void* context) {
                static_cast<Authority*>(context)->Resolve(message);
            }, this);
        }

        void Update(Scene&, Timestep) override
        {
            if (m_Bound) Refresh();
        }

        ~Authority() override
        {
            if (m_Bound)
                NetSession::Get().On(Action, nullptr, nullptr);
        }

    private:
        struct Seat
        {
            uint64_t Pawn = 0;
            uint32_t Original = 0;
            uint32_t Player = 0;
        };

        NetworkIdentityComponent* Identity(uint64_t id) const
        {
            auto entity = m_Scene->GetEntityByUUID(id);
            if (!entity || !entity.HasComponent<NetworkIdentityComponent>()) return nullptr;
            return &entity.GetComponent<NetworkIdentityComponent>();
        }

        void Refresh()
        {
            auto& net = NetSession::Get();
            if (!m_Active && !net.IsAuthority()) return;
            auto key = m_Scene->GetEntityByUUID(Key);
            if (!key || !key.HasComponent<CoopKeyComponent>() || !key.HasComponent<TransformComponent>()) return;
            const auto& config = key.GetComponent<CoopKeyComponent>();
            auto door = m_Scene->GetEntityByUUID(config.Door);
            if (!door || !door.HasComponent<TransformComponent>()) return;
            if (m_Active && (!net.IsAuthority() || m_Active != net.SessionGeneration()))
            {
                key.GetComponent<TransformComponent>().SetLocation(m_KeyPosition);
                door.GetComponent<TransformComponent>().SetLocation(m_DoorPosition);
                for (auto& seat : m_Seats)
                    if (auto* identity = Identity(seat.Pawn)) identity->Owner = seat.Original;
                m_Winner = 0;
                m_Open = false;
                m_Active = 0;
            }
            if (!net.IsAuthority()) return;
            if (!m_Active)
            {
                m_Active = net.SessionGeneration();
                m_KeyPosition = key.GetComponent<TransformComponent>().Location;
                m_DoorPosition = door.GetComponent<TransformComponent>().Location;
                m_Seats[0] = {config.PlayerOne};
                m_Seats[1] = {config.PlayerTwo};
                for (auto& seat : m_Seats)
                    if (auto* identity = Identity(seat.Pawn)) seat.Player = seat.Original = identity->Owner;
            }
            // A suspended player still owns the seat. Only an explicit departure
            // or expiration allows a replacement to take over the pawn.
            if (m_Winner && !m_Open && !net.RetainsPlayer(m_Winner))
            {
                m_Winner = 0;
                key.GetComponent<TransformComponent>().SetLocation(m_KeyPosition);
                net.Publish(Key, State, "available", 9);
            }
            for (auto& seat : m_Seats)
            {
                auto* identity = Identity(seat.Pawn);
                if (!identity || !seat.Original || identity->Owner != seat.Player || net.RetainsPlayer(seat.Player))
                    continue;
                for (uint32_t i = 0; i < net.PlayerCount(); ++i)
                {
                    const auto candidate = net.PlayerAt(i);
                    if (candidate == m_Seats[0].Player || candidate == m_Seats[1].Player || !net.Ready(candidate))
                        continue;
                    seat.Player = identity->Owner = candidate;
                    break;
                }
            }
        }

        static glm::vec3 WorldPosition(Entity entity)
        {
            if (entity.HasComponent<WorldTransformComponent>())
                return glm::vec3(entity.GetComponent<WorldTransformComponent>().Matrix[3]);
            return entity.GetComponent<TransformComponent>().Location;
        }

        static void Reply(uint32_t player, std::string_view text)
        {
            if (!NetSession::Get().Send(Result, text.data(), uint32_t(text.size()), player))
                WLD_CORE_WARN("[Vault] reply to player {} failed", player);
        }

        void Publish(std::string_view state, std::string_view item) const
        {
            auto& net = NetSession::Get();
            // A failed delivery may have already updated the baseline. Never
            // re-run the award or lift just because a recipient disconnected.
            const bool personal = net.Publish(Key, Inventory, item.data(), uint32_t(item.size()), m_Winner);
            const bool shared = net.Publish(Key, State, state.data(), uint32_t(state.size()));
            if (!personal || !shared)
                WLD_CORE_WARN("[Vault] incomplete state delivery, check member connectivity");
        }

        void Resolve(const MessageView& message)
        {
            auto& net = NetSession::Get();
            const uint32_t player = message.Sender; // Assigned by the session, never read from payload.
            if (!net.IsAuthority() || message.Type != Network::Notice::Request || !player || !net.Ready(player))
                return;
            if (message.Object != Key)
                return Reply(player, "Unknown object.");
            Refresh();
            auto key = m_Scene->GetEntityByUUID(Key);
            if (!key || !key.HasComponent<CoopKeyComponent>() || !key.HasComponent<TransformComponent>())
                return Reply(player, "Missing key configuration.");
            const auto& config = key.GetComponent<CoopKeyComponent>();
            const uint64_t pawnId = player == m_Seats[0].Player ? m_Seats[0].Pawn
                : player == m_Seats[1].Player ? m_Seats[1].Pawn : 0;
            auto pawn = m_Scene->GetEntityByUUID(pawnId);
            if (!pawn || !pawn.HasComponent<TransformComponent>() || !pawn.HasComponent<NetworkIdentityComponent>() ||
                pawn.GetComponent<NetworkIdentityComponent>().Owner != player)
                return Reply(player, "Spectators cannot interact.");

            const auto action = Body(message);
            if (action == "take")
            {
                if (m_Winner)
                    return Reply(player, "The key was already taken.");
                m_Scene->EnsureWorldTransforms();
                const auto delta = WorldPosition(pawn) - WorldPosition(key);
                const float distance2 = glm::dot(delta, delta);
                if (!(config.Radius >= 0.1f && config.Radius <= 10.0f &&
                      distance2 <= config.Radius * config.Radius))
                    return Reply(player, "Move closer to the key.");
                if (config.Capacity < 1)
                    return Reply(player, "Inventory full.");

                m_Winner = player;
                auto& transform = key.GetComponent<TransformComponent>();
                transform.SetLocation({transform.Location.x, -10.0f, transform.Location.z});
                Publish("taken:" + std::to_string(player), "key");
                Reply(player, "You have the key. Open the door.");
                LogEvent("granted once to " + std::to_string(player));
            }
            else if (action == "open")
            {
                if (m_Winner != player || m_Open)
                    return Reply(player, "You need the key.");
                auto door = m_Scene->GetEntityByUUID(config.Door);
                if (!door || door == key || !door.HasComponent<TransformComponent>() ||
                    !door.HasComponent<NetworkIdentityComponent>() || !(config.Lift >= 0.5f && config.Lift <= 20.0f))
                    return Reply(player, "Check the door configuration.");
                auto& transform = door.GetComponent<TransformComponent>();
                transform.SetLocation(transform.Location + glm::vec3(0, config.Lift, 0));
                m_Open = true;
                Publish("open", "empty");
                LogEvent("opened once");
            }
            else
                Reply(player, "Unknown action.");
        }

        Scene* m_Scene = nullptr;
        Seat m_Seats[2]{};
        uint64_t m_Active = 0;
        glm::vec3 m_KeyPosition{}, m_DoorPosition{};
        uint32_t m_Winner = 0;
        bool m_Open = false;
        bool m_Bound = false;
    };
}
