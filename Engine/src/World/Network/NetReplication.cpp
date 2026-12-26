#include "World/Network/NetReplication.h"

#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Scene.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

namespace World::Network
{
    using namespace Wire;
    namespace
    {
        constexpr uint32_t All = (1u<<10)-1;
        constexpr uint32_t MaxObjects = 8192;
        constexpr uint32_t MaxDynamic = 512;
        constexpr uint32_t MaxDynamicDepth = 32;
        constexpr uint32_t MaxRetired = 65536;
        constexpr uint32_t StepBytes = 48*1024;
        constexpr uint32_t StepPackets = 256;
        constexpr int PositionScale = 1000;
        constexpr int RotationScale = 1000000;

        bool Quantize(float value, int32_t& dest, int scale=PositionScale)
        {
            double v=std::round(double(value)*scale);
            if(!std::isfinite(v) || std::abs(v)>2147483647.0) return false;
            dest=int32_t(v);
            return true;
        }
        double DistanceSquared(const float* a,const float* b)
        {
            double sum=0;
            for(int i=0;i<3;++i) {double d=double(a[i])-b[i];sum+=d*d;}
            return sum;
        }

        // Several fixed steps can run in one render frame. The render transform
        // cache may predate the latest physics step or a move of an ancestor.
        bool CurrentWorld(const entt::registry& registry,entt::entity e,glm::mat4& world)
        {
            for(unsigned depth=0;depth<=512;++depth)
            {
                const auto* t=registry.try_get<TransformComponent>(e);
                if(!t) return false;
                world=t->GetLocalMatrix()*world;
                const auto* parent=registry.try_get<HierarchyComponent>(e);
                if(!parent || !parent->InheritTransform || parent->Parent==entt::null) return true;
                e=parent->Parent;
                if(!registry.valid(e)) return false;
            }
            return false;
        }
        bool ValidRotation(const int32_t* values)
        {
            double lengthSquared=0;
            for(int i=0;i<4;++i)
            {
                const double v=double(values[3+i])/RotationScale;
                lengthSquared+=v*v;
            }
            return std::abs(lengthSquared-1.0)<=0.01;
        }

        bool EncodePose(const TransformComponent& t,int32_t* values)
        {
            for(int i=0;i<3;++i)
                if(!Quantize(t.Location[i],values[i]) || !Quantize(t.Scale[i],values[7+i])) return false;
            for(int i=0;i<4;++i)
                if(!Quantize(t.Rotation[i],values[3+i],RotationScale)) return false;
            return ValidRotation(values);
        }

        bool Live(Entity entity,uint64_t id)
        {
            return entity && !entity.GetScene()->IsPendingDestroy(entity) && entity.HasComponent<UUIDComponent>() &&
                   uint64_t(entity.GetComponent<UUIDComponent>().ID)==id;
        }

        bool NetworkSource(Entity entity)
        {
            if(!entity || !entity.HasComponent<NetworkIdentityComponent>() ||
               !entity.HasComponent<TransformComponent>() || entity.IsEditorOnly()) return false;
            const auto& rule=entity.GetComponent<NetworkIdentityComponent>();
            int32_t pose[10];
            return rule.Enabled && rule.SyncTransform && std::isfinite(rule.Radius) && rule.Radius>=0 &&
                   EncodePose(entity.GetComponent<TransformComponent>(),pose);
        }

        void RemoveClone(Entity entity,uint64_t id)
        {
            if(!Live(entity,id)) return;
            Scene& scene=*entity.GetScene();
            // RequestDestroy alone does not unlink the parent's runtime child
            // list. Queue the unlink first, while the handle still names us.
            if(entity.HasComponent<HierarchyComponent>())
                scene.DeferStructuralChange([entity](Scene& target) {
                    if(entity && entity.GetScene()==&target) Hierarchy::ClearParent(target.GetRegistry(),entity);
                });
            scene.DestroyEntity(entity);
        }
    }

    bool NetReplication::Create(Scene& scene,uint64_t id,const std::shared_ptr<Instance>& instance)
    {
        auto source=scene.GetEntityByUUID(instance->Prototype);
        if(!NetworkSource(source) || scene.GetEntityByUUID(id)) return false;
        auto request=std::make_shared<Entity>(source);
        instance->PendingSource=request;
        auto create=[weak=std::weak_ptr<Instance>(instance),request,id](Scene& target) {
            auto state=weak.lock();
            if(!state || !Live(*request,state->Prototype) || request->GetScene()!=&target ||
               !NetworkSource(*request) || target.GetEntityByUUID(id)) return;
            auto parent=target.GetEntityByUUID(state->Parent);
            if(state->Parent && !NetworkSource(parent)) return;
            std::optional<Scene::ScriptWriteScope> write;
            if(target.IsActive() && !target.IsInsideScriptWriteScope()) write.emplace(target);
            auto& source=*request;
            auto name=source.HasComponent<TagComponent>()
                ? StringPool::Get().NameOf(source.GetComponent<TagComponent>().Tag) : std::string("Network entity");
            auto copy=Entity::CreateEntity(&target,name,UUID(id));
            try
            {
                // Schema storage also covers game DLL and Luau slot components.
                // Never copy local ECS handles or runtime child lists over the wire.
                copy.AddComponent<TransformComponent>(source.GetComponent<TransformComponent>());
                for(const auto* schema:target.GetContext().Schemas().List(Schema::TypeCategory::Component))
                {
                    if(!schema || !schema->Storage || !schema->Storage->Copy) continue;
                    const auto type=schema->Storage->ComponentId;
                    if(type==entt::type_id<UUIDComponent>().hash() || type==entt::type_id<TagComponent>().hash() ||
                       type==entt::type_id<TransformComponent>().hash() || type==entt::type_id<HierarchyComponent>().hash())
                        continue;
                    if(source.HasComponent(type)) schema->Storage->Copy(&copy,&source);
                }
                if(!copy.HasComponent<NetworkIdentityComponent>())
                    throw std::logic_error("network identity is not registered");
                if(source.HasComponent<HierarchyComponent>())
                    copy.AddComponent<HierarchyComponent>().InheritTransform=source.GetComponent<HierarchyComponent>().InheritTransform;
                if(parent && !Hierarchy::SetParent(target.GetRegistry(),copy,parent))
                    throw std::logic_error("invalid network parent");
                copy.GetComponent<NetworkIdentityComponent>().Owner=state->Initial.Authority;
                if(state->Initial.Version) ApplyFrame(copy,state->Initial);
                state->Target=copy;
            }
            catch(...)
            {
                RemoveClone(copy,id);
                throw;
            }
        };
        if(scene.IsActive() && !scene.IsInsideScriptWriteScope())
            return scene.DeferStructuralChange(std::move(create));
        create(scene);
        return Live(instance->Target,id);
    }

    uint64_t NetReplication::Spawn(Scene& scene,uint64_t prototype,uint32_t owner,uint64_t parent)
    {
        scene.AssertOwnerThread();
        if(!prototype || m_Spawned.size()>=MaxDynamic || m_Retired.size()>=MaxRetired ||
           m_Spawned.count(prototype) || m_Retired.count(prototype) || m_Retired.count(parent)) return 0;
        auto source=scene.GetEntityByUUID(prototype);
        if(!NetworkSource(source) || !scene.IsEntityInActiveDataLayers(source)) return 0;
        unsigned depth=1;
        for(auto ancestor=parent;ancestor;)
        {
            auto it=m_Spawned.find(ancestor);
            if(it==m_Spawned.end())
            {
                if(!NetworkSource(scene.GetEntityByUUID(ancestor))) return 0;
                break;
            }
            auto& node=*it->second;
            if(++depth>MaxDynamicDepth || (node.PendingSource.expired() &&
               (!Live(node.Target,ancestor) || node.Target.GetScene()!=&scene))) return 0;
            ancestor=node.Parent;
        }
        // A slot is never recycled. Each session starts at a fresh UUID and
        // continues advancing across scene epochs and failed reservations.
        if(!m_NextDynamic) m_NextDynamic=uint64_t(UUID());
        uint64_t id;
        do { id=++m_NextDynamic; }
        while(!id || scene.GetEntityByUUID(id) || m_Retired.count(id) || m_Spawned.count(id));
        auto instance=std::make_shared<Instance>();
        instance->Prototype=prototype;
        instance->Parent=parent;
        instance->Initial.Authority=owner;
        if(!Create(scene,id,instance)) return 0;
        m_Spawned.emplace(id,std::move(instance));
        return id;
    }

    bool NetReplication::TransferOwner(Scene& scene,uint64_t id,uint32_t owner,uint32_t* previous)
    {
        scene.AssertOwnerThread();
        if(!id || m_Retired.count(id)) return false;
        auto dynamic=m_Spawned.find(id);
        if(dynamic!=m_Spawned.end())
        {
            auto& spawn=*dynamic->second;
            if(auto queued=spawn.PendingSource.lock())
            {
                if(!*queued || queued->GetScene()!=&scene) return false;
                if(previous) *previous=spawn.Initial.Authority;
                spawn.Initial.Authority=owner;
                return true;
            }
            if(!Live(spawn.Target,id) || spawn.Target.GetScene()!=&scene) return false;
        }
        auto entity=scene.GetEntityByUUID(id);
        if(!Live(entity,id) || entity.IsEditorOnly() || !entity.HasComponent<NetworkIdentityComponent>()) return false;
        auto& rule=entity.GetComponent<NetworkIdentityComponent>();
        if(!rule.Enabled || ((dynamic!=m_Spawned.end() || rule.SyncTransform) && !NetworkSource(entity))) return false;
        if(dynamic==m_Spawned.end()) m_OriginalOwners.try_emplace(id,entity,rule.Owner);
        if(previous) *previous=rule.Owner;
        rule.Owner=owner;
        // An ownership change may also replace a team's observation anchor.
        if(auto obj=m_Objects.find(id);obj!=m_Objects.end() && obj->second.Value.Authority!=owner)
        {
            obj->second.Value.Authority=owner;
            ++m_Sample;
        }
        return true;
    }

    void NetReplication::RestoreLocalScene()
    {
        // Disconnect can occur between fixed steps. Do not let the last
        // remote override become the authored baseline of a resumed session.
        for(auto& [id,pose]:m_Applied)
        {
            auto& e=pose.Target;
            if(!e || e.GetScene()->IsPendingDestroy(e) || !e.HasComponent<UUIDComponent>() ||
               uint64_t(e.GetComponent<UUIDComponent>().ID)!=id) continue;
            if(e.HasComponent<NetworkIdentityComponent>())
                e.GetComponent<NetworkIdentityComponent>().Owner=pose.OriginalOwner;
            if(e.HasComponent<TransformComponent>())
                e.GetComponent<TransformComponent>().SetTransform(pose.Position,pose.Rotation,pose.Scale);
        }
        m_Applied.clear();
        for(auto& [id,original]:m_OriginalOwners)
            if(Live(original.first,id) && original.first.HasComponent<NetworkIdentityComponent>())
                original.first.GetComponent<NetworkIdentityComponent>().Owner=original.second;
        m_OriginalOwners.clear();
        for(auto* instances:{&m_Clones,&m_Spawned})
        {
            for(auto& [id,instance]:*instances) RemoveClone(instance->Target,id);
            instances->clear();
        }
        m_Remote.clear();
    }

    void NetReplication::Reset(uint32_t epoch)
    {
        RestoreLocalScene();
        m_Epoch=epoch;
        m_Tick=m_Sample=m_DiscardBefore=0;
        m_Objects.clear();
        m_Retired.clear();
        m_Viewers.clear();
        m_Hidden.clear();
    }

    void NetReplication::SetBudget(uint32_t bytesPerSecond)
    {
        const auto rate=bytesPerSecond?std::clamp(bytesPerSecond,1024u,16777216u):0u;
        if(rate==m_Budget) return;
        // Never convert unused legacy step capacity into metered credit.
        if(!m_Budget) for(auto& entry:m_Viewers) entry.second.Credits=0;
        m_Budget=rate;
    }

    uint64_t NetReplication::Deferred(uint32_t player) const
    {
        const auto it=m_Viewers.find(player);
        return it==m_Viewers.end()?0:it->second.Deferred;
    }

    bool NetReplication::PublicObject(uint64_t id) const
    {
        for(unsigned depth=0;id && depth<=MaxDynamicDepth;++depth)
        {
            const auto found=m_Objects.find(id);
            if(found==m_Objects.end() || m_Retired.count(id)) return false;
            const auto& obj=found->second;
            if(!obj.SyncTransform || obj.OwnerOnly || obj.Team || obj.Region || obj.Range!=0) return false;
            const auto clone=m_Spawned.find(id);
            if(clone==m_Spawned.end() || !clone->second->Parent) return true;
            id=clone->second->Parent;
        }
        return false;
    }

    bool NetReplication::Relevant(uint32_t player,uint64_t id) const
    {
        const auto viewer=m_Viewers.find(player);
        if(viewer==m_Viewers.end() || !m_Sample) return false;
        const auto& views=viewer->second.Views;
        for(unsigned depth=0;id && depth<=MaxDynamicDepth;++depth)
        {
            auto object=m_Objects.find(id);
            auto view=views.find(id);
            if(object==m_Objects.end() || view==views.end() || view->second.Admitted!=m_Sample) return false;
            // Preplaced identities with transform sync disabled have a local
            // baseline in the level. Dynamic dependencies always need a pose.
            if(!object->second.SyncTransform) return !depth && !view->second.Last;
            if(!view->second.Matches(object->second)) return false;
            id=view->second.Parent;
            if(!id) return true;
        }
        return false;
    }

    Entity NetReplication::Resolve(Scene& scene,uint64_t id,bool fieldOnly) const
    {
        // An ordered field-only baseline may follow withdrawal of a pose.
        // Keep the tombstone for late transforms and never bypass clone checks.
        if(!id || m_Retired.count(id) || (m_Hidden.count(id) && !fieldOnly)) return {};
        if(fieldOnly && (m_Clones.count(id) || m_Spawned.count(id) || m_Remote.count(id))) return {};
        Entity entity;
        // Never fall back to a same-UUID local object while a clone is pending
        // or its creation was refused because the UUID was already occupied.
        if(auto clone=m_Clones.find(id);clone!=m_Clones.end()) entity=clone->second->Target;
        else if(auto spawn=m_Spawned.find(id);spawn!=m_Spawned.end()) entity=spawn->second->Target;
        else entity=scene.GetEntityByUUID(id);
        if(!Live(entity,id) || entity.GetScene()!=&scene || entity.IsEditorOnly() ||
           !entity.HasComponent<NetworkIdentityComponent>() || !entity.GetComponent<NetworkIdentityComponent>().Enabled ||
           !scene.IsEntityInActiveDataLayers(entity)) return {};
        return entity;
    }

    bool NetReplication::Retire(uint64_t id,std::vector<uint64_t>* descendants)
    {
        if(!id || m_Retired.count(id)) return false;
        if(!m_Spawned.count(id) && !m_Objects.count(id) && std::none_of(m_Spawned.begin(),m_Spawned.end(),
            [id](const auto& entry){return entry.second->Parent==id;}) && std::none_of(m_Viewers.begin(),m_Viewers.end(),
            [id](const auto& entry){return entry.second.Views.count(id)!=0;})) return false;
        std::vector<uint64_t> tree{id};
        for(std::size_t index=0;index<tree.size();++index)
            for(const auto& [child,instance]:m_Spawned)
                if(instance->Parent==tree[index]) tree.push_back(child);
        for(auto it=tree.rbegin();it!=tree.rend();++it)
        {
            const auto current=*it;
            if(auto spawn=m_Spawned.find(current);spawn!=m_Spawned.end())
            {
                RemoveClone(spawn->second->Target,current);
                m_Spawned.erase(spawn);
            }
            if(descendants && current!=id) descendants->push_back(current);
            m_Retired.insert(current);
            if(auto obj=m_Objects.find(current);obj!=m_Objects.end())
            {
                if(obj->second.Value.Authority) ++m_Sample; // The observation anchor may have gone.
                m_Objects.erase(obj);
            }
        }
        return true;
    }
    void NetReplication::Begin(Scene& scene,uint64_t tick,uint32_t epoch)
    {
        if(epoch!=m_Epoch) Reset(epoch);
        if(!tick || tick<m_Tick) return;
        m_Tick=tick;
        ++m_Sample;
        m_Objects.clear();
        const auto* app=Gameplay::GameApp::TryGet();
        m_FixedHz=app?app->Desc().FixedStepHz:Gameplay::GameAppDesc{}.FixedStepHz;
        m_RetryTicks=std::max(1u,(m_FixedHz+1)/2);
        const auto& registry=static_cast<const Scene&>(scene).GetRegistry();
        // Local destruction or streaming may have invalidated a dependency
        // outside NetSession. Never bind a replacement ECS handle by accident.
        std::vector<uint64_t> orphans;
        for(auto& [id,instance]:m_Spawned)
        {
            if(!instance->PendingSource.expired()) continue;
            auto target=instance->Target;
            if(!Live(target,id) || target.GetScene()!=&scene) { orphans.push_back(id); continue; }
            auto* link=registry.try_get<HierarchyComponent>(target);
            const auto parent=link?link->Parent:entt::null;
            if(instance->Parent ? !Live(Entity(&scene,parent),instance->Parent) : parent!=entt::null)
                orphans.push_back(id);
        }
        for(auto id:orphans) Retire(id);
        auto view=registry.view<const NetworkIdentityComponent,const UUIDComponent>();
        if(!view.size_hint()) return;
        for(auto e:view)
        {
            const auto& policy=registry.get<NetworkIdentityComponent>(e);
            if(!policy.Enabled || m_Objects.size()>=MaxObjects || Entity(&scene,e).IsEditorOnly()) continue;
            auto id=uint64_t(registry.get<UUIDComponent>(e).ID);
            if(!id || m_Retired.count(id) || scene.IsPendingDestroy(e) ||
               !scene.IsEntityInActiveDataLayers(e) || (!policy.SyncTransform && m_Spawned.count(id))) continue;
            const auto* t=registry.try_get<TransformComponent>(e);
            if(!t && (policy.SyncTransform || policy.Radius!=0)) continue;
            Object obj;
            obj.Source=static_cast<uint32_t>(e);
            obj.OwnerOnly=policy.OwnerOnly;
            obj.Team=policy.Team;
            obj.Region=policy.Region;
            obj.Dormant=policy.Dormant;
            obj.SyncTransform=policy.SyncTransform;
            auto rate=std::clamp(policy.RateHz,1u,120u);
            obj.Interval=std::max(1u,(m_FixedHz+rate-1)/rate);
            glm::mat4 matrix(1.0f);
            if(t && !CurrentWorld(registry,e,matrix)) continue;
            float scale=0;
            bool valid=std::isfinite(policy.Radius) && policy.Radius>=0;
            for(int i=0;i<3;++i)
            {
                const float axis=glm::length(glm::vec3(matrix[i]));
                if(!std::isfinite(axis)) valid=false;
                scale=std::max(scale,axis);
                obj.Position[i]=matrix[3][i];
                valid=valid && std::isfinite(obj.Position[i]);
            }
            if(!valid || (obj.SyncTransform && !EncodePose(*t,obj.Value.Transform))) continue;
            obj.Range=std::min(100000.0f,policy.Radius)*scale;
            if(!std::isfinite(obj.Range)) continue;
            if(policy.Radius>0 && obj.Range==0) obj.Range=std::numeric_limits<float>::min();
            obj.Value.Version=tick;
            obj.Value.Authority=policy.Owner;
            m_Objects.emplace(id,obj);
        }
    }

    void NetReplication::SendTo(uint32_t player,const std::function<bool(const Bytes&,bool)>& send)
    {
        if(!player || !m_Tick) return;
        auto& state=m_Viewers[player];
        auto& views=state.Views;
        const bool firstPass=state.GrantTick!=m_Tick;
        if(firstPass)
        {
            // A new connection earns one step, even when joining an old match.
            // Clamp elapsed time before multiplication after a long suspension.
            const auto steps=state.GrantTick?std::min<uint64_t>(m_Tick-state.GrantTick,m_FixedHz):1;
            state.GrantTick=m_Tick;
            state.Packets=StepPackets;
            if(m_Budget) state.Credits+=steps*m_Budget;
            else state.Credits=uint64_t(StepBytes)*m_FixedHz;
        }
        if(m_Budget)
        {
            const auto burst=std::max<uint64_t>(m_Budget,uint64_t(m_Budget)*m_FixedHz/4);
            state.Credits=std::min({state.Credits,burst,uint64_t(StepBytes)*m_FixedHz});
        }

        auto anchor=std::find_if(m_Objects.begin(),m_Objects.end(),[&](const auto& entry) {
            return entry.second.SyncTransform && entry.second.Value.Authority==player &&
                   StreamingAnchorPriority(entry.first)==1;
        });
        if(anchor==m_Objects.end())
            anchor=std::find_if(m_Objects.begin(),m_Objects.end(),[&](const auto& entry) {
                return entry.second.Value.Authority==player && StreamingAnchorPriority(entry.first)==2;
            });
        auto visible=[&](uint64_t id,const Object& obj)
        {
            const auto old=views.find(id);
            // Finish a queued withdrawal before regranting the same UUID.
            if(old!=views.end() && old->second.Last && !old->second.Admitted) return false;
            if(obj.Value.Authority==player) return true;
            if(obj.OwnerOnly) return false;
            if(anchor==m_Objects.end()) return !obj.Team && !obj.Region && obj.Range==0;
            if(obj.Team && obj.Team!=anchor->second.Team) return false;
            if(obj.Region && obj.Region!=anchor->second.Region) return false;
            // Waiting for the first baseline does not grant exit hysteresis.
            const bool wasVisible=old!=views.end() && (old->second.Last || !obj.SyncTransform);
            const double radius=obj.Range*(wasVisible?1.05:1.0);
            return !radius || DistanceSquared(obj.Position,anchor->second.Position)<=radius*radius;
        };
        auto permitted=[&](uint64_t id,const Object& object)
        {
            if(!visible(id,object)) return false;
            // An owned child never grants access to a private parent.
            for(auto it=m_Spawned.find(id);it!=m_Spawned.end() && it->second->Parent;it=m_Spawned.find(id))
            {
                id=it->second->Parent;
                auto ancestor=m_Objects.find(id);
                if(ancestor==m_Objects.end() || !ancestor->second.SyncTransform || !visible(id,ancestor->second))
                    return false;
            }
            return true;
        };
        auto mask=[&](const View& view,const Object& obj)->uint32_t
        {
            if(view.Last==m_Tick) return 0;
            if(!view.Matches(obj)) return All;
            if(view.Pending.Version) return m_Tick-view.Last>=m_RetryTicks?All:0;
            if(obj.Dormant || m_Tick-view.Last<obj.Interval) return 0;
            uint32_t diff=0;
            for(int i=0;i<10;++i)
                if(obj.Value.Transform[i]!=view.Base.Transform[i]) diff|=1u<<i;
            return diff;
        };

        // Evaluate every permission before touching either transport lane.
        // A full bucket or a rejected Hide cannot extend field access.
        struct Candidate { uint64_t Id, Priority; double Distance; };
        static_assert(sizeof(Candidate)==24 && offsetof(Candidate,Id)==0 &&
                      offsetof(Candidate,Priority)==8 && offsetof(Candidate,Distance)==16);
        std::vector<Candidate> due;
        const auto ownerBoost=std::max(1u,m_FixedHz/8);
        for(const auto& [id,obj]:m_Objects)
        {
            if(!permitted(id,obj)) continue;
            auto& view=views[id];
            if(!obj.SyncTransform && view.Last) continue; // Withdraw the old pose first.
            view.Admitted=m_Sample;
            if(!obj.SyncTransform || !mask(view,obj)) { view.WaitingSince=0; continue; }
            if(!view.WaitingSince) view.WaitingSince=m_Tick;
            const auto age=m_Tick-view.WaitingSince;
            const double distance=anchor==m_Objects.end()?0:DistanceSquared(obj.Position,anchor->second.Position);
            due.push_back({id,age+(obj.Value.Authority==player?ownerBoost:0),distance});
        }
        std::vector<std::pair<unsigned,uint64_t>> withdraw;
        for(auto it=views.begin();it!=views.end();)
        {
            auto& view=it->second;
            if(view.Admitted==m_Sample) { ++it; continue; }
            if(!view.Last) { it=views.erase(it); continue; }
            view.Admitted=view.WaitingSince=0;
            unsigned depth=0;
            for(auto parent=view.Parent;parent && views.count(parent);parent=views.at(parent).Parent) ++depth;
            withdraw.emplace_back(depth,it->first);
            ++it;
        }

        std::size_t remaining=withdraw.size()+due.size();
        auto emit=[&](const Bytes& bytes,bool realtime)
        {
            const auto cost=bytes.size()*m_FixedHz;
            if(!state.Packets || cost>state.Credits || !send(bytes,realtime)) return false;
            --state.Packets;
            state.Credits-=cost;
            --remaining;
            return true;
        };
        // Withdraw children first, even across multiple fixed steps.
        std::sort(withdraw.rbegin(),withdraw.rend());
        for(const auto& item:withdraw)
        {
            auto hide=Writer(Kind::Hide).U32(m_Epoch).U64(item.second).U64(m_Tick).Data;
            if(!emit(hide,false))
            {
                if(firstPass) state.Deferred+=remaining;
                return;
            }
            views.erase(item.second);
        }

        // The ownership advantage is finite. Old work outranks fresh work,
        // then prefer nearer objects and rotate equal-distance UUIDs.
        std::sort(due.begin(),due.end(),[&](const Candidate& a,const Candidate& b) {
            if(a.Priority!=b.Priority) return a.Priority>b.Priority;
            if(a.Distance!=b.Distance) return a.Distance<b.Distance;
            if((a.Id>state.Cursor)!=(b.Id>state.Cursor)) return a.Id>state.Cursor;
            return a.Id<b.Id;
        });
        auto transmit=[&](auto&& self,uint64_t id)->bool
        {
            auto& view=views.at(id);
            const auto spawn=m_Spawned.find(id);
            const uint64_t parent=spawn==m_Spawned.end()?0:spawn->second->Parent;
            if(parent && !Relevant(player,parent) && (!self(self,parent) || !Relevant(player,parent))) return false;
            if(!view.WaitingSince) return true; // Already sent as a dependency.
            const auto& obj=m_Objects.at(id);
            const bool current=view.Matches(obj);
            const bool full=!current || view.Pending.Version;
            // A->B->A while B is in flight must replace B even on a dormant object.
            Frame next=obj.Dormant && current && view.Pending.Version?view.Pending:obj.Value;
            next.Version=m_Tick;
            const auto diff=mask(view,obj);
            const bool create=full && spawn!=m_Spawned.end();
            Writer out(create?Kind::Spawn:Kind::Transform);
            out.U32(m_Epoch).U64(id).U64(m_Tick);
            if(create) out.U64(spawn->second->Prototype).U64(parent);
            out.U64(full?0:view.Base.Version).U32(next.Authority).U32(diff);
            for(int i=0;i<10;++i)
                if(diff&(1u<<i)) out.U32(uint32_t(next.Transform[i]));
            if(!emit(out.Data,!full)) return false;
            view.Pending=next;
            view.Last=m_Tick;
            view.Parent=parent;
            view.Source=obj.Source;
            view.WaitingSince=0;
            state.Cursor=id;
            return true;
        };
        // Reserve leftover credit for the oldest blocked packet. Otherwise
        // continuous small deltas can consume every refill before a Spawn fits.
        for(const auto& candidate:due)
            if(!transmit(transmit,candidate.Id)) break;
        if(firstPass) state.Deferred+=remaining;
    }

    void NetReplication::Hide(uint64_t id,uint64_t version)
    {
        auto prev=m_Remote.find(id);
        if(prev!=m_Remote.end() && prev->second.Value.Version>version) return;
        auto gone=m_Hidden.find(id);
        if(gone!=m_Hidden.end() && gone->second>=version) return;
        if(gone==m_Hidden.end() && m_Hidden.size()>=MaxObjects)
        {
            // Full baselines and hides share the ordered control lane. Compact
            // older tombstones without allowing an old realtime packet through.
            m_DiscardBefore=std::max(m_DiscardBefore,version);
            for(auto it=m_Hidden.begin();it!=m_Hidden.end();)
                if(it->second<m_DiscardBefore) it=m_Hidden.erase(it);
                else ++it;
            if(m_Hidden.size()>=MaxObjects) throw std::invalid_argument("excess retirements");
        }
        m_Hidden[id]=version;
        if(prev!=m_Remote.end()) m_Remote.erase(prev);
        if(auto clone=m_Clones.find(id);clone!=m_Clones.end())
        {
            RemoveClone(clone->second->Target,id);
            m_Clones.erase(clone);
        }
    }

    void NetReplication::Receive(Kind kind,Reader& in,uint32_t player,const std::function<bool(const Bytes&)>& send)
    {
        auto id=in.U64(),version=in.U64();
        if(!id || !version) throw std::invalid_argument("invalid network object");
        if(kind==Kind::Ack || kind==Kind::Resync)
        {
            in.End();
            auto it=m_Viewers.find(player);
            if(it==m_Viewers.end()) return;
            auto entry=it->second.Views.find(id);
            if(entry==it->second.Views.end()) return;
            auto& v=entry->second;
            if(version!=v.Pending.Version) return;
            v.Base=kind==Kind::Ack?v.Pending:Frame{};
            v.Pending={};
            if(kind==Kind::Resync)
            {
                // The client may have lost the entire chain while only the
                // child moved. A dormant parent would otherwise never resend.
                auto ancestor=it->second.Views.find(v.Parent);
                while(ancestor!=it->second.Views.end())
                {
                    auto& parent=ancestor->second;
                    parent.Base={};
                    parent.Pending={};
                    ancestor=it->second.Views.find(parent.Parent);
                }
            }
            return;
        }
        if(player) throw std::invalid_argument("replication control from a player");
        if(kind==Kind::Hide)
        {
            in.End();
            Hide(id,version);
            return;
        }
        const bool spawning=kind==Kind::Spawn;
        if(!spawning && kind!=Kind::Transform) throw std::invalid_argument("unknown replication packet");
        const uint64_t prototype=spawning?in.U64():0;
        const uint64_t parent=spawning?in.U64():0;
        const auto base=in.U64();
        const auto owner=in.U32(), mask=in.U32();
        if(spawning && (!prototype || prototype==id || parent==id || base))
            throw std::invalid_argument("invalid dynamic object");
        if(base>=version || (mask&~All)!=0 || !mask || (!base && mask!=All))
            throw std::invalid_argument("invalid transform baseline or field mask");

        auto prev=m_Remote.find(id);
        auto value=base && prev!=m_Remote.end()?prev->second.Value:Frame{};
        value.Authority=owner;
        value.Version=version;
        for(int i=0;i<10;++i) if(mask&(1u<<i)) value.Transform[i]=int32_t(in.U32());
        in.End();

        auto gone=m_Hidden.find(id);
        if((gone!=m_Hidden.end() && gone->second>=version) ||
           (prev==m_Remote.end() && version<m_DiscardBefore)) return;
        auto reply=[&](Kind type){send(Writer(type).U32(m_Epoch).U64(id).U64(version).Data);};
        if(prev!=m_Remote.end() && prev->second.Value.Version>=version)
        {
            if(prev->second.Value.Version==version) reply(Kind::Ack);
            return;
        }
        if(base && (prev==m_Remote.end() || prev->second.Value.Version!=base ||
                    prev->second.Value.Authority!=owner))
        {
            reply(Kind::Resync);
            return;
        }
        if(!ValidRotation(value.Transform)) throw std::invalid_argument("invalid transform rotation");
        if(prev==m_Remote.end() && m_Remote.size()>=MaxObjects) throw std::invalid_argument("object limit");
        auto clone=m_Clones.find(id);
        if(spawning)
        {
            if(m_Clones.count(prototype) || (clone==m_Clones.end() && prev!=m_Remote.end()) ||
               (clone!=m_Clones.end() && (clone->second->Prototype!=prototype || clone->second->Parent!=parent)))
                throw std::invalid_argument("dynamic identity mismatch");
            if(parent && !m_Remote.count(parent))
            {
                reply(Kind::Resync);
                return;
            }
            unsigned depth=1;
            for(auto ancestor=m_Clones.find(parent);ancestor!=m_Clones.end();ancestor=m_Clones.find(ancestor->second->Parent))
                if(++depth>MaxDynamicDepth || ancestor->first==id)
                    throw std::invalid_argument("invalid dynamic hierarchy");
            if(clone==m_Clones.end())
            {
                if(m_Clones.size()>=MaxDynamic) throw std::invalid_argument("dynamic object limit");
                auto instance=std::make_shared<Instance>();
                instance->Prototype=prototype;
                instance->Parent=parent;
                clone=m_Clones.emplace(id,std::move(instance)).first;
            }
        }
        else if(!base && clone!=m_Clones.end()) throw std::invalid_argument("missing dynamic identity");
        if(clone!=m_Clones.end()) clone->second->Initial=value;
        const uint64_t fullVersion=base?prev->second.FullVersion:version;
        m_Remote[id]={value,fullVersion};
        m_Hidden.erase(id);
        reply(Kind::Ack);
    }

    void NetReplication::ApplyFrame(Entity entity,const Frame& frame)
    {
        glm::vec3 position{},scale{};
        glm::quat rotation{};
        for(int i=0;i<3;++i)
        {
            position[i]=frame.Transform[i]/float(PositionScale);
            scale[i]=frame.Transform[7+i]/float(PositionScale);
        }
        for(int i=0;i<4;++i) rotation[i]=frame.Transform[3+i]/float(RotationScale);
        entity.GetComponent<NetworkIdentityComponent>().Owner=frame.Authority;
        entity.GetComponent<TransformComponent>().SetTransform(position,glm::normalize(rotation),scale);
    }

    void NetReplication::ApplyClone(Scene& scene,uint64_t id,Instance& instance)
    {
        if(!instance.PendingSource.expired()) return;
        auto target=instance.Target;
        if(Live(target,id) && target.GetScene()==&scene)
        {
            if(target.HasComponent<NetworkIdentityComponent>() && target.HasComponent<TransformComponent>())
                ApplyFrame(target,instance.Initial);
            return;
        }
        if(instance.Parent)
        {
            if(!m_Remote.count(instance.Parent)) return;
            auto parent=m_Clones.find(instance.Parent);
            if(parent!=m_Clones.end())
            {
                auto& node=*parent->second;
                if(!Live(node.Target,instance.Parent)) ApplyClone(scene,instance.Parent,node);
                if(node.PendingSource.expired() && !Live(node.Target,instance.Parent)) return;
            }
        }
        // Collision with a local UUID, or an absent streamed prototype, must
        // never turn a Spawn into an override of a different local entity.
        if(!m_Clones.count(instance.Prototype)) Create(scene,id,m_Clones.at(id));
    }

    void NetReplication::Apply(Scene& scene)
    {
        // A Hide withdraws a network override, including the old owner's
        // permission. It must not delete the creator's preplaced entity.
        for(auto it=m_Applied.begin();it!=m_Applied.end();)
        {
            auto& pose=it->second;
            auto remote=m_Remote.find(it->first);
            auto& target=pose.Target;
            const bool valid=target && target.GetScene()==&scene && !scene.IsPendingDestroy(target) &&
                target.HasComponent<UUIDComponent>() && uint64_t(target.GetComponent<UUIDComponent>().ID)==it->first;
            if(valid && pose.Version && remote!=m_Remote.end()) { ++it; continue; }
            if(valid)
            {
                m_OriginalOwners.try_emplace(it->first,target,pose.OriginalOwner);
                if(target.HasComponent<NetworkIdentityComponent>()) target.GetComponent<NetworkIdentityComponent>().Owner=0;
                if(target.HasComponent<TransformComponent>())
                    target.GetComponent<TransformComponent>().SetTransform(pose.Position,pose.Rotation,pose.Scale);
            }
            else if(remote!=m_Remote.end() && remote->second.FullVersion<=pose.Version)
            {
                // A local handle was recycled. Deltas for the former instance
                // cannot be applied to a replacement with the same UUID.
                Hide(it->first,remote->second.Value.Version);
            }
            it=m_Applied.erase(it);
        }
        if(m_Remote.empty()) return;
        for(auto& [id,clone]:m_Clones) ApplyClone(scene,id,*clone);
        const auto& registry=static_cast<const Scene&>(scene).GetRegistry();
        for(auto handle:registry.view<const NetworkIdentityComponent,const TransformComponent,const UUIDComponent>())
        {
            const auto id=uint64_t(registry.get<UUIDComponent>(handle).ID);
            auto remote=m_Remote.find(id);
            if(remote==m_Remote.end() || m_Clones.count(id) || scene.IsPendingDestroy(handle)) continue;
            Entity entity(&scene,handle);
            auto& rule=entity.GetComponent<NetworkIdentityComponent>();
            if(!rule.Enabled || !rule.SyncTransform) continue;
            const auto& frame=remote->second.Value;
            auto& transform=entity.GetComponent<TransformComponent>();
            auto entry=m_Applied.try_emplace(id,LocalPose{entity,transform.Location,transform.Scale,
                                                        transform.Rotation,frame.Version,rule.Owner});
            entry.first->second.Version=frame.Version;
            ApplyFrame(entity,frame);
        }
    }
}
