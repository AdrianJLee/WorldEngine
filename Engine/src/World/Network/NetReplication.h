#pragma once
#include "World/Core/Export.h"
#include "World/Network/NetWire.h"
#include "World/Scene/Entity.h"
#include <functional>
#include <map>
#include <memory>
#include <set>

namespace World { class Scene; }
namespace World::Network
{
    class NetReplication
    {
        struct Frame
        {
            uint64_t Version = 0;
            uint32_t Authority = 0;
            int32_t Transform[10]{};
        };
        struct Object
        {
            Frame Value;
            float Position[3]{};
            float Range = 0;
            uint32_t Source = 0, Team = 0, Region = 0, Interval = 1;
            bool OwnerOnly = false, Dormant = false;
        };
        struct View
        {
            Frame Base, Pending;
            uint64_t Last = 0, Parent = 0;
            uint32_t Source = 0;
        };
        struct Viewer
        {
            std::map<uint64_t,View> Views;
            uint64_t Cursor = 0;
        };
        struct LocalPose
        {
            Entity Target;
            glm::vec3 Position, Scale;
            glm::quat Rotation;
            uint64_t Version;
            uint32_t OriginalOwner;
        };
        struct Snapshot
        {
            Frame Value;
            uint64_t FullVersion;
        };
        // The scene command owns the pending source. Neither the scene nor its
        // callback retains the session or a pointer to a replication object.
        struct Instance
        {
            uint64_t Prototype=0, Parent=0;
            Entity Target;
            std::weak_ptr<Entity> PendingSource;
            Frame Initial;
        };
        using Instances=std::map<uint64_t,std::shared_ptr<Instance>>;
        Instances m_Spawned, m_Clones;
        std::map<uint64_t,std::pair<Entity,uint32_t>> m_OriginalOwners;
        uint64_t m_NextDynamic=0;
        uint64_t m_Tick=0;
        uint32_t m_Epoch=1, m_RetryTicks=1;
        std::map<uint64_t,Object> m_Objects;
        std::set<uint64_t> m_Retired;
        std::map<uint32_t,Viewer> m_Viewers;
        std::map<uint64_t,Snapshot> m_Remote;
        std::map<uint64_t,uint64_t> m_Hidden;
        uint64_t m_DiscardBefore=0;
        std::map<uint64_t,LocalPose> m_Applied;
        void Hide(uint64_t id,uint64_t version);
        static bool Create(Scene& scene,uint64_t id,const std::shared_ptr<Instance>& instance);
        static void ApplyFrame(Entity entity,const Frame& frame);
        void ApplyClone(Scene& scene,uint64_t id,Instance& instance);
    public:
        WLD_API void Reset(uint32_t epoch);
        WLD_API void RestoreLocalScene();
        uint32_t StreamingAnchorPriority(uint64_t object) const
        {
            if(!object || m_Retired.count(object)) return 0;
            const auto it=m_Spawned.find(object);
            return it==m_Spawned.end()?1u:it->second->Parent?0u:2u;
        }
        WLD_API uint64_t Spawn(Scene& scene,uint64_t prototype,uint32_t owner=0,uint64_t parent=0);
        WLD_API bool TransferOwner(Scene& scene,uint64_t object,uint32_t owner,uint32_t* previous=nullptr);
        WLD_API bool Retire(uint64_t object,std::vector<uint64_t>* descendants=nullptr);
        void RemoveViewer(uint32_t player) { m_Viewers.erase(player); }
        WLD_API void Begin(Scene& scene,uint64_t tick,uint32_t epoch);
        WLD_API void SendTo(uint32_t player,const std::function<bool(const Wire::Bytes&,bool)>& send);
        WLD_API void Receive(Wire::Kind kind,Wire::Reader& in,uint32_t player,const std::function<bool(const Wire::Bytes&)>& send);
        WLD_API void Apply(Scene& scene);
    };
}
