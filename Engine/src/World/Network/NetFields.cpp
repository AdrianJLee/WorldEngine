#include "World/Network/NetFields.h"
#include "World/Network/NetReplication.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Scene.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Runtime/GameApp.h"
#ifndef GLM_ENABLE_EXPERIMENTAL
#define GLM_ENABLE_EXPERIMENTAL
#endif
#include <glm/gtx/matrix_decompose.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <set>

namespace World::Network
{
    namespace
    {
        using namespace Wire;
        using K=Schema::Kind;
        constexpr size_t MaxValues=4096;
        struct Format { const char* Name; K Kind; unsigned Size; };
        constexpr Format Formats[]={
            {"bool",K::Bool,1},{"i32",K::Int32,4},{"u32",K::UInt32,4},
            {"float",K::Float,4},{"double",K::Double,8},
            {"vec2",K::Vec2,8},{"vec3",K::Vec3,12},{"vec4",K::Vec4,16},
            {"i8",K::Int8,1},{"u8",K::UInt8,1},{"i16",K::Int16,2},{"u16",K::UInt16,2},
            {"i64",K::Int64,8},{"u64",K::UInt64,8}
        };
        const Format* FindFormat(const std::string& name)
        {
            for(const auto& f:Formats) if(name==f.Name) return &f;
            return nullptr;
        }
        struct Access
        {
            uint32_t Component;
            const Schema::FieldSchema* Field;
        };
        Access ResolveField(Scene& scene,const FieldBinding& binding)
        {
            const auto* type=scene.GetContext().Schemas().Find(binding.Component);
            if(type && type->Id.Name==binding.Component && type->Storage)
                for(const auto& field:type->Fields)
                    if(field.Name==binding.Property)
                    {
                        const auto* tag=FieldBinding::TypeOf(*type,field);
                        if(tag && binding.Type==tag) return {type->Storage->ComponentId,&field};
                    }
            throw std::invalid_argument("incompatible network field "+binding.Path()+" ("+binding.Type+")");
        }

        template<class T> void Put(Bytes& out,T value)
        {
            if constexpr(std::is_floating_point_v<T>)
                if(!std::isfinite(value)) throw std::invalid_argument("nonfinite network field");
            using Bits=std::conditional_t<sizeof(T)==8,uint64_t,std::conditional_t<sizeof(T)==4,
                       uint32_t,std::conditional_t<sizeof(T)==2,uint16_t,uint8_t>>>;
            Bits raw{};
            std::memcpy(&raw,&value,sizeof(raw));
            for(size_t i=sizeof(raw);i;--i) out.push_back(uint8_t(raw>>(8*(i-1))));
        }
        template<class T> T Get(Reader& in)
        {
            using Bits=std::conditional_t<sizeof(T)==8,uint64_t,std::conditional_t<sizeof(T)==4,
                       uint32_t,std::conditional_t<sizeof(T)==2,uint16_t,uint8_t>>>;
            Bits raw{};
            for(size_t i=0;i<sizeof(T);++i) raw=Bits((raw<<8)|in.U8());
            T value;
            std::memcpy(&value,&raw,sizeof(raw));
            if constexpr(std::is_floating_point_v<T>)
                if(!std::isfinite(value)) throw std::invalid_argument("nonfinite network field");
            return value;
        }
        Bytes Encode(const Schema::Value& value)
        {
            Bytes out;
            std::visit([&](const auto& v){
                using T=std::decay_t<decltype(v)>;
                if constexpr(std::is_same_v<T,bool>) out.push_back(v?1:0);
                else if constexpr(std::is_arithmetic_v<T>) Put(out,v);
                else if constexpr(std::is_same_v<T,glm::vec2> || std::is_same_v<T,glm::vec3> ||
                                  std::is_same_v<T,glm::vec4>)
                    for(int i=0;i<v.length();++i) Put(out,v[i]);
                else throw std::invalid_argument("unsupported network field");
            },static_cast<const Schema::Value::Base&>(value));
            return out;
        }
        Schema::Value Decode(const FieldBinding& binding,const Bytes& data)
        {
            const auto* format=FindFormat(binding.Type);
            if(!format || data.size()!=format->Size) throw std::invalid_argument("invalid field size");
            Reader in(data);
            switch(format->Kind)
            {
            case K::Bool:
                if(data.front()>1) throw std::invalid_argument("invalid network boolean");
                return data.front()!=0;
            case K::Int8: return Get<int8_t>(in);
            case K::Int16: return Get<int16_t>(in);
            case K::Int32: return Get<int32_t>(in);
            case K::Int64: return Get<int64_t>(in);
            case K::UInt8: return Get<uint8_t>(in);
            case K::UInt16: return Get<uint16_t>(in);
            case K::UInt32: return Get<uint32_t>(in);
            case K::UInt64: return Get<uint64_t>(in);
            case K::Float: return Get<float>(in);
            case K::Double: return Get<double>(in);
            case K::Vec2: return glm::vec2{Get<float>(in),Get<float>(in)};
            case K::Vec3: return glm::vec3{Get<float>(in),Get<float>(in),Get<float>(in)};
            case K::Vec4: return glm::vec4{Get<float>(in),Get<float>(in),Get<float>(in),Get<float>(in)};
            default: throw std::invalid_argument("unsupported network field");
            }
        }
        void CheckRange(const Schema::FieldSchema& field,const Schema::Value& value)
        {
            if(!field.Meta.Min && !field.Meta.Max) return;
            auto check=[&](double n){
                if((field.Meta.Min && n<*field.Meta.Min) || (field.Meta.Max && n>*field.Meta.Max))
                    throw std::invalid_argument("network value outside Schema range: "+field.Name);
            };
            std::visit([&](const auto& v){
                using T=std::decay_t<decltype(v)>;
                if constexpr(std::is_arithmetic_v<T>) check(double(v));
                else if constexpr(std::is_same_v<T,glm::vec2> || std::is_same_v<T,glm::vec3> ||
                                  std::is_same_v<T,glm::vec4>)
                    for(int i=0;i<v.length();++i) check(v[i]);
            },static_cast<const Schema::Value::Base&>(value));
        }
        void Assign(Entity e,const Access& a,void* ptr,const Schema::Value& value)
        {
            if(Schema::ReadSchemaField(*a.Field,ptr)==value) return;
            if(!Schema::WriteSchemaField(*a.Field,ptr,value))
                throw std::invalid_argument("cannot apply network field "+a.Field->Name);
            e.GetScene()->MarkComponentChanged(a.Component);
        }
    }

    const char* FieldBinding::TypeOf(const Schema::TypeSchema& type,const Schema::FieldSchema& field)
    {
        if(!type.Storage || type.Category!=Schema::TypeCategory::Component || type.Core ||
           field.Collection!=Schema::CollectionKind::None || !field.Get || !field.Set ||
           field.Meta.Transient || field.Meta.ReadOnly || !field.Meta.AssetType.empty()) return nullptr;
        const auto id=type.Storage->ComponentId;
        if(id==entt::type_id<NetworkIdentityComponent>().hash() || id==entt::type_id<TransformComponent>().hash() ||
           id==entt::type_id<HierarchyComponent>().hash() || id==entt::type_id<UUIDComponent>().hash() ||
           id==entt::type_id<TagComponent>().hash()) return nullptr;
        for(const auto& f:Formats) if(f.Kind==field.K) return f.Name;
        return nullptr;
    }
    bool FieldBinding::Valid(uint32_t limit) const
    {
        const auto* f=FindFormat(Type);
        if(!f || limit<f->Size || Component.size()>96 || Property.size()>64) return false;
        auto identifier=[](const std::string& part) {
            const std::string chars="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
            return !part.empty() && chars.find(part.front())!=std::string::npos &&
                   part.find_first_not_of(chars+"0123456789")==part.npos;
        };
        if(!identifier(Property)) return false;
        size_t offset=0;
        while(true)
        {
            const auto end=Component.find("::",offset);
            if(!identifier(Component.substr(offset,end-offset))) return false;
            if(end==std::string::npos) return offset!=0;
            offset=end+2;
        }
    }
    void NetFields::Validate(Scene& scene,const Rules& rules) const
    {
        for(const auto& [id,b]:rules) ResolveField(scene,b);
    }

    void NetFields::Send(Scene& scene,const Rules& rules,const NetReplication& replicas,Cache& cache,
                         uint32_t player,uint32_t epoch,uint64_t tick,uint64_t& sequence,
                         const std::function<bool(const Bytes&)>& write)
    {
        if(rules.empty()) return;
        const auto* app=Gameplay::GameApp::TryGet();
        const auto hz=app?app->Desc().FixedStepHz:Gameplay::GameAppDesc{}.FixedStepHz;
        struct Candidate { Access Field; Entity Source; uint32_t Owner; };
        std::map<Key,Candidate> eligible;
        const auto& registry=static_cast<const Scene&>(scene).GetRegistry();
        const auto group=registry.view<const UUIDComponent,const NetworkIdentityComponent>();
        for(const auto& [id,b]:rules)
        {
            const auto a=ResolveField(scene,b);
            for(auto e:group)
            {
                const auto& policy=group.get<const NetworkIdentityComponent>(e);
                if(!policy.Enabled || (b.OwnerOnly && player!=policy.Owner)) continue;
                const uint64_t object=uint64_t(group.get<const UUIDComponent>(e).ID);
                Entity entity(&scene,e);
                if(!entity.HasComponent(a.Component) || !replicas.Relevant(player,object)) continue;
                if(eligible.size()>=MaxValues) throw std::length_error("too many relevant network fields");
                eligible.emplace(Key{object,id},Candidate{a,entity,policy.Owner});
            }
        }
        // Revocation is independent of update rate and dormancy. Never use
        // the manual late-join baseline for these recipient-specific fields.
        static_assert(5+12*MaxValues<=65536);
        Writer revoked(Kind::RevokeFields);
        revoked.U32(epoch);
        for(const auto& [key,value]:cache.Values)
            if(!eligible.count(key)) revoked.U64(key.first).U32(key.second);
        if(revoked.Data.size()>5)
        {
            if(!write(revoked.Data)) return;
            for(auto it=cache.Values.begin();it!=cache.Values.end();)
                if(!eligible.count(it->first)) it=cache.Values.erase(it);
                else ++it;
        }
        unsigned remaining=128;
        auto current=eligible.upper_bound(cache.Cursor);
        for(size_t count=eligible.size();remaining && count;--count)
        {
            if(current==eligible.end()) current=eligible.begin();
            const auto& [key,item]=*current++;
            cache.Cursor=key;
            auto entity=item.Source;
            const auto& policy=entity.GetComponent<NetworkIdentityComponent>();
            auto old=cache.Values.find(key);
            const uint32_t rate=std::clamp(policy.RateHz,1u,120u);
            const bool same=old!=cache.Values.end() && old->second.Source==uint32_t(entity)
                            && old->second.Owner==item.Owner && old->second.FieldOnly==!policy.SyncTransform;
            if(same && (policy.Dormant || tick-old->second.Tick<(hz+rate-1)/rate)) continue;
            auto value=Schema::ReadSchemaField(*item.Field.Field,entity.GetComponent(item.Field.Component));
            CheckRange(*item.Field.Field,value);
            auto data=Encode(value);
            if(same && old->second.Data==data) { old->second.Tick=tick; continue; }
            auto packet=Writer(Kind::AutoField).U32(epoch).U32(key.second).U64(key.first).U64(++sequence).U8(!policy.SyncTransform)
                          .Blob(data.data(),data.size()).Data;
            if(!write(packet)) return;
            cache.Values[key]={std::move(data),tick,item.Owner,uint32_t(entity),!policy.SyncTransform};
            --remaining;
        }
    }
    void NetFields::Receive(const FieldBinding& b,uint64_t object,uint32_t field,uint64_t sequence,bool fieldOnly,Bytes data)
    {
        if(!object || !sequence) throw std::invalid_argument("invalid bound field reference");
        Decode(b,data);
        const Key key{object,field};
        if(!m_Received.count(key) && m_Received.size()>=MaxValues*2)
            throw std::length_error("bound field receive limit");
        auto& entry=m_Received[key];
        if(sequence>entry.Sequence) entry={std::move(data),sequence,false,fieldOnly};
    }
    void NetFields::Forget(uint64_t object,uint32_t field)
    {
        for(auto it=m_Received.lower_bound({object,0});it!=m_Received.end() && it->first.first==object;++it)
            if(!field || it->first.second==field) it->second.Removed=true;
    }
    void NetFields::RestoreOne(Local& local)
    {
        auto e=local.Target;
        if(!e || e.GetScene()->IsPendingDestroy(e)) return;
        try
        {
            auto a=ResolveField(*e.GetScene(),local.Binding);
            if(auto* ptr=e.GetComponent(a.Component)) Assign(e,a,ptr,local.Original);
        }
        catch(const std::invalid_argument&) { /* module or schema already removed */ }
    }
    void NetFields::Restore()
    {
        for(auto& entry:m_Local) RestoreOne(entry.second);
        m_Local.clear();
        m_Received.clear();
    }
    void NetFields::Apply(Scene& scene,const Rules& rules,const NetReplication& replicas,const Notify& notify)
    {
        for(auto it=m_Received.begin();it!=m_Received.end();)
        {
            const auto key=it->first;
            const auto& entry=it->second;
            const auto& binding=rules.at(key.second);
            auto target=entry.Removed?Entity{}:replicas.Resolve(scene,key.first,entry.FieldOnly);
            auto known=m_Local.find(key);
            if(known!=m_Local.end() && (target!=known->second.Target || entry.Removed))
            {
                RestoreOne(known->second);
                m_Local.erase(known);
                notify(key.first,key.second,entry.Sequence,nullptr);
            }
            if(entry.Removed) { it=m_Received.erase(it); continue; }
            ++it;
            if(!target) continue; // deferred spawn or streamed-out component
            auto a=ResolveField(scene,binding);
            auto* ptr=target.GetComponent(a.Component);
            if(!ptr)
            {
                if(m_Local.erase(key)) notify(key.first,key.second,entry.Sequence,nullptr);
                continue;
            }
            auto value=Decode(binding,entry.Data);
            CheckRange(*a.Field,value);
            auto local=m_Local.find(key);
            if(local==m_Local.end())
                local=m_Local.emplace(key,Local{target,binding,Schema::ReadSchemaField(*a.Field,ptr)}).first;
            Assign(target,a,ptr,value);
            if(entry.Sequence!=local->second.Applied)
            {
                local->second.Applied=entry.Sequence;
                notify(key.first,key.second,entry.Sequence,&entry.Data);
            }
        }
    }

    std::string PublicPoseSample(Scene& scene,const NetReplication& replicas,uint64_t tick)
    {
        const auto& reg=static_cast<const Scene&>(scene).GetRegistry();
        auto group=reg.view<const NetworkIdentityComponent,const UUIDComponent,const TransformComponent>();
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out<<std::setprecision(9)<<",\"poseTick\":"<<tick<<",\"poses\":[";
        unsigned count=0;
        for(auto handle:group)
        {
            const auto object=uint64_t(group.get<const UUIDComponent>(handle).ID);
            if(!replicas.PublicObject(object)) continue;
            auto current=handle;
            glm::mat4 matrix(1.0f);
            bool visible=false,inherit=true;
            for(unsigned depth=0;depth<=512 && reg.valid(current);++depth)
            {
                const auto* t=reg.try_get<TransformComponent>(current);
                if(!t || scene.IsPendingDestroy(current) || !scene.IsEntityInActiveDataLayers(current)
                   || Entity(&scene,current).IsEditorOnly()) break;
                if(const auto* policy=reg.try_get<NetworkIdentityComponent>(current))
                    if(!policy->Enabled || !policy->SyncTransform || policy->OwnerOnly ||
                       policy->Team || policy->Region || policy->Radius!=0) break;
                if(inherit) matrix=t->GetLocalMatrix()*matrix;
                const auto* link=reg.try_get<HierarchyComponent>(current);
                if(!link || link->Parent==entt::null) {visible=true;break;}
                // Disabling spatial inheritance does not grant permission to record a child.
                inherit=inherit && link->InheritTransform;
                current=link->Parent;
            }
            glm::vec3 pos,scale,skew;
            glm::vec4 perspective;
            glm::quat rotation;
            if(!visible || !glm::decompose(matrix,scale,rotation,pos,skew,perspective)) continue;
            auto finite=[](const auto& v,int n){
                for(int i=0;i<n;++i) if(!std::isfinite(v[i])) return false;
                return true;
            };
            if(!finite(pos,3) || !finite(scale,3) || !finite(rotation,4)) continue;
            if(++count>64) break;
            if(count>1) out<<',';
            out<<"{\"object\":\""<<object<<"\",\"p\":["<<pos.x<<','<<pos.y<<','<<pos.z
               <<"],\"q\":["<<rotation.x<<','<<rotation.y<<','<<rotation.z<<','<<rotation.w
               <<"],\"s\":["<<scale.x<<','<<scale.y<<','<<scale.z<<"]}";
        }
        out<<"],\"posesTruncated\":"<<(count>64?"true":"false");
        return out.str();
    }
}
