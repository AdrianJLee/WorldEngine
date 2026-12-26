#pragma once
#include "World/Network/NetWire.h"
#include "World/Scene/Entity.h"
#include "World/Schema/Schema.h"
#include <functional>
#include <map>

namespace World::Network
{
    class NetReplication;

    // Canonical field names and types are declared locally. No storage id,
    // offset, function or property path is ever supplied by a network peer.
    struct FieldBinding
    {
        std::string Component, Property, Type;
        bool OwnerOnly = false;
        std::string Path() const { return Component + "." + Property; }
        WLD_API bool Valid(uint32_t limit) const;
        // Also used by the editor when listing eligible fields.
        WLD_API static const char* TypeOf(const Schema::TypeSchema&, const Schema::FieldSchema&);
    };

    class NetFields
    {
    public:
        using Rules = std::map<uint32_t,FieldBinding>;
        using Key = std::pair<uint64_t,uint32_t>;
        using Notify = std::function<void(uint64_t,uint32_t,uint64_t,const Wire::Bytes*)>;
        struct Cache
        {
            struct Sent { Wire::Bytes Data; uint64_t Tick; uint32_t Owner, Source; bool FieldOnly; };
            std::map<Key,Sent> Values;
            Key Cursor{};
        };

        // Resolve accessors on the game thread, never retain a schema pointer
        // across script reloads, module changes or a fixed step.
        void Validate(Scene& scene,const Rules& rules) const;
        void Send(Scene&,const Rules&,const NetReplication&,Cache&,uint32_t player,
                  uint32_t epoch,uint64_t tick,uint64_t& sequence,
                  const std::function<bool(const Wire::Bytes&)>& write);
        void Receive(const FieldBinding&,uint64_t object,uint32_t field,uint64_t sequence,bool fieldOnly,Wire::Bytes data);
        void Forget(uint64_t object,uint32_t field);
        void Apply(Scene&,const Rules&,const NetReplication&,const Notify&);
        void Restore();
        bool Applied(uint64_t object,uint32_t field) const { return m_Local.count({object,field})!=0; }

    private:
        struct Received
        {
            Wire::Bytes Data;
            uint64_t Sequence=0;
            bool Removed=false,FieldOnly=false;
        };
        struct Local
        {
            Entity Target;
            FieldBinding Binding;
            Schema::Value Original;
            uint64_t Applied=0;
        };
        std::map<Key,Received> m_Received;
        std::map<Key,Local> m_Local;
        static void RestoreOne(Local&);
    };

    // Called only for explicit opt-in recordings on the authority.
    std::string PublicPoseSample(Scene& scene,const NetReplication&,uint64_t tick);
}
