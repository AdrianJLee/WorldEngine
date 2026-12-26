#include "wldpch.h"
#include "World/Script/Bindings/BindServicesNetwork.h"

#include "World/Network/ServiceClient.h"
#include "World/Scene/Scene.h"
#include "World/Script/Bindings/BindEvents.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/WUI/WuiJson.h"

#include <cmath>
#include <optional>
#include <stdexcept>

namespace World
{
    namespace
    {
        using namespace Network;

        struct Callback
        {
            ScriptFunctionRef Function;
            ScriptEventOwner EntityOwner;
            Scene* ScenePtr = nullptr;
            ScriptScopeId Scope = kInvalidScriptScope;
            uint16_t Slot = 0, Generation = 0;
            bool Online = false;

            bool Alive() const
            {
                return Function.IsValid() &&
                    (!ScenePtr || Scene::IsSceneAlive(ScenePtr, Slot, Generation)) &&
                    (!EntityOwner.ScenePtr || EntityOwner.EntityRef.IsValid()) &&
                    (!Scope || ScriptScopeManager::IsScopeAlive(Scope));
            }

            bool OwnedByCaller() const
            {
                ScriptEventOwner current;
                if (TryGetCurrentScriptEventOwner(&current))
                    return EntityOwner.ScenePtr && current.EntityRef == EntityOwner.EntityRef &&
                        current.Generation == EntityOwner.Generation && current.Component == EntityOwner.Component;
                return !EntityOwner.ScenePtr && ScriptScopeManager::CurrentLoadingScope() == Scope;
            }
        };

        struct ScriptServices
        {
            LuauVm* Vm = nullptr;
            std::shared_ptr<ServiceClient> Client;
            std::unordered_map<NetOperation, Callback> Pending;
            std::unordered_set<ScriptScopeId> Watched;
            ServiceError Rejection = ServiceError::None;
        };

        ScriptServices& Services()
        {
            static ScriptServices s;
            return s;
        }

        void DisposeScope(uint64_t handle)
        {
            auto& s = Services();
            s.Watched.erase(static_cast<ScriptScopeId>(handle));
            for (auto it = s.Pending.begin(); it != s.Pending.end();)
            {
                if (it->second.Scope != handle) { ++it; continue; }
                s.Client->Cancel(it->first);
                it = s.Pending.erase(it);
            }
        }

        ScriptValue BoxJson(LuauVm& vm, const Wui::JsonValue& value, size_t& remaining)
        {
            if (!remaining) return ScriptValue::Nil();
            --remaining;
            using Type = Wui::JsonValue::Type;
            switch (value.type)
            {
                case Type::Bool: return ScriptValue::Boolean(value.Bool);
                case Type::Number: return ScriptValue::Number(value.Number);
                case Type::String: return ScriptValue::String(value.String);
                case Type::Null: return ScriptValue::Nil();
                default: break;
            }
            auto table = vm.CreateTable();
            for (const auto& entry : value.Object)
            {
                if (!remaining || entry.first.find('\0') != std::string::npos) break;
                table.SetField(entry.first.c_str(), BoxJson(vm, entry.second, remaining));
            }
            for (size_t i = 0; i < value.Array.size() && remaining; ++i)
                table.SetArrayElement(i + 1, BoxJson(vm, value.Array[i], remaining));
            return table.ToValue();
        }

        void Dispatch(const ServiceEvent& event, void*)
        {
            auto& s = Services();
            const auto found = s.Pending.find(event.Id);
            if (found == s.Pending.end()) return;
            Callback callback = found->second;
            const auto drop = [&] {
                s.Pending.erase(event.Id);
                if (s.Client) s.Client->Cancel(event.Id);
            };
            if (!callback.Alive()) return drop();
            if (event.Notice == ServiceNotice::Finished) s.Pending.erase(found);

            std::optional<Scene::ScriptCallbackScope> instance;
            std::optional<ScriptEventOwnerScope> owner;
            if (callback.EntityOwner.ScenePtr)
            {
                const auto& src = callback.EntityOwner;
                instance.emplace(*src.ScenePtr, src.EntityRef, static_cast<entt::id_type>(src.Component), src.Generation);
                if (!instance->IsValid()) return drop();
                owner.emplace(src);
            }
            ScriptScopeManager::CallbackScopeGuard guard(callback.Scope, {});
            struct RestoreScene
            {
                Scene* Previous = ScriptEngine::GetActiveScene();
                ~RestoreScene() { ScriptEngine::SetActiveScene(Previous); }
            } restore;
            ScriptEngine::SetActiveScene(callback.ScenePtr);
            ScriptTableRef table = s.Vm->CreateTable();
            table.SetField("id", ScriptValue::Number(static_cast<double>(event.Id)));
            table.SetField("event", ScriptValue::String(ServiceNoticeName(event.Notice)));
            table.SetField("error", ScriptValue::String(ServiceErrorName(event.Error)));
            table.SetField("done", ScriptValue::Boolean(event.Notice == ServiceNotice::Finished));
            table.SetField("ok", ScriptValue::Boolean(event.Error == ServiceError::None));
            table.SetField("status", ScriptValue::Number(event.Status));
            table.SetField("data", ScriptValue::String(std::string(event.Data, event.Size)));
            if (callback.Online && event.Notice == ServiceNotice::Finished && event.Size)
            {
                // The worker already checked depth, object shape and syntax.
                std::string detail;
                if (auto json = Wui::JsonValue::Parse(std::string(event.Data, event.Size), &detail))
                {
                    size_t remaining = 4097;
                    const auto boxed = BoxJson(*s.Vm, *json, remaining);
                    if (remaining) table.SetField("json", boxed);
                }
            }
            table.SetField("binary", ScriptValue::Boolean(event.Binary));
            table.SetField("sent", ScriptValue::Number(static_cast<double>(event.Sent)));
            table.SetField("received", ScriptValue::Number(static_cast<double>(event.Received)));
            table.SetField("elapsedMs", ScriptValue::Number(event.ElapsedMs));
            const auto value = table.ToValue();
            std::string error;
            if (!callback.Function.Call(&value, 1, nullptr, &error))
            {
                drop();
                ScriptEngine::RecordScriptError("[Lua] service callback failed: " + error);
            }
        }

        std::string Text(const ScriptValue& value, bool binary = false)
        {
            std::string s;
            if (!value.AsString(&s) || (!binary && s.find('\0') != std::string::npos))
                throw std::logic_error("network service expected a string");
            return s;
        }

        bool Flag(const ScriptValue& value)
        {
            bool result = false;
            if (!value.IsNil() && !value.AsBool(&result)) throw std::logic_error("expected a boolean network option");
            return result;
        }

        NetOperation Handle(const ScriptValue& value)
        {
            double n = 0;
            if (!value.AsNumber(&n) || !(n >= 1 && n <= 9007199254740991.0) || std::floor(n) != n) return 0;
            const auto id = static_cast<NetOperation>(n);
            const auto& requests = Services().Pending;
            const auto found = requests.find(id);
            return found != requests.end() && found->second.OwnedByCaller() ? id : 0;
        }

        ScriptValue Start(ServiceKind kind, const char* operation, const ScriptValue* args, size_t count)
        {
            const bool online = kind == ServiceKind::Online;
            if ((online && (count < 2 || count > 3)) || (!online && count != 3))
                throw std::logic_error("expected (service, options, callback) or (json, callback, service?)");
            auto& s = Services();
            Callback callback;
            callback.Online = online;
            if (!s.Vm && ScriptEngine::IsInitialized()) s.Vm = &ScriptEngine::GetState();
            if (!s.Vm) throw std::logic_error("network service VM has shut down");
            if (!args[online ? 1 : 2].AsFunction(&callback.Function))
                throw std::logic_error("network service expected a callback");
            if (TryGetCurrentScriptEventOwner(&callback.EntityOwner))
                callback.ScenePtr = callback.EntityOwner.ScenePtr;
            else
            {
                callback.Scope = ScriptScopeManager::CurrentLoadingScope();
                callback.ScenePtr = ScriptEngine::GetActiveScene();
                // Headless, standalone LuauVm callers own the VM lifetime. In
                // gameplay a persistent call must have a reloadable owner.
                if (!callback.Scope && ScriptEngine::IsInitialized())
                    throw std::logic_error("network requests require a system, level or entity script owner");
            }
            if (callback.ScenePtr)
            {
                callback.Slot = callback.ScenePtr->GetSceneSlot();
                callback.Generation = callback.ScenePtr->GetSceneGeneration();
            }
            if (!callback.Alive()) throw std::logic_error("network callback owner expired");

            ServiceRequest request;
            request.Kind = kind;
            std::string service, path, data, method, headers;
            if (online)
            {
                service = count == 3 ? Text(args[2]) : NetSession::Get().RoomService();
                data = Text(args[0]);
                request.Target = operation;
            }
            else
            {
                service = Text(args[0]);
                ScriptTableRef options;
                if (!args[1].AsTable(&options)) throw std::logic_error("network service expected options table");
                const auto read = [&](const char* key, bool binary = false) {
                    const auto value = options.GetField(key);
                    return value.IsNil() ? std::string() : Text(value, binary);
                };
                path = read("path");
                if (!path.empty()) request.Target = path.c_str();
                method = read("method");
                if (!method.empty()) request.Method = method.c_str();
                headers = read("headers");
                if (!headers.empty()) request.Headers = headers.c_str();
                data = read("data", true);
                request.Binary = Flag(options.GetField("binary"));
                request.StreamResponse = Flag(options.GetField("stream"));
                const auto timeout = options.GetField("timeoutMs");
                if (!timeout.IsNil())
                {
                    double n = 0;
                    if (!timeout.AsNumber(&n) || !(n >= 50 && n <= 120000) || std::floor(n) != n)
                        throw std::logic_error("timeoutMs must be an integer in [50,120000]");
                    request.TimeoutMs = static_cast<uint32_t>(n);
                }
            }
            request.Service = service.c_str();
            if (data.size() > 1024 * 1024)
            {
                s.Rejection = ServiceError::TooLarge;
                return ScriptValue::Number(0);
            }
            request.Size = static_cast<uint32_t>(data.size());
            request.Data = data.data();
            if (!s.Client) s.Client = std::make_shared<ServiceClient>();
            const auto id = s.Client->Start(request, Dispatch);
            s.Rejection = s.Client->LastError();
            if (id)
            {
                // One hook per scope, never one retained hook per HTTP call.
                if (callback.Scope && s.Watched.emplace(callback.Scope).second)
                    ScriptScopeManager::NoteExternalSubscription(callback.Scope, DisposeScope);
                s.Pending.emplace(id, std::move(callback));
            }
            return ScriptValue::Number(static_cast<double>(id));
        }

        ScriptValue Cancel(const ScriptValue* args, size_t count)
        {
            auto& s = Services();
            return ScriptValue::Boolean(count == 1 && s.Client && s.Client->Cancel(Handle(args[0])));
        }
        ScriptValue Close(const ScriptValue* args, size_t count)
        {
            auto& s = Services();
            return ScriptValue::Boolean(count == 1 && s.Client && s.Client->Close(Handle(args[0])));
        }
        ScriptValue Send(const ScriptValue* args, size_t count)
        {
            auto& s = Services();
            if (!s.Client || count < 2 || count > 3) return ScriptValue::Boolean(false);
            const auto data = Text(args[1], true);
            return ScriptValue::Boolean(data.size() <= 1024 * 1024 &&
                s.Client->Send(Handle(args[0]), data.data(), static_cast<uint32_t>(data.size()), count > 2 && Flag(args[2])));
        }
        ScriptValue LastError(const ScriptValue*, size_t)
        {
            return ScriptValue::String(ServiceErrorName(Services().Rejection));
        }

        const ScriptServiceParam startArgs[] = {
            {"service", "string", ScriptServiceArgType::String, true, "Project service name."},
            {"options", "table", ScriptServiceArgType::Table, true, "path, method, headers, data, binary, timeoutMs, stream."},
            {"callback", "function", ScriptServiceArgType::None, true, "Receives an event table on the owner thread."}
        };
        const ScriptServiceParam onlineArgs[] = {
            {"json", "string", ScriptServiceArgType::String, true, "JSON object with operation parameters."},
            {"callback", "function", ScriptServiceArgType::None, true, "Receives an event table on the owner thread."},
            {"service", "string", ScriptServiceArgType::String, false, "Named HTTP service, defaults to online."}
        };
        const ScriptServiceParam handleArgs[] = {
            {"id", "number", ScriptServiceArgType::Number, true, "Owned operation handle."},
            {"data", "string", ScriptServiceArgType::String, true, "One message, including any embedded zero bytes."},
            {"binary", "boolean", ScriptServiceArgType::Boolean, false, "Use a binary WebSocket message."}
        };

        ScriptServiceMethod Begin(const char* name, ServiceKind kind)
        {
            return {name, [kind](const ScriptValue* args, size_t count) { return Start(kind, nullptr, args, count); },
                startArgs, 3, 3, "number", "Start an asynchronous operation. Zero indicates synchronous rejection."};
        }
        ScriptServiceMethod Online(const char* name)
        {
            return {name, [name](const ScriptValue* args, size_t count) { return Start(ServiceKind::Online, name, args, count); },
                onlineArgs, 3, 2, "number", "POST a JSON object to this operation under /v1/."};
        }

        const ScriptServiceMethod cancelMethod{"Cancel", Cancel, handleArgs, 1, 1, "boolean", "Cancel a pending operation."};
        const ScriptServiceMethod closeMethod{"Close", Close, handleArgs, 1, 1, "boolean", "Close a channel."};
        const ScriptServiceMethod sendMethod{"Send", Send, handleArgs, 3, 2, "boolean", "Queue one bounded message."};
        const ScriptServiceMethod errorMethod{"LastError", LastError, nullptr, 0, 0, "string", "Reason the most recent start was rejected."};
        const ScriptServiceMethod httpMethods[]{Begin("Request", ServiceKind::Http), cancelMethod, errorMethod};
        const ScriptServiceMethod wsMethods[]{Begin("Connect", ServiceKind::WebSocket), sendMethod, closeMethod, cancelMethod, errorMethod};
        const ScriptServiceMethod streamMethods[]{Begin("Connect", ServiceKind::Stream), sendMethod, closeMethod, cancelMethod, errorMethod};
        const ScriptServiceMethod datagramMethods[]{Begin("Open", ServiceKind::Datagram), sendMethod, closeMethod, cancelMethod, errorMethod};
        const ScriptServiceMethod onlineMethods[]{
            Online("Guest"), Online("CreateRoom"), Online("JoinRoom"), Online("ListRooms"), Online("Invite"),
            Online("SetReady"), Online("Kick"), Online("Leave"), Online("FindMatch"), Online("Cancel"), Online("Poll"),
            Online("Signal"), Online("Capabilities"),
            {"Abort", Cancel, handleArgs, 1, 1, "boolean", "Cancel a local HTTP request without cancelling matchmaking."},
            errorMethod
        };
        const ScriptServiceBinding tables[]{
            {"Http", "Named HTTP(S) requests.", httpMethods, std::size(httpMethods)},
            {"WebSocket", "Named WebSocket subscriptions.", wsMethods, std::size(wsMethods)},
            {"Stream", "Length-prefixed TCP channels.", streamMethods, std::size(streamMethods)},
            {"Datagram", "Connected UDP channels.", datagramMethods, std::size(datagramMethods)},
            {"Online", "Lobby and matchmaking operations.", onlineMethods, std::size(onlineMethods)}
        };
    }

    const ScriptServiceBinding* ServiceNetworkBindings(size_t* count)
    {
        if (count) *count = std::size(tables);
        return tables;
    }

    bool RegisterServiceNetworkBindings(ScriptBindingContext& bindings, std::string* error)
    {
        if (!bindings.IsValid())
        {
            if (error) *error = "invalid service network VM";
            return false;
        }
        auto& s = Services();
        if (s.Vm && s.Vm != bindings.Vm()) ShutdownServiceNetwork();
        s.Vm = bindings.Vm();
        for (const auto& service : tables)
        {
            auto table = s.Vm->CreateTable();
            for (size_t i = 0; i < service.MethodCount; ++i)
            {
                const auto& method = service.Methods[i];
                if (!table.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function)))
                {
                    if (error) *error = std::string("cannot bind ") + service.Name + "." + method.Name;
                    return false;
                }
            }
            if (!s.Vm->SetGlobal(service.Name, table.ToValue()))
            {
                if (error) *error = std::string("cannot publish ") + service.Name;
                return false;
            }
        }
        if (error) error->clear();
        return true;
    }

    void PumpServiceNetwork()
    {
        auto& s = Services();
        auto client = s.Client; // callbacks may unload the running scene
        if (!client) return;
        for (auto it = s.Pending.begin(); it != s.Pending.end();)
        {
            if (it->second.Alive()) { ++it; continue; }
            client->Cancel(it->first);
            it = s.Pending.erase(it);
        }
        client->Pump();
    }

    void ShutdownServiceNetwork()
    {
        auto& s = Services();
        s.Pending.clear();
        s.Watched.clear();
        if (s.Client) s.Client->Shutdown();
        s.Client.reset();
        s.Rejection = ServiceError::None;
        s.Vm = nullptr;
    }
}
