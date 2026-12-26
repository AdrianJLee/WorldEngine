#pragma once

#include "World/Network/ServiceClient.h"

#if defined(WLD_BUILD_DLL)
#include <string>
namespace World { class DynamicLibrary; }
#endif

namespace World::Network
{
    // The registering Game or plugin module owns Context and its SDK handles.
    // Start, Poll and Cancel are non-blocking, owner-thread calls. A successful
    // Poll retires the SDK request and leaves a borrowed UTF-8 JSON object valid
    // until the next provider call. Cancel synchronously detaches the request.
    enum OnlineCapability : uint32_t
    {
        Identity = 1, Rooms = 2, Invitations = 4, Matchmaking = 8, Signaling = 16
    };
    struct OnlineProviderV1
    {
        uint32_t Size, Version;
        void* Context;
        bool (*Start)(void*, NetOperation, const char* operation, const char* json, uint32_t size);
        bool (*Poll)(void*, NetOperation, const char** json, uint32_t* size, uint32_t* status);
        void (*Cancel)(void*, NetOperation);
        uint32_t Capabilities, Reserved;
    };
    static_assert(sizeof(OnlineProviderV1)==48 && offsetof(OnlineProviderV1,Size)==0 &&
        offsetof(OnlineProviderV1,Version)==4 && offsetof(OnlineProviderV1,Context)==8 &&
        offsetof(OnlineProviderV1,Start)==16 && offsetof(OnlineProviderV1,Poll)==24 &&
        offsetof(OnlineProviderV1,Cancel)==32 && offsetof(OnlineProviderV1,Capabilities)==40 &&
        offsetof(OnlineProviderV1,Reserved)==44);

    // Explicit native service names use "platform:<name>". They never fall back
    // to HTTP. A DLL registers its own callbacks inside WePlugin/WeModule.Register.
    // The host EXE may register directly. Keep Context alive until Unregister
    // succeeds. Leave (including suspended sessions) and drain requests first.
    WLD_API bool RegisterOnlineProvider(const char* name, const OnlineProviderV1& provider);
    // Managed plugin registration only. On success WorldRuntime will call
    // destroy(Context) exactly once, after cancellation and before DLL unload,
    // including failed registration transactions and forced manager teardown.
    // The function must be in the registering DLL and must not throw.
    WLD_API bool RegisterManagedOnlineProvider(const char* name,const OnlineProviderV1& provider,
                                               void (*destroy)(void*));
    WLD_API bool UnregisterOnlineProvider(const char* name, void* context);
    WLD_API uint32_t OnlineCapabilities(const char* name);

#if defined(WLD_BUILD_DLL)
    // WorldRuntime only. The address of the loader's unique DynamicLibrary is a
    // per-load token, including across reloads and simultaneous host contexts.
    namespace ProviderModules
    {
        bool CanUnload(const DynamicLibrary* owner, std::string* error);

        struct Scope final
        {
            // With a Register entry, stage providers until Commit. Without one,
            // stop new work before Unregister and sweep leaks before FreeLibrary.
            explicit Scope(const DynamicLibrary* owner, const void* entry = nullptr);
            ~Scope();
            Scope(const Scope&) = delete;
            Scope& operator=(const Scope&) = delete;
            void Commit();

            const DynamicLibrary* Owner;
            const void* Entry;
            Scope* Previous;
            bool Committed = false;
        };
    }
#endif
}
