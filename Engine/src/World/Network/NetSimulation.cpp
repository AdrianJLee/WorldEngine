#include "World/Network/NetSimulation.h"
#include "World/Network/NetDiagnostics.h"

#include "World/Physics/Physics3D.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <stdexcept>
#include <vector>

namespace World::Network
{
    namespace
    {
        constexpr uint64_t MaxTick = (uint64_t{1} << 53) - 1; // exact in Luau
        constexpr uint32_t MaxSteps = 256;
        constexpr uint32_t MaxPlayers = 32;
        constexpr uint32_t MaxCards = 128;

        bool Bounded(const glm::vec3& v, float limit = 1.0e6f)
        {
            return glm::all(glm::lessThanEqual(glm::abs(v), glm::vec3(limit)));
        }

        uint32_t CheckHz(uint32_t hz)
        {
            if (hz < 1 || hz > 240)
                throw std::invalid_argument("Fixed rate must be in [1, 240] Hz");
            return hz;
        }

        // Prediction has no access to the live physics world. The server alone
        // sweeps a sphere and transfers the closing normal velocity on contact.
        glm::vec3 Sweep(Scene& scene, const glm::vec3& start, const glm::vec3& delta,
                        float radius, uint32_t mask, uint32_t hz)
        {
            auto* physics = scene.GetPhysics3DWorld();
            if (!physics || !physics->IsStarted()) return glm::vec3(0);
            const float length = glm::length(delta);
            if (length < 1e-6f) return glm::vec3(0);
            const glm::vec3 direction = delta / length;
            entt::entity entity = entt::null;
            glm::vec3 normal(0);
            float distance = 0;
            if (!physics->SphereCastBVH(start, radius, direction, length, mask, &entity,
                                        nullptr, &normal, &distance, nullptr))
                return delta;

            const auto& registry = static_cast<const Scene&>(scene).GetRegistry();
            const auto* body = registry.valid(entity) ? registry.try_get<RigidBody3DComponent>(entity) : nullptr;
            if (body && body->IsSensor) return delta;
            const float approach = glm::dot(-normal, delta) * hz;
            if (approach <= 0.0f) return delta;
            if (body && body->Type == RigidBody3DComponent::MotionType::Dynamic &&
                body->Mass > 0 && body->Mass <= 100000.0f)
            {
                const float other = glm::dot(-normal, physics->GetLinearVelocity(entity));
                const float closing = std::clamp(approach - other, 0.0f, approach);
                if (closing > 0.0f)
                    physics->ApplyLinearImpulse(entity, -normal * (body->Mass * closing));
            }
            return direction * std::clamp(distance, 0.0f, length);
        }
    }

    struct NetMotion::Data
    {
        struct Step { uint64_t Tick; glm::vec3 Delta; };
        struct Edge { uint64_t Tick; uint32_t Pressed; };
        struct Pose { uint64_t Tick; glm::vec3 Position; };

        uint64_t Tick = 0, Confirmed = 0, Arrival = 0;
        double Offset = 0;
        glm::vec3 Position, Axes{0};
        uint32_t Hz, LastSample = 0, Applied = 0, Pressed = 0;
        float Speed, Correction = 0;
        std::deque<Step> Replay;
        std::deque<Edge> Edges;
        std::deque<Pose> Remote;

        Data(uint32_t hz, float speed, const glm::vec3& origin)
            : Position(origin), Hz(CheckHz(hz)), Speed(speed)
        {
            if (!(speed > 0 && speed <= 1000) || !Bounded(origin))
                throw std::invalid_argument("Invalid speed or origin");
        }
    };

    NetMotion::NetMotion(uint32_t hz, float speed, const glm::vec3& origin)
        : m_Data(new Data(hz, speed, origin)) {}
    NetMotion::~NetMotion() { delete m_Data; }

    bool NetMotion::SubmitInput(uint32_t sequence, const glm::vec3& axes, uint32_t pressed)
    {
        auto& d = *m_Data;
        if (sequence <= d.LastSample || sequence - d.LastSample > MaxSteps || !Bounded(axes))
            return false;
        d.LastSample = sequence;
        d.Axes = axes / std::max(1.0f, glm::length(axes));
        d.Pressed |= pressed;
        return true;
    }

    bool NetMotion::Advance(uint64_t tick, Scene* authority, float radius, uint32_t mask)
    {
        auto& d = *m_Data;
        if (!tick || tick > MaxTick || (d.Tick && tick != d.Tick + 1) ||
            !(radius >= 0 && radius <= 100) || (radius > 0 && !authority)) return false;
        const glm::vec3 delta = d.Axes * (d.Speed / d.Hz);
        const glm::vec3 movement = radius > 0 ? Sweep(*authority, d.Position, delta, radius, mask, d.Hz) : delta;
        d.Position += movement;
        d.Tick = tick;
        d.Applied = d.LastSample;
        if (d.Pressed)
        {
            if (d.Edges.size() == MaxSteps) d.Edges.pop_front();
            d.Edges.push_back({tick, d.Pressed});
            d.Pressed = 0;
        }
        if (d.Replay.size() == MaxSteps) d.Replay.pop_front();
        d.Replay.push_back({tick, delta});
        return true;
    }

    bool NetMotion::NextEdge(uint64_t& tick, uint32_t& pressed)
    {
        auto& queue = m_Data->Edges;
        if (queue.empty()) return false;
        tick = queue.front().Tick;
        pressed = queue.front().Pressed;
        queue.pop_front();
        return true;
    }

    bool NetMotion::Reconcile(uint64_t confirmed, const glm::vec3& position)
    {
        auto& d = *m_Data;
        if (confirmed <= d.Confirmed || confirmed > d.Tick || !Bounded(position) ||
            d.Replay.empty() || confirmed < d.Replay.front().Tick) return false;
        while (!d.Replay.empty() && d.Replay.front().Tick <= confirmed) d.Replay.pop_front();
        glm::vec3 result = position;
        for (const auto& step : d.Replay) result += step.Delta;
        d.Confirmed = confirmed;
        d.Correction = glm::distance(result, d.Position);
        Diagnostics::RecordCorrection(d.Correction);
        d.Position = result;
        return true;
    }

    glm::vec3 NetMotion::Position() const { return m_Data->Position; }
    uint64_t NetMotion::Tick() const { return m_Data->Tick; }
    uint32_t NetMotion::Sequence() const { return m_Data->Applied; }
    uint32_t NetMotion::PendingSteps() const { return uint32_t(m_Data->Replay.size()); }
    float NetMotion::LastCorrection() const { return m_Data->Correction; }

    bool NetMotion::Snapshot(uint64_t server, uint64_t arrival, const glm::vec3& position, bool teleport)
    {
        auto& d = *m_Data;
        if (!server || server > MaxTick || arrival > MaxTick || !Bounded(position) ||
            (!d.Remote.empty() && (server <= d.Remote.back().Tick || arrival < d.Arrival))) return false;
        if (teleport) d.Remote.clear();
        const double offset = double(server) - double(arrival);
        // Bound clock slewing so a delayed datagram cannot rewind the display.
        if (d.Remote.empty()) d.Offset = offset;
        else d.Offset += std::clamp((offset - d.Offset) * 0.125, -0.25, 0.25);
        d.Arrival = arrival;
        if (d.Remote.size() == 32) d.Remote.pop_front();
        d.Remote.push_back({server, position});
        return true;
    }

    double NetMotion::ClockOffset() const { return m_Data->Offset; }

    bool NetMotion::SampleRemote(double localTick, double delayTicks, glm::vec3& result) const
    {
        const auto& d = *m_Data;
        const auto& poses = d.Remote;
        if (poses.empty() || !(localTick >= 0 && localTick <= double(MaxTick)) ||
            !(delayTicks >= 0 && delayTicks <= MaxSteps)) return false;
        const double tick = localTick + d.Offset - delayTicks;
        if (poses.size() == 1 || tick <= double(poses.front().Tick))
        {
            result = poses.front().Position;
            return true;
        }
        for (size_t i = 1; i < poses.size(); ++i)
        {
            const auto& a = poses[i - 1];
            const auto& b = poses[i];
            if (tick > double(b.Tick)) continue;
            result = glm::mix(a.Position, b.Position, float((tick - double(a.Tick)) / double(b.Tick - a.Tick)));
            return true;
        }
        const auto& a = poses[poses.size() - 2];
        const auto& b = poses.back();
        glm::vec3 velocity = (b.Position - a.Position) * (float(d.Hz) / float(b.Tick - a.Tick));
        const float speed = glm::length(velocity);
        if (speed > d.Speed) velocity *= d.Speed / speed;
        result = b.Position + velocity * float(std::min(0.1, (tick - double(b.Tick)) / d.Hz));
        return true;
    }

    namespace
    {
        struct BoxPose
        {
            uint64_t Id;
            glm::vec3 Center, Half;
            glm::quat Inverse;
        };

        // Read live hierarchy TRS. Rendering may still hold a previous/interpolated pose.
        bool WorldPose(const entt::registry& registry, entt::entity entity, glm::mat4& world, glm::quat& rotation)
        {
            const auto& local = registry.get<TransformComponent>(entity);
            world = local.GetLocalMatrix();
            rotation = local.Rotation;
            unsigned depth = 0;
            while (const auto* h = registry.try_get<HierarchyComponent>(entity))
            {
                if (!h->InheritTransform || h->Parent == entt::null) break;
                if (++depth > 128 || !registry.valid(h->Parent)) return false;
                entity = h->Parent;
                if (const auto* t = registry.try_get<TransformComponent>(entity))
                {
                    world = t->GetLocalMatrix() * world;
                    rotation = t->Rotation * rotation;
                }
            }
            const float length = glm::length(rotation);
            if (!(length > 1e-6f && std::isfinite(length))) return false;
            rotation = glm::normalize(rotation);
            return Bounded(glm::vec3(world[3]));
        }

        bool Intersect(const BoxPose& box, const glm::vec3& eye, const glm::vec3& ray, float& distance)
        {
            const auto origin = box.Inverse * (eye - box.Center);
            const auto direction = box.Inverse * ray;
            float nearT = 0, farT = distance;
            for (int i = 0; i < 3; ++i)
            {
                if (std::abs(direction[i]) < 1e-8f)
                {
                    if (std::abs(origin[i]) > box.Half[i]) return false;
                    continue;
                }
                float a = (-box.Half[i] - origin[i]) / direction[i];
                float b = ( box.Half[i] - origin[i]) / direction[i];
                if (a > b) std::swap(a, b);
                nearT = std::max(nearT, a);
                farT = std::min(farT, b);
                if (nearT > farT) return false;
            }
            distance = nearT;
            return true;
        }
    }

    struct NetHistory::Data
    {
        struct Frame
        {
            uint64_t Tick;
            std::map<uint64_t, glm::vec3> Eyes;
            std::vector<BoxPose> Boxes;
        };
        uint32_t Window;
        std::map<uint64_t, glm::vec3> Tracked;
        std::deque<Frame> Frames;
        explicit Data(uint32_t hz) : Window(CheckHz(hz) / 4) {}
    };

    NetHistory::NetHistory(uint32_t hz) : m_Data(new Data(hz)) {}
    NetHistory::~NetHistory() { delete m_Data; }

    bool NetHistory::TrackEye(uint64_t shooter, const glm::vec3& localEye)
    {
        auto& eyes = m_Data->Tracked;
        if (!shooter || !Bounded(localEye, 100) || (eyes.size() >= MaxPlayers && !eyes.count(shooter))) return false;
        eyes[shooter] = localEye;
        return true;
    }

    void NetHistory::ForgetEye(uint64_t shooter)
    {
        m_Data->Tracked.erase(shooter);
        for (auto& frame : m_Data->Frames) frame.Eyes.erase(shooter);
    }

    bool NetHistory::Capture(const Scene& scene, uint64_t tick)
    {
        auto& d = *m_Data;
        if (!tick || tick > MaxTick || d.Tracked.empty() ||
            (!d.Frames.empty() && tick <= d.Frames.back().Tick)) return false;
        Data::Frame frame{tick, {}, {}};
        const auto& registry = scene.GetRegistry();
        for (auto e : registry.view<const UUIDComponent, const TransformComponent>())
        {
            const auto id = uint64_t(registry.get<UUIDComponent>(e).ID);
            const auto eye = d.Tracked.find(id);
            const auto* box = registry.try_get<BoxCollider3DComponent>(e);
            if ((!box && eye == d.Tracked.end()) || !scene.IsEntityInActiveDataLayers(e)) continue;
            glm::mat4 matrix(1);
            glm::quat rotation;
            if (!id || !WorldPose(registry, e, matrix, rotation)) return false;
            if (eye != d.Tracked.end())
            {
                const glm::vec3 position(matrix * glm::vec4(eye->second, 1));
                if (!Bounded(position)) return false;
                frame.Eyes.emplace(id, position);
            }
            const auto* body = registry.try_get<RigidBody3DComponent>(e);
            if (!box || (body && body->IsSensor)) continue;
            glm::vec3 scale;
            for (int i = 0; i < 3; ++i) scale[i] = glm::length(glm::vec3(matrix[i]));
            const glm::vec3 half = box->HalfExtents * scale;
            // BoxCollider3D offsets rotate with the body but are explicitly unscaled.
            const glm::vec3 center = glm::vec3(matrix[3]) + rotation * box->Offset;
            if (!Bounded(center) || !Bounded(half) || glm::any(glm::lessThanEqual(half, glm::vec3(0))) ||
                frame.Boxes.size() >= 8192) return false; // never retain a partial occlusion set
            frame.Boxes.push_back({id, center, half, glm::conjugate(rotation)});
        }
        while (!d.Frames.empty() && tick - d.Frames.front().Tick > d.Window) d.Frames.pop_front();
        d.Frames.push_back(std::move(frame));
        return true;
    }

    bool NetHistory::SampleHistory(uint64_t now, uint64_t tick, uint64_t shooter, const glm::vec3& direction,
                                   float range, uint64_t& hit, float& distance, glm::vec3& origin) const
    {
        hit = 0;
        distance = 0;
        origin = glm::vec3(0);
        const auto& d = *m_Data;
        if (!tick || tick > now || now > MaxTick || now - tick > d.Window ||
            !Bounded(direction) || glm::length(direction) < 1e-6f || !(range > 0 && range <= 1e6f))
            return false;
        auto frame = std::find_if(d.Frames.rbegin(), d.Frames.rend(),
                                  [tick](const auto& f) { return f.Tick == tick; });
        if (frame == d.Frames.rend()) return false;
        const auto it = frame->Eyes.find(shooter);
        if (it == frame->Eyes.end()) return false;
        origin = it->second;
        distance = range;
        const auto ray = glm::normalize(direction);
        for (const auto& box : frame->Boxes)
        {
            if (box.Id == shooter) continue;
            float candidate = distance;
            if (Intersect(box, origin, ray, candidate) && (!hit || candidate < distance || box.Id < hit))
            {
                hit = box.Id;
                distance = candidate;
            }
        }
        return true;
    }

    struct NetTurn::Data
    {
        struct Seat
        {
            uint32_t Player, Command = 0, Version = 0, Card = 0;
            std::vector<uint32_t> Hand;
        };
        std::vector<Seat> Seats;
        uint64_t Deadline = 0, Now = 0;
        uint32_t Duration = 0, Version = 0, Active = 0;

        Seat* Find(uint32_t player)
        {
            for (auto& seat : Seats) if (seat.Player == player) return &seat;
            return nullptr;
        }

        void Rotate(uint64_t count)
        {
            if (count > UINT32_MAX - Version) { Deadline = 0; return; }
            Version += uint32_t(count);
            uint32_t remaining = 0;
            for (const auto& seat : Seats) if (!seat.Hand.empty()) ++remaining;
            if (!remaining) { Deadline = 0; return; }
            // Reduce long stalls to at most a full circuit, including empty seats.
            count = (count - 1) % remaining + 1;
            while (count)
            {
                Active = (Active + 1) % uint32_t(Seats.size());
                if (!Seats[Active].Hand.empty()) --count;
            }
        }
    };

    NetTurn::NetTurn() : m_Data(new Data) {}
    NetTurn::~NetTurn() { delete m_Data; }

    bool NetTurn::Deal(uint32_t player, uint32_t card)
    {
        auto& d = *m_Data;
        if (d.Version || !player || !card) return false;
        auto* seat = d.Find(player);
        if (!seat)
        {
            if (d.Seats.size() >= MaxPlayers) return false;
            d.Seats.push_back({player, 0, 0, 0, {}});
            seat = &d.Seats.back();
        }
        if (seat->Hand.size() >= MaxCards) return false;
        seat->Hand.push_back(card);
        return true;
    }

    bool NetTurn::Start(uint64_t tick, uint32_t turnTicks)
    {
        auto& d = *m_Data;
        if (d.Version || d.Seats.size() < 2 || !turnTicks || tick > MaxTick - turnTicks) return false;
        d.Now = tick;
        d.Deadline = tick + turnTicks;
        d.Duration = turnTicks;
        d.Version = 1;
        return true;
    }

    void NetTurn::Advance(uint64_t tick)
    {
        auto& d = *m_Data;
        if (!d.Deadline || tick < d.Now || tick > MaxTick) return;
        d.Now = tick;
        if (tick < d.Deadline) return;
        const uint64_t count = 1 + (tick - d.Deadline) / d.Duration;
        d.Deadline += count * d.Duration;
        d.Rotate(count);
    }

    TurnResult NetTurn::Play(uint64_t tick, uint32_t player, uint32_t command, uint32_t version, uint32_t card)
    {
        auto& d = *m_Data;
        if (tick < d.Now || tick > MaxTick) return TurnResult::StaleVersion;
        Advance(tick);
        auto* seat = d.Find(player);
        if (!seat) return TurnResult::OutOfTurn;
        if (command && command == seat->Command && card == seat->Card && version == seat->Version)
            return TurnResult::Duplicate;
        if (!d.Deadline || tick > MaxTick - d.Duration) return TurnResult::Closed;
        if (d.Version != version) return TurnResult::StaleVersion;
        if (player != ActivePlayer()) return TurnResult::OutOfTurn;
        if (!command || command != seat->Command + 1) return TurnResult::InvalidSequence;
        auto it = std::find(seat->Hand.begin(), seat->Hand.end(), card);
        if (it == seat->Hand.end()) return TurnResult::MissingCard;
        seat->Hand.erase(it);
        seat->Command = command;
        seat->Version = version;
        seat->Card = card;
        d.Deadline = tick + d.Duration;
        d.Rotate(1);
        return TurnResult::Played;
    }

    uint32_t NetTurn::Version() const { return m_Data->Version; }
    uint64_t NetTurn::Deadline() const { return m_Data->Deadline; }
    uint32_t NetTurn::ActivePlayer() const
    {
        return m_Data->Deadline ? m_Data->Seats[m_Data->Active].Player : 0;
    }
    uint32_t NetTurn::CardCount(uint32_t owner) const
    {
        const auto* seat = m_Data->Find(owner);
        return seat ? uint32_t(seat->Hand.size()) : 0;
    }
    uint32_t NetTurn::Card(uint32_t viewer, uint32_t owner, uint32_t index) const
    {
        const auto* seat = m_Data->Find(owner);
        if (!seat || viewer != owner || index >= seat->Hand.size()) return 0;
        return seat->Hand[index];
    }
}
