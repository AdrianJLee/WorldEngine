#include "wldpch.h"
#include "World/Core/EngineHostMode.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Network/NetReplication.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Hierarchy.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>

namespace
{
    using namespace World;
    using namespace World::Network;
    using namespace World::Network::Wire;
    namespace fs = std::filesystem;

    void Check(bool condition, const char* expression, int line)
    {
        if (!condition) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
    }
#define CHECK(expr) Check(bool(expr), #expr, __LINE__)

    constexpr uint64_t Floor = 996000000000000003ull;
    constexpr uint64_t Door  = 996000000000000004ull;
    constexpr uint64_t Key   = 996000000000000005ull;
    constexpr uint64_t One   = 996000000000000006ull;
    constexpr uint64_t Two   = 996000000000000007ull;
    constexpr uint32_t AllFields = (1u << 10) - 1;

    TransformComponent& Pose(Scene& scene, uint64_t id)
    {
        return scene.GetEntityByUUID(id).GetComponent<TransformComponent>();
    }
    NetworkIdentityComponent& Policy(Scene& scene, uint64_t id)
    {
        return scene.GetEntityByUUID(id).GetComponent<NetworkIdentityComponent>();
    }
    void Matches(Scene& scene, uint64_t id, const TransformComponent& expected)
    {
        const auto& pose = Pose(scene, id);
        CHECK(glm::all(glm::lessThanEqual(glm::abs(pose.Location - expected.Location), glm::vec3(0.00051f))));
        CHECK(glm::all(glm::lessThanEqual(glm::abs(pose.Scale - expected.Scale), glm::vec3(0.00051f))));
        CHECK(std::abs(glm::dot(pose.Rotation, expected.Rotation)) > 0.999999f);
    }

    struct Packet
    {
        Bytes Data;
        Kind Type{};
        uint64_t Id = 0, Version = 0, Base = 0, Prototype = 0, Parent = 0;
        uint32_t Epoch = 0, Owner = 0, Mask = 0;
        Packet() = default;
        explicit Packet(const Bytes& bytes) : Data(bytes)
        {
            Reader in(Data);
            Type = Kind(in.U8());
            Epoch = in.U32();
            Id = in.U64();
            Version = in.U64();
            if (Type == Kind::Spawn)
            {
                Prototype = in.U64();
                Parent = in.U64();
            }
            if (Type == Kind::Transform || Type == Kind::Spawn)
            {
                Base = in.U64();
                Owner = in.U32();
                Mask = in.U32();
                for (unsigned i = 0; i < 10; ++i)
                    if (Mask & (1u << i)) in.U32();
            }
            in.End();
        }
        bool Full() const { return Type == Kind::Transform && !Base && Mask == AllFields; }
    };

    // Capture complete wire messages. Delivery, loss, retries and acknowledgements
    // are independent, just as on the ordered control and unordered state lanes.
    struct Link
    {
        Ref<Scene> Source, Replica;
        NetReplication Server, Client;
        uint32_t Epoch = 1, Player, Interval, Retry, Hz;
        uint64_t Tick = 0;

        Link(const Level::LevelPackage& package, WorldContext& context, uint32_t hz)
            : Source(package.Instantiate(context)), Replica(package.Instantiate(context)), Hz(hz)
        {
            CHECK(Source && Replica && Source != Replica);
            Player = Policy(*Source, One).Owner;
            CHECK(Player && Player != Policy(*Source, Two).Owner);
            const auto rate = Policy(*Source, Key).RateHz;
            CHECK(rate && hz);
            Interval = (hz + rate - 1) / rate;
            Retry = (hz + 1) / 2;
        }

        Packet Capture(uint64_t id, uint32_t player, bool accept = true)
        {
            Packet result;
            Server.SendTo(player, [&](const Bytes& data, bool realtime) {
                Packet packet(data);
                CHECK(packet.Epoch == Epoch && packet.Version == Tick);
                CHECK(realtime == (packet.Base != 0));
                if (packet.Id != id) return true;
                CHECK(result.Data.empty());
                result = packet;
                return accept;
            });
            return result;
        }
        Packet Next(uint64_t elapsed = 1, bool accept = true)
        {
            Tick += elapsed;
            Server.Begin(*Source, Tick, Epoch);
            return Capture(Key, Player, accept);
        }
        std::vector<Packet> Batch(uint64_t elapsed = 1, uint32_t viewer = 0)
        {
            Tick += elapsed;
            Server.Begin(*Source,Tick,Epoch);
            std::vector<Packet> result;
            size_t total=0;
            Server.SendTo(viewer?viewer:Player,[&](const Bytes& bytes,bool realtime) {
                auto& packet=result.emplace_back(bytes);
                CHECK(packet.Epoch==Epoch && packet.Version==Tick);
                CHECK(realtime==(packet.Base!=0));
                if(packet.Type==Kind::Spawn)
                    CHECK(!realtime && packet.Prototype && packet.Mask==AllFields && bytes.size()==93);
                total+=bytes.size();
                return true;
            });
            CHECK(result.size()<=256 && total<=48*1024);
            return result;
        }
        void Exchange(const std::vector<Packet>& batch)
        {
            for(const auto& packet:batch)
            {
                auto reply=Deliver(packet);
                if(packet.Type==Kind::Hide) { CHECK(reply.Data.empty()); continue; }
                CHECK(reply.Type==Kind::Ack);
                Confirm(reply);
            }
        }
        Packet Deliver(const Packet& packet)
        {
            Reader in(packet.Data);
            const auto kind = Kind(in.U8());
            CHECK(in.U32() == Epoch);
            Packet reply;
            Client.Receive(kind, in, 0, [&](const Bytes& data) {
                CHECK(reply.Data.empty());
                reply = Packet(data);
                CHECK(reply.Id == packet.Id && reply.Version == packet.Version && reply.Epoch == Epoch);
                return true;
            });
            Client.Apply(*Replica);
            return reply;
        }
        void Confirm(const Packet& reply)
        {
            Reader in(reply.Data);
            const auto kind = Kind(in.U8());
            CHECK(in.U32() == Epoch && (kind == Kind::Ack || kind == Kind::Resync));
            Server.Receive(kind, in, Player, [](const Bytes&) -> bool { throw std::logic_error("ack loop"); });
        }
        void Sync(const Packet& packet)
        {
            const auto ack = Deliver(packet);
            CHECK(ack.Type == Kind::Ack);
            Confirm(ack);
            Matches(*Replica, Key, Pose(*Source, Key));
            CHECK(Policy(*Replica, Key).Owner == Policy(*Source, Key).Owner);
        }
        void Invalid(const Packet& packet)
        {
            try { Deliver(packet); }
            catch (const std::invalid_argument&) { return; }
            throw std::runtime_error("malformed transform was accepted");
        }
    };

    void Recovery(Link& link)
    {
        auto& key = Pose(*link.Source, Key);
        const auto authored = key;
        const auto& door = Pose(*link.Source, Door);
        const auto lost = link.Next();
        CHECK(lost.Full());
        key.SetTransform(door.Location + authored.Scale, glm::angleAxis(glm::radians(35.0f), glm::vec3(0,1,0)),
                         authored.Scale * door.Scale);
        CHECK(link.Next(link.Retry - 1).Data.empty());
        const auto retry = link.Next();
        CHECK(retry.Full());
        auto invalid = retry;
        invalid.Data.pop_back();
        link.Invalid(invalid);
        invalid = retry;
        invalid.Data.push_back(0);
        link.Invalid(invalid);
        invalid = retry;
        // Rotation follows the three position fields in a complete snapshot.
        std::fill(invalid.Data.end() - 7*4, invalid.Data.end() - 3*4, 0);
        link.Invalid(invalid);
        Matches(*link.Replica, Key, authored);
        link.Sync(retry);
        CHECK(link.Deliver(lost).Data.empty());
        Matches(*link.Replica, Key, key);
        key.SetLocation(key.Location + glm::vec3(door.Scale.x,0,0));
        if (link.Interval > 1) CHECK(link.Next(link.Interval - 1).Data.empty());
        const auto delta = link.Next();
        CHECK(delta.Base == retry.Version && delta.Mask == 1 && delta.Data.size() < retry.Data.size());
        auto ack = link.Deliver(delta);
        CHECK(ack.Type == Kind::Ack);
        // Drop the first acknowledgement. A duplicate must be harmless and ACKed.
        link.Sync(delta);
        link.Confirm(ack);

        key.SetLocation(door.Location);
        const auto missing = link.Next(link.Interval);
        CHECK(missing.Base == delta.Version);
        link.Client.Reset(link.Epoch);
        const auto resync = link.Deliver(missing);
        CHECK(resync.Type == Kind::Resync);
        Matches(*link.Replica, Key, authored);
        link.Confirm(resync);
        link.Confirm(ack);
        const auto full = link.Next();
        CHECK(full.Full());
        link.Sync(full);

        key.SetLocation(authored.Location);
        const auto discarded = link.Next(link.Interval);
        CHECK(discarded.Base == full.Version);
        Policy(*link.Source, Key).Dormant = true;
        const auto repair = link.Next(link.Retry);
        CHECK(repair.Full());
        link.Sync(repair);
        CHECK(link.Deliver(discarded).Data.empty());
        key.SetLocation(door.Location);
        CHECK(link.Next(link.Retry).Data.empty());
        Policy(*link.Source, Key).Dormant = false;
        const auto wake = link.Next();
        CHECK(wake.Base == repair.Version);
        link.Sync(wake);
        auto late = link.Capture(Key, Policy(*link.Source, Two).Owner);
        CHECK(late.Full() && late.Version == wake.Version);
        link.Server.RemoveViewer(link.Player);
        auto reconnect = link.Capture(Key, link.Player);
        CHECK(reconnect.Full());
        link.Client.Reset(link.Epoch);
        link.Sync(reconnect);
    }

    void Permissions(Link& link)
    {
        auto& policy = Policy(*link.Source, Key);
        auto& key = Pose(*link.Source, Key);
        const auto original = key;
        const auto other = Policy(*link.Source, Two).Owner;
        key.SetLocation(Pose(*link.Source, One).Location);
        policy.Owner = link.Player;
        policy.Dormant = true;
        const auto mine = link.Next();
        link.Sync(mine);
        policy.Owner = other;
        const auto transferred = link.Next();
        CHECK(transferred.Full() && transferred.Owner == other);
        auto delayed = link.Deliver(transferred);
        CHECK(Policy(*link.Replica, Key).Owner == other);
        policy.Owner = link.Player;
        const auto returned = link.Next();
        CHECK(returned.Full() && returned.Owner == link.Player);
        link.Confirm(delayed);
        link.Sync(returned);
        CHECK(link.Deliver(transferred).Data.empty());
        CHECK(Policy(*link.Replica, Key).Owner == link.Player);
        CHECK(link.Next().Data.empty());

        policy.Dormant = false;
        key.SetLocation(Pose(*link.Source, Two).Location);
        auto inFlight = link.Next(link.Interval);
        CHECK(inFlight.Base == returned.Version);
        policy.OwnerOnly = true;
        policy.Owner = other;
        const auto blocked = link.Next(1, false);
        CHECK(blocked.Type == Kind::Hide);
        CHECK(!link.Server.Relevant(link.Player,Key));
        const auto hide = link.Next();
        CHECK(hide.Type == Kind::Hide);
        CHECK(link.Deliver(hide).Data.empty());
        CHECK(!link.Client.Resolve(*link.Replica,Key));
        Matches(*link.Replica, Key, original);
        CHECK(!Policy(*link.Replica, Key).Owner);
        CHECK(link.Deliver(inFlight).Data.empty() && link.Deliver(returned).Data.empty());
        CHECK(link.Deliver(hide).Data.empty());
        Matches(*link.Replica, Key, original);
        CHECK(link.Next(link.Retry).Data.empty());
        CHECK(link.Capture(Key, other).Full());
        policy.OwnerOnly = false;
        policy.Team = other;
        Policy(*link.Source, One).Team = link.Player;
        CHECK(link.Next().Data.empty());
        Policy(*link.Source, One).Team = other;
        const auto allowed = link.Next();
        CHECK(allowed.Full());
        link.Sync(allowed);
        CHECK(link.Server.Relevant(link.Player,Key));
        CHECK(link.Client.Resolve(*link.Replica,Key)==link.Replica->GetEntityByUUID(Key));
        CHECK(link.Deliver(hide).Data.empty());
        Matches(*link.Replica, Key, key);
        // Region is an additional permission, independent of distance and team.
        // Changing the viewer's region must cancel a grant without waiting for
        // the next rate-limited snapshot. A delayed grant cannot revive it.
        auto& viewer = Policy(*link.Source, One);
        policy.Region = other;
        auto outOfRegion = link.Next();
        CHECK(outOfRegion.Type == Kind::Hide);
        link.Deliver(outOfRegion);
        CHECK(link.Deliver(allowed).Data.empty());
        Matches(*link.Replica, Key, original);
        viewer.Region = link.Player;
        CHECK(link.Next().Data.empty());
        viewer.Region = policy.Region;
        auto reentered = link.Next();
        CHECK(reentered.Full());
        link.Sync(reentered);
        Matches(*link.Replica, Key, key);
        Policy(*link.Source, One).Team = 0;
        const auto revoke = link.Next();
        CHECK(revoke.Type == Kind::Hide);
        link.Deliver(revoke);
        CHECK(!Policy(*link.Replica, Key).Owner);
        Matches(*link.Replica, Key, original);
    }

    void Relevance(Link& link)
    {
        auto& scene = *link.Source;
        auto& key = Pose(scene, Key);
        auto& parent = Pose(scene, Door);
        auto& pawn = Pose(scene, One);
        auto& policy = Policy(scene, Key);
        const auto child = scene.GetEntityByUUID(Key);
        CHECK(Hierarchy::SetParent(scene.GetRegistry(), child, scene.GetEntityByUUID(Door)));
        const float localDistance = glm::distance(pawn.Location, key.Location);
        auto longest = [](glm::vec3 s) { return std::max({std::abs(s.x),std::abs(s.y),std::abs(s.z)}); };
        const float keyScale = longest(key.Scale);
        policy.Radius = localDistance / keyScale;
        const float radius = longest(parent.Scale * key.Scale) * policy.Radius;
        CHECK(radius > localDistance);
        const glm::vec3 axis(1,0,0);
        auto moveParent = [&](float fraction) {
            parent.SetLocation(pawn.Location + axis * (fraction * radius) - parent.Scale * key.Location);
            const auto world = glm::vec3((parent.GetLocalMatrix() * key.GetLocalMatrix())[3]);
            CHECK(std::abs(glm::distance(world,pawn.Location) - fraction*radius) < 0.0001f);
        };
        moveParent(1.1f);
        scene.EnsureWorldTransforms();
        CHECK(link.Next().Data.empty());
        moveParent(0.98f);
        const auto entry = link.Next();
        CHECK(entry.Full());
        link.Sync(entry);
        moveParent(1.02f);
        CHECK(link.Next(link.Interval).Data.empty());
        moveParent(1.1f);
        const auto exit = link.Next();
        CHECK(exit.Type == Kind::Hide);
        link.Deliver(exit);
        moveParent(1.02f);
        CHECK(link.Next().Data.empty());
        moveParent(0.98f);
        const auto again = link.Next();
        CHECK(again.Full());
        link.Sync(again);
        policy.Enabled = false;
        CHECK(link.Next().Type == Kind::Hide);
        policy.Enabled = true;
        policy.SyncTransform = false;
        CHECK(link.Next().Data.empty());
        policy.SyncTransform = true;
        CHECK(link.Next().Full());
        scene.SetActiveDataLayers(0);
        CHECK(link.Next().Type == Kind::Hide);
    }

    void Retirement(Link& link)
    {
        auto& scene = *link.Source;
        const auto original = Pose(scene, Key);
        auto& key = Pose(scene, Key);
        key.SetLocation(Pose(scene, Door).Location);
        const auto visible = link.Next();
        link.Sync(visible);
        CHECK(link.Server.PublicObject(Key));
        CHECK(!link.Server.Retire(Floor));
        CHECK(link.Server.Retire(Key) && !link.Server.Retire(Key));
        CHECK(!link.Server.Relevant(link.Player,Key) && !link.Server.Resolve(scene,Key));
        CHECK(!link.Server.PublicObject(Key));
        const auto hide = link.Next();
        CHECK(hide.Type == Kind::Hide);
        link.Deliver(hide);
        CHECK(link.Deliver(visible).Data.empty());
        Matches(*link.Replica, Key, original);
        CHECK(link.Next(link.Retry).Data.empty());
        CHECK(link.Capture(Key, Policy(scene,Two).Owner).Data.empty());
        link.Client.Reset(++link.Epoch);
        link.Tick = 0;
        const auto nextScene = link.Next();
        CHECK(nextScene.Epoch != visible.Epoch && nextScene.Full());
        link.Sync(nextScene);

        auto replace = [](Scene& target, TransformComponent pose) {
            Entity::DestroyEntity(&target, target.GetEntityByUUID(Key));
            auto fresh = Entity::CreateEntity(&target, "Replacement", UUID(Key));
            fresh.AddComponent<TransformComponent>(pose);
            fresh.AddComponent<NetworkIdentityComponent>().Dormant = true;
        };
        replace(*link.Replica, original);
        link.Client.Apply(*link.Replica);
        Matches(*link.Replica, Key, original);
        replace(scene, Pose(scene, Two));
        const auto replacement = link.Next();
        CHECK(replacement.Full());
        link.Sync(replacement);
        CHECK(link.Deliver(nextScene).Data.empty());
        Matches(*link.Replica, Key, Pose(scene, Two));
    }

    size_t Find(const std::vector<Packet>& batch,uint64_t id,Kind type)
    {
        for(size_t i=0;i<batch.size();++i)
            if(batch[i].Id==id && batch[i].Type==type) return i;
        throw std::runtime_error("missing packet for "+std::to_string(id));
    }

    void CheckClone(Scene& scene,uint64_t id,uint64_t prototype,uint64_t parent)
    {
        auto copy=scene.GetEntityByUUID(id), source=scene.GetEntityByUUID(prototype);
        CHECK(copy && source && copy!=source);
        CHECK(copy.GetComponent<TagComponent>().Tag==source.GetComponent<TagComponent>().Tag);
        const auto& visual=copy.GetComponent<MeshRendererComponent>();
        const auto& original=source.GetComponent<MeshRendererComponent>();
        CHECK(visual.Color==original.Color && visual.Primitive==original.Primitive);
        CHECK(copy.GetComponent<LevelEntityComponent>().DataLayerMask==
              source.GetComponent<LevelEntityComponent>().DataLayerMask);
        if(!parent) return;
        auto ancestor=scene.GetEntityByUUID(parent);
        CHECK(ancestor && copy.GetComponent<HierarchyComponent>().Parent==static_cast<entt::entity>(ancestor));
        const auto& children=Hierarchy::ChildrenOf(static_cast<const Scene&>(scene).GetRegistry(),ancestor);
        CHECK(std::count(children.begin(),children.end(),static_cast<entt::entity>(copy))==1);
    }

    void DynamicLifecycle(Link& link)
    {
        auto& scene=*link.Source;
        auto& replica=*link.Replica;
        auto& server=link.Server;
        const auto other=Policy(scene,Two).Owner;
        const auto authored=Pose(replica,Key);
        CHECK(!server.Spawn(scene,0) && !server.Spawn(scene,Floor) && !server.Spawn(scene,Key,0,Floor));
        Policy(scene,Key).Enabled=false;
        CHECK(!server.Spawn(scene,Key));
        Policy(scene,Key).Enabled=true;
        auto parent=server.Spawn(scene,Door);
        auto child=server.Spawn(scene,Key,0,parent);
        CHECK(parent && child && parent!=child && !server.Spawn(scene,child));
        CheckClone(scene,parent,Door,0);
        CheckClone(scene,child,Key,parent);
        auto& root=Pose(scene,parent);
        root.SetRotation(glm::angleAxis(glm::radians(35.0f),glm::vec3(0,1,0)));
        Pose(scene,child).SetLocation(Pose(scene,One).Location);
        const auto first=link.Batch();
        auto p=Find(first,parent,Kind::Spawn), c=Find(first,child,Kind::Spawn);
        CHECK(p<c && first[p].Prototype==Door && first[c].Prototype==Key && first[c].Parent==parent);
        CHECK(link.Deliver(first[c]).Type==Kind::Resync && !replica.GetEntityByUUID(child));
        auto bad=first[p];
        bad.Data.pop_back();
        link.Invalid(bad);
        bad=first[p];
        std::fill_n(bad.Data.begin()+21,8,0); // Zero prototype, otherwise a real authority packet.
        link.Invalid(bad);
        CHECK(!replica.GetEntityByUUID(parent));
        bool rejected=false;
        try
        {
            Reader in(first[p].Data);
            auto kind=Kind(in.U8());
            CHECK(in.U32()==link.Epoch);
            server.Receive(kind,in,link.Player,[](const Bytes&){return true;});
        }
        catch(const std::invalid_argument&) { rejected=true; }
        CHECK(rejected);
        link.Exchange(first);
        CHECK(server.Relevant(link.Player,child) && link.Client.Resolve(replica,child)==replica.GetEntityByUUID(child));
        CheckClone(replica,parent,Door,0);
        CheckClone(replica,child,Key,parent);
        Matches(replica,child,Pose(scene,child));
        replica.EnsureWorldTransforms();
        auto local=replica.GetEntityByUUID(child);
        const auto& world=local.GetComponent<WorldTransformComponent>().Matrix;
        const auto expected=root.GetLocalMatrix()*Pose(scene,child).GetLocalMatrix();
        CHECK(glm::distance(glm::vec3(world[3]),glm::vec3(expected[3]))<0.002f);
        CHECK(link.Deliver(first[c]).Type==Kind::Ack && replica.GetEntityByUUID(child)==local);

        Pose(scene,child).SetLocation(Pose(scene,Two).Location);
        const auto delta=link.Batch(link.Interval);
        CHECK(delta[Find(delta,child,Kind::Transform)].Base==first[c].Version);
        link.Exchange(delta);
        Matches(replica,child,Pose(scene,child));
        uint32_t previous=other;
        CHECK(server.TransferOwner(scene,child,link.Player,&previous) && !previous);
        auto handoff=link.Batch();
        CHECK(handoff[Find(handoff,child,Kind::Spawn)].Owner==link.Player);
        link.Exchange(handoff);
        CHECK(replica.GetEntityByUUID(child)==local && Policy(replica,child).Owner==link.Player);
        auto late=link.Batch(1,other);
        CHECK(Find(late,parent,Kind::Spawn)<Find(late,child,Kind::Spawn));
        link.Client.Reset(link.Epoch);
        CHECK(!replica.GetEntityByUUID(parent) && !replica.GetEntityByUUID(child));
        server.RemoveViewer(link.Player);
        auto reconnect=link.Batch();
        CHECK(Find(reconnect,parent,Kind::Spawn)<Find(reconnect,child,Kind::Spawn));
        link.Exchange(reconnect);
        CheckClone(replica,child,Key,parent);
        Matches(replica,child,Pose(scene,child));

        // The child is owned by this player. Both the distance gate and a
        // changed parent permission must still withdraw the entire subtree.
        auto& rule=Policy(scene,parent);
        const auto distance=glm::distance(root.Location,Pose(scene,One).Location);
        rule.Radius=distance/(2.0f*std::max({root.Scale.x,root.Scale.y,root.Scale.z}));
        server.Begin(scene,++link.Tick,link.Epoch);
        CHECK(!server.PublicObject(child) && !server.PublicObject(parent));
        auto refused=link.Capture(child,link.Player,false);
        CHECK(refused.Type==Kind::Hide && !server.Relevant(link.Player,child) && !server.Relevant(link.Player,parent));
        const auto leave=link.Batch();
        CHECK(Find(leave,child,Kind::Hide)<Find(leave,parent,Kind::Hide));
        link.Exchange(leave);
        CHECK(!replica.GetEntityByUUID(child) && !replica.GetEntityByUUID(parent));
        CHECK(link.Deliver(first[c]).Data.empty());
        rule.Radius=0;
        rule.OwnerOnly=true;
        CHECK(server.TransferOwner(scene,parent,other));
        CHECK(link.Batch().empty());
        rule.OwnerOnly=false;
        auto back=link.Batch();
        CHECK(Find(back,parent,Kind::Spawn)<Find(back,child,Kind::Spawn));
        link.Exchange(back);
        CheckClone(replica,child,Key,parent);
        std::vector<uint64_t> descendants;
        CHECK(server.Retire(parent,&descendants) && descendants==std::vector<uint64_t>{child});
        CHECK(!server.Retire(child) && !server.TransferOwner(scene,child,other));
        CHECK(!scene.GetEntityByUUID(child) && !scene.GetEntityByUUID(parent));
        link.Exchange(link.Batch());
        CHECK(!replica.GetEntityByUUID(child) && !replica.GetEntityByUUID(parent));
        CHECK(link.Deliver(back[Find(back,child,Kind::Spawn)]).Data.empty());
        CHECK(link.Deliver(back[Find(back,parent,Kind::Spawn)]).Data.empty());
        CHECK(!replica.GetEntityByUUID(child) && !replica.GetEntityByUUID(parent));
        Matches(replica,Key,authored);

        auto replacement=server.Spawn(scene,Key,other,Door);
        CHECK(replacement && replacement!=child);
        link.Exchange(link.Batch());
        CheckClone(replica,replacement,Key,Door);
        CHECK(server.TransferOwner(scene,One,other,&previous) && previous==link.Player);
        server.Reset(++link.Epoch);
        link.Client.Reset(link.Epoch);
        CHECK(Policy(scene,One).Owner==link.Player);
        for(auto* target:{&scene,&replica})
        {
            CHECK(!target->GetEntityByUUID(replacement));
            CHECK(Hierarchy::ChildrenOf(target->GetRegistry(),target->GetEntityByUUID(Door)).empty());
            Matches(*target,Key,authored);
        }
    }

    void DynamicRecovery(Link& link)
    {
        auto& scene=*link.Source;
        auto& replica=*link.Replica;
        const auto parent=link.Server.Spawn(scene,Door);
        const auto child=link.Server.Spawn(scene,Key,0,parent);
        CHECK(parent && child);
        Policy(scene,parent).Dormant=true;
        link.Exchange(link.Batch());
        link.Client.Reset(link.Epoch);
        Pose(scene,child).SetLocation(Pose(scene,One).Location);
        const auto batch=link.Batch(link.Interval);
        const auto& delta=batch[Find(batch,child,Kind::Transform)];
        CHECK(delta.Base && !replica.GetEntityByUUID(parent));
        const auto missing=link.Deliver(delta);
        CHECK(missing.Type==Kind::Resync && !replica.GetEntityByUUID(child));
        link.Confirm(missing);
        const auto repaired=link.Batch();
        CHECK(Find(repaired,parent,Kind::Spawn)<Find(repaired,child,Kind::Spawn));
        link.Exchange(repaired);
        CheckClone(replica,child,Key,parent);
        Matches(replica,child,Pose(scene,child));
        CHECK(link.Deliver(delta).Data.empty());

        // A conflicting local UUID must neither receive a remote transform
        // nor be destroyed by a later withdrawal of that remote object.
        const auto collision=link.Server.Spawn(scene,Door);
        CHECK(collision);
        auto local=Entity::CreateEntity(&replica,"Local player",UUID(collision));
        const auto placed=Pose(replica,One);
        const auto rule=Policy(replica,One);
        local.AddComponent<TransformComponent>(placed);
        local.AddComponent<NetworkIdentityComponent>(rule);
        link.Exchange(link.Batch());
        Matches(replica,collision,placed);
        CHECK(!link.Client.Resolve(replica,collision));
        CHECK(Policy(replica,collision).Owner==rule.Owner);
        CHECK(link.Server.Retire(collision));
        link.Exchange(link.Batch());
        CHECK(replica.GetEntityByUUID(collision)==local);
        Matches(replica,collision,placed);
    }

    void DynamicLimits(Link& link)
    {
        auto& scene=*link.Source;
        std::set<uint64_t> spawned,received;
        uint64_t parent=0;
        for(unsigned depth=1;depth<=32;++depth)
        {
            parent=link.Server.Spawn(scene,Key,0,parent);
            CHECK(parent && spawned.insert(parent).second);
        }
        CHECK(!link.Server.Spawn(scene,Key,0,parent));
        while(spawned.size()<512)
        {
            auto id=link.Server.Spawn(scene,Key);
            CHECK(id && spawned.insert(id).second);
        }
        CHECK(!link.Server.Spawn(scene,Key));
        for(unsigned pass=0;pass<3;++pass)
            for(const auto& packet:link.Batch())
            {
                if(packet.Type!=Kind::Spawn) continue;
                CHECK(!packet.Parent || received.count(packet.Parent));
                CHECK(received.insert(packet.Id).second);
            }
        CHECK(received==spawned);
        link.Server.Reset(++link.Epoch);
        for(auto id:spawned) CHECK(!scene.GetEntityByUUID(id));
    }

    void DynamicActiveScene(Link& link)
    {
        auto& scene=*link.Source;
        auto& replica=*link.Replica;
        scene.OnRuntimeStart();
        replica.OnRuntimeStart();
        auto root=link.Server.Spawn(scene,Door,link.Player);
        auto child=link.Server.Spawn(scene,Key,0,root);
        uint32_t previous=0;
        CHECK(root && child && link.Server.TransferOwner(scene,root,0,&previous) && previous==link.Player);
        CHECK(!scene.GetEntityByUUID(root) && !scene.GetEntityByUUID(child));
        scene.FlushStructuralChanges();
        CheckClone(scene,child,Key,root);
        CHECK(Policy(scene,root).Owner==0);
        link.Exchange(link.Batch());
        CHECK(!replica.GetEntityByUUID(root));
        CHECK(!link.Client.Resolve(replica,child));
        replica.FlushStructuralChanges();
        CheckClone(replica,child,Key,root);
        CHECK(link.Client.Resolve(replica,child)==replica.GetEntityByUUID(child));
        const auto pending=link.Server.Spawn(scene,Key);
        CHECK(pending && link.Server.Retire(pending));
        link.Server.RestoreLocalScene();
        link.Client.RestoreLocalScene();
        for(auto* target:{&scene,&replica})
        {
            target->FlushStructuralChanges();
            CHECK(!target->GetEntityByUUID(root) && !target->GetEntityByUUID(child) && !target->GetEntityByUUID(pending));
            CHECK(target->GetEntityByUUID(Key) && target->GetEntityByUUID(Door));
            target->OnRuntimeStop();
        }
    }

    void FieldInterest(Link& link)
    {
        auto& scene=*link.Source;
        auto& replica=*link.Replica;
        auto& rule=Policy(scene,Key);
        auto& viewer=Policy(scene,One);
        const auto other=Policy(scene,Two).Owner;
        rule.SyncTransform=Policy(replica,Key).SyncTransform=false;
        rule.Team=viewer.Team=link.Player;
        rule.Region=viewer.Region=other;
        const auto& key=Pose(scene,Key);
        const auto distance=glm::distance(key.Location,Pose(scene,One).Location);
        rule.Radius=distance*1.01f/std::max({key.Scale.x,key.Scale.y,key.Scale.z});
        const auto first=link.Batch();
        for(const auto& packet:first) CHECK(packet.Id!=Key);
        link.Exchange(first);
        auto relevant=[&]{return link.Server.Relevant(link.Player,Key);};
        CHECK(relevant() && !link.Server.Relevant(other,Key));
        CHECK(link.Client.Resolve(replica,Key)==replica.GetEntityByUUID(Key));
        CHECK(!link.Client.Resolve(replica,Floor));
        Policy(replica,Key).Enabled=false;
        CHECK(!link.Client.Resolve(replica,Key));
        Policy(replica,Key).Enabled=true;
        viewer.Team=other;
        CHECK(link.Batch().empty() && !relevant());
        viewer.Team=rule.Team;
        viewer.Region=link.Player;
        CHECK(link.Batch().empty() && !relevant());
        viewer.Region=rule.Region;
        CHECK(link.Batch().empty() && relevant());
        rule.Radius*=0.5f;
        CHECK(link.Batch().empty() && !relevant());
        rule.Radius=0;
        rule.OwnerOnly=true;
        rule.Owner=other;
        CHECK(link.Batch().empty() && !relevant());
        rule.Owner=link.Player;
        CHECK(link.Batch().empty() && relevant());
        CHECK(link.Server.Retire(Key) && !relevant() && link.Batch().empty());
    }

    void MeteredRecovery(Link& link)
    {
        auto& server=link.Server;
        auto& scene=*link.Source;
        const auto other=Policy(scene,Two).Owner;
        // Exactly one full preplaced pose, independently for each player.
        constexpr uint32_t baseline=1+4+8*3+4*2+4*10;
        server.SetBudget(baseline*link.Hz);
        server.Begin(scene,++link.Tick,link.Epoch);
        const auto rejected=link.Capture(One,link.Player,false);
        CHECK(rejected.Full() && rejected.Data.size()==baseline);
        CHECK(!server.Relevant(link.Player,One) && !server.Relevant(link.Player,Key));
        const auto blocked=server.Deferred(link.Player);
        CHECK(blocked && !server.Deferred(other));
        const auto accepted=link.Capture(One,link.Player);
        CHECK(accepted.Data==rejected.Data && server.Relevant(link.Player,One));
        CHECK(!server.Relevant(link.Player,Key) && server.Deferred(link.Player)==blocked);
        link.Exchange({accepted});
        CHECK(link.Batch(0).empty() && server.Deferred(link.Player)==blocked);
        const auto second=link.Batch(0,other);
        CHECK(second.size()==1 && second.front().Id==Two && second.front().Full());
        CHECK(server.Relevant(other,Two) && !server.Relevant(link.Player,Two));

        // With the real project's fixed clock the minimum budget earns less
        // than a 21-byte Hide in one step. Withdraw access before it fits.
        constexpr uint32_t minimum=1024;
        server.SetBudget(minimum);
        auto& pawn=Policy(scene,One);
        pawn.OwnerOnly=true;
        pawn.Owner=other;
        const auto hideSteps=(21*link.Hz+minimum-1)/minimum;
        CHECK(hideSteps>1);
        for(uint32_t i=1;i<hideSteps;++i)
        {
            CHECK(link.Batch().empty());
            CHECK(!server.Relevant(link.Player,One));
            CHECK(server.Deferred(link.Player)>blocked);
        }
        const auto hide=link.Batch();
        CHECK(hide.size()==1 && hide.front().Type==Kind::Hide && hide.front().Id==One);
        link.Exchange(hide);
        CHECK(!link.Client.Resolve(*link.Replica,One));
        pawn.Owner=link.Player;
        server.SetBudget(0);
        const auto recovered=link.Batch();
        CHECK(recovered[Find(recovered,One,Kind::Transform)].Full());
        link.Exchange(recovered);
        CHECK(link.Client.Resolve(*link.Replica,One) && server.Relevant(link.Player,One));
        CHECK(server.Deferred(link.Player)>blocked);
        server.RemoveViewer(link.Player);
        CHECK(!server.Deferred(link.Player) && !server.Relevant(link.Player,One));
    }

    void MeteredFairness(Link& link)
    {
        auto& scene=*link.Source;
        auto& server=link.Server;
        constexpr uint32_t rate=1024;
        server.SetBudget(rate);
        const auto parent=server.Spawn(scene,Door);
        const auto child=server.Spawn(scene,Key,link.Player,parent);
        CHECK(parent && child);
        Policy(scene,One).RateHz=120;
        auto& pawn=Pose(scene,One);
        const auto start=pawn.Location;
        const auto towardKey=glm::vec3(Pose(scene,Key).Location.x-start.x,0,0);
        CHECK(glm::length(towardKey)<glm::distance(Pose(scene,Door).Location,start));
        uint64_t bytes=0;
        std::map<uint64_t,uint64_t> first;
        bool delta=false;
        for(uint32_t step=1;step<=link.Hz;++step)
        {
            pawn.SetLocation(start+towardKey*(float(step)/link.Hz));
            const auto batch=link.Batch();
            for(const auto& packet:batch)
            {
                bytes+=packet.Data.size();
                CHECK(bytes*link.Hz<=uint64_t(step)*rate);
                if(first.empty()) CHECK(packet.Id==One);
                if(packet.Id==child) CHECK(first.count(parent));
                if(first.emplace(packet.Id,step).second)
                    CHECK(packet.Full() || packet.Type==Kind::Spawn);
                else if(packet.Id==One)
                {
                    CHECK(packet.Base && packet.Mask==1 && packet.Data.size()==41);
                    delta=true;
                }
                CHECK(server.Relevant(link.Player,packet.Id));
            }
            link.Exchange(batch);
            for(auto id:{One,Two,Door,Key,parent,child})
                CHECK(server.Relevant(link.Player,id)==(first.count(id)!=0));
        }
        CHECK(first.size()==6 && delta && server.Deferred(link.Player)>0);
        CHECK(first.at(Key)<first.at(Door) && first.at(parent)<first.at(child));
        CheckClone(*link.Replica,child,Key,parent);
        Matches(*link.Replica,child,Pose(scene,child));
        // Simulate a long gap in observation. More than a burst's worth of
        // new spawns are waiting and cannot all consume the backlog at once.
        for(unsigned i=0;i<6;++i) CHECK(server.Spawn(scene,Key));
        const auto burst=link.Batch(10*link.Hz);
        uint64_t burstBytes=0;
        for(const auto& packet:burst) burstBytes+=packet.Data.size();
        CHECK(burstBytes>0 && burstBytes<=rate/4 && burst.size()<6);
        server.RemoveViewer(link.Player);
        CHECK(link.Batch(0).empty()); // Late join gets one step, not the age of the match.
    }

    void Fairness(Link& link)
    {
        auto& scene = *link.Source;
        const auto model = Pose(scene, Key);
        auto rule = Policy(scene, Key);
        rule.RateHz = 120;
        const auto floor = Pose(scene, Floor);
        const uint64_t first = Two + 1;
        // Exceed a 48 KiB step with one-field deltas. All entries are copies of
        // the real collectible, biased toward low IDs by continuous movement.
        constexpr unsigned count = 1300;
        const uint64_t last = first+count-1;
        auto tail = Entity::CreateEntity(link.Replica.get(), "Collectible", UUID(last));
        tail.AddComponent<TransformComponent>(model);
        tail.AddComponent<NetworkIdentityComponent>(rule);
        std::vector<Entity> copies;
        for (unsigned i=0; i<count; ++i)
        {
            auto item = Entity::CreateEntity(&scene, "Collectible", UUID(first+i));
            item.AddComponent<TransformComponent>(model);
            item.AddComponent<NetworkIdentityComponent>(rule);
            copies.push_back(item);
        }
        std::set<uint64_t> seen;
        for (unsigned pass=0; pass<16 && seen.size()<count; ++pass)
        {
            for (auto& copy:copies)
            {
                auto& t = copy.GetComponent<TransformComponent>();
                t.SetLocation(model.Location + glm::vec3(floor.Scale.x * float(pass+1)/count,0,0));
            }
            link.Server.Begin(scene, ++link.Tick, link.Epoch);
            std::vector<Packet> queue;
            std::size_t bytes=0;
            link.Server.SendTo(link.Player, [&](const Bytes& payload, bool) {
                bytes += payload.size();
                queue.emplace_back(payload);
                return true;
            });
            CHECK(!queue.empty() && bytes<=48*1024);
            if (!pass) CHECK(queue.front().Id == One);
            for (const auto& packet:queue)
            {
                if (packet.Id>=first && seen.insert(packet.Id).second) CHECK(packet.Full());
                link.Confirm(link.Deliver(packet));
            }
        }
        CHECK(seen.size()==count);
        Matches(*link.Replica, last, Pose(scene,last));
    }
}

int main(int argc,char** argv)
{
    using namespace World;
    try
    {
        Log::Init();
        EngineEnvironment::SetHostMode(EngineHostMode::Headless);
        const auto root=argc>1?std::filesystem::path(argv[1]):std::filesystem::current_path();
        auto project=root/"templates/project-example";
        if (!std::filesystem::exists(project)) project=root/"projects/default";
        CHECK(PhysicsSettings::LoadFromProject(project));
        Gameplay::GameAppDesc desc;
        desc.ProjectId="replication";
        desc.FixedStepHz=PhysicsSettings::Get().FixedStepHz;
        Gameplay::GameApp::Create(desc);
        WorldContext context;
        Level::LevelPackage package;
        std::string error;
        if (!package.Load(project/"assets/scenes/NetworkCoop.wlevel",&error)) throw std::runtime_error(error);
        CHECK(package.FindEntity(Key) && package.FindEntity(Door) && package.FindEntity(One) && package.FindEntity(Two));
        for (auto run : {Recovery, Permissions, Relevance, Retirement, DynamicLifecycle, DynamicRecovery,
                         DynamicLimits, DynamicActiveScene, FieldInterest, MeteredRecovery, MeteredFairness, Fairness})
        {
            Link link(package,context,desc.FixedStepHz);
            run(link);
        }
        Gameplay::GameApp::Shutdown();
        std::printf("NetReplication passed: NetworkCoop, %u Hz, loss, permissions, field interest, retirement, dynamic hierarchy, active scenes, metering, fairness\n",
                    desc.FixedStepHz);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr,"NetReplication failed: %s\n",e.what());
        Gameplay::GameApp::Shutdown();
        return 1;
    }
}
