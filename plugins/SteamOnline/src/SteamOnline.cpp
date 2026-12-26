#include "World/Network/OnlineProvider.h"
#include "World/Plugins/WePluginApi.h"
#include "World/WUI/WuiJson.h"

#include <windows.h>
#include <delayimp.h>
#include <shellapi.h>
#include <steam/steam_api.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <string_view>

namespace
{
    using namespace World::Network;
    using namespace World::Plugins;
    using Json = World::Wui::JsonValue;
    using Clock = std::chrono::steady_clock;

    constexpr char CodeKey[] = "worldonline.v1.code";
    constexpr char PlayerKey[] = "worldonline.v1.player";
    constexpr char DllName[] = "steam_api64.dll";
    constexpr int MaxMembers = 32;

    Json Object(std::initializer_list<std::pair<std::string, Json>> fields)
    {
        Json value;
        value.type = Json::Type::Object;
        value.Object = fields;
        return value;
    }

    Json Array()
    {
        Json value;
        value.type = Json::Type::Array;
        return value;
    }

    Json Id(uint64 value) { return Json::MakeString(std::to_string(value)); }

    bool Fields(const Json& value, std::initializer_list<std::string_view> allowed)
    {
        if (value.type != Json::Type::Object || value.Object.size() > allowed.size()) return false;
        for (const auto& [name, field] : value.Object)
            if (std::find(allowed.begin(), allowed.end(), name) == allowed.end() || value.Find(name) != &field)
                return false;
        return true;
    }

    std::string Text(const Json& value, const char* key)
    {
        const auto* field = value.Find(key);
        return field ? field->AsString() : std::string{};
    }

    int Integer(const Json& value, const char* key, int fallback, int low, int high)
    {
        const auto* field = value.Find(key);
        if (!field) return fallback;
        const double n = field->AsNumber(-1);
        return n >= low && n <= high && n == std::floor(n) ? static_cast<int>(n) : -1;
    }

    uint64 Number(std::string_view text)
    {
        if (text.empty() || text.front() == '0' || text.size() > 20) return 0;
        uint64 result = 0;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, result);
        return parsed.ec == std::errc{} && parsed.ptr == end ? result : 0;
    }

    bool WorldCode(std::string_view code)
    {
        return code.size() == 8 && code.find_first_not_of("ABCDEFGHJKLMNPQRSTUVWXYZ23456789") == code.npos;
    }

    bool WorldPlayer(std::string_view id)
    {
        return id.size() == 24 && id.find_first_not_of("0123456789abcdef") == id.npos;
    }

    struct Response
    {
        uint32_t Status = 0; // A Steam call result is still outstanding.
        Json Body;
    };

    Response Error(uint32_t status, const char* name)
    {
        return {status, Object({{"ok", Json::MakeBool(false)}, {"error", Json::MakeString(name)}})};
    }

    // Resolve *all* imports before any SDK call, including callback construction.
    // A stale redistributable can be present but lack a required export.
    bool ResolveImports()
    {
        __try
        {
            return SUCCEEDED(__HrLoadAllImportsForDll(DllName));
        }
        __except (GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND) ||
                  GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND)
                      ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
        {
            return false;
        }
    }

    class SteamLibrary
    {
    public:
        const char* Open()
        {
            if (!Loaded)
            {
                // This adapter owns SteamAPI_Init/Shutdown and the callback pump.
                // Do not take over a Steam runtime owned by a different module.
                if (GetModuleHandleW(L"steam_api64.dll")) return "SteamAlreadyInUse";
                std::wstring exe(32768, L'\0');
                const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
                if (!length || length >= exe.size()) return "SteamPathUnavailable";
                exe.resize(length);
                const auto file = std::filesystem::path(exe).parent_path() / L"bin/online/steam/steam_api64.dll";
                HMODULE library = LoadLibraryExW(file.c_str(), nullptr,
                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!library) return "SteamLibraryUnavailable";
                // The delay helper takes its own reference to the already loaded image.
                Loaded = GetModuleHandleW(L"steam_api64.dll") == library && ResolveImports();
                FreeLibrary(library);
                if (!Loaded)
                {
                    __FUnloadDelayLoadedDLL2(DllName);
                    return "SteamLibraryIncompatible";
                }
            }
            if (!Initialized) Initialized = SteamAPI_Init();
            if (!Initialized) return "SteamInitFailed";
            if (!SteamUtils() || !SteamUtils()->GetAppID() || !SteamUser() || !SteamFriends() || !SteamMatchmaking())
                return "SteamInterfaceUnavailable";
            return nullptr;
        }

        ~SteamLibrary()
        {
            if (Initialized) SteamAPI_Shutdown();
            if (Loaded) __FUnloadDelayLoadedDLL2(DllName);
        }

    private:
        bool Loaded = false;
        bool Initialized = false;
    };

    struct Request
    {
        std::string Method;
        Json Body;
        bool Started = false;
    };

    struct Offer
    {
        uint64 Serial = 0;
        uint64 Lobby = 0;
        uint64 Sender = 0;
        Clock::time_point Expires{};
    };

    // Steam automatically joins the creator. At most one transition is allowed
    // per local account. Cancel drops its engine ID immediately. If the SDK has
    // already committed the join, only the cleanup handler may see its result.
    struct Transition
    {
        NetOperation Owner = 0;
        Offer Invitation;
        uint64 Entered = 0;
        bool Pending = false;
        bool Complete = false;
    };

    class Session
    {
    public:
        explicit Session(uint64 account, int lifetime)
            : Account(account), Lifetime(lifetime), Invited(this, &Session::OnInvited),
              Requested(this, &Session::OnRequested)
        {
        }

        ~Session()
        {
            Created.Cancel();
            Entered.Cancel();
            if (Change.Entered) SteamMatchmaking()->LeaveLobby(CSteamID(Change.Entered));
            Leave();
        }

        void LaunchInvitation()
        {
            int count = 0;
            auto args = CommandLineToArgvW(GetCommandLineW(), &count);
            if (!args) return;
            for (int i = 1; i + 1 < count; ++i)
            {
                if (std::wstring_view(args[i]) != L"+connect_lobby") continue;
                char digits[20];
                size_t n = 0;
                const auto* arg = args[i + 1];
                while (n < sizeof(digits) && arg[n] >= L'0' && arg[n] <= L'9')
                {
                    digits[n] = static_cast<char>(arg[n]);
                    ++n;
                }
                if (!arg[n]) Remember(Number({digits, n}), 0, false);
                break;
            }
            LocalFree(args);
        }

        void Cancel(NetOperation id)
        {
            if (Change.Owner == id)
            {
                Change.Owner = 0;
                Reap();
            }
        }

        bool Current() const
        {
            return SteamUser()->BLoggedOn() && SteamUser()->GetSteamID().ConvertToUint64() == Account;
        }

        Response Dispatch(NetOperation id, Request& request)
        {
            const auto& method = request.Method;
            const auto& body = request.Body;
            Reap();
            if (request.Started) return Finish(id, body);
            if (method == "Guest")
            {
                const auto* name = SteamFriends()->GetPersonaName();
                return {200, Object({{"ok", Json::MakeBool(true)}, {"playerId", Id(Account)},
                    {"appId", Id(SteamUtils()->GetAppID())}, {"name", Json::MakeString(name ? name : "")},
                    {"inviteTtlSeconds", Json::MakeNumber(Lifetime)}})};
            }
            if (method == "Leave")
            {
                if (!Fields(body, {})) return Error(400, "InvalidField");
                if (Change.Pending) Cancel(Change.Owner);
                Leave();
                return {200, Object({{"ok", Json::MakeBool(true)}, {"state", Json::MakeString("idle")}})};
            }
            if (Lobby.IsValid() && !ValidMembership())
            {
                Leave();
                return Error(409, "LobbyChanged");
            }
            if (method == "Poll" && Fields(body, {})) return Snapshot();
            if (method == "Invite") return Invite(body);
            if (method == "CreateRoom" || method == "JoinRoom") return Begin(id, request);
            return Error(method == "Poll" ? 400 : 501, method == "Poll" ? "InvalidField" : "Unsupported");
        }

    private:
        bool Friend(uint64 id) const
        {
            CSteamID user(id);
            return id != Account && user.IsValid() && user.GetEAccountType() == k_EAccountTypeIndividual &&
                   SteamFriends()->HasFriend(user, k_EFriendFlagImmediate);
        }

        void Remember(uint64 lobby, uint64 sender, bool fresh)
        {
            const CSteamID target(lobby);
            if (!target.IsValid() || !target.IsLobby() || target == Lobby || (sender && !Friend(sender))) return;
            auto* slot = &Offers.front();
            for (auto& offer : Offers)
            {
                // The overlay can report an earlier notification again. A click
                // must not renew a rejected, consumed or expired invitation.
                if (offer.Lobby == lobby)
                {
                    if (!fresh) return;
                    slot = &offer;
                    break;
                }
                if (offer.Expires < slot->Expires) slot = &offer;
            }
            *slot = {++NextOffer, lobby, sender, Clock::now() + std::chrono::seconds(Lifetime)};
        }

        void OnInvited(LobbyInvite_t* event)
        {
            if (CGameID(event->m_ulGameID).AppID() == SteamUtils()->GetAppID() && event->m_ulSteamIDUser)
                Remember(event->m_ulSteamIDLobby, event->m_ulSteamIDUser, true);
        }

        void OnRequested(GameLobbyJoinRequested_t* event)
        {
            Remember(event->m_steamIDLobby.ConvertToUint64(), event->m_steamIDFriend.ConvertToUint64(), false);
        }

        void OnCreated(LobbyCreated_t* result, bool failed)
        {
            if (!failed && result && result->m_eResult == k_EResultOK) Change.Entered = result->m_ulSteamIDLobby;
            Change.Complete = true;
        }

        void OnEntered(LobbyEnter_t* result, bool failed)
        {
            if (!failed && result && result->m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess)
                Change.Entered = result->m_ulSteamIDLobby;
            Change.Complete = true;
        }

        void Reap()
        {
            if (!Change.Complete || Change.Owner) return;
            if (Change.Entered) SteamMatchmaking()->LeaveLobby(CSteamID(Change.Entered));
            Change = {};
        }

        void Leave()
        {
            if (Lobby.IsValid()) SteamMatchmaking()->LeaveLobby(Lobby);
            Lobby = CSteamID();
            Owner = 0;
            Code.clear();
        }

        bool ValidMembership() const
        {
            auto* mm = SteamMatchmaking();
            const char* code = mm->GetLobbyData(Lobby, CodeKey);
            if (mm->GetLobbyOwner(Lobby).ConvertToUint64() != Owner || !code || Code != code)
                return false;
            const int count = mm->GetNumLobbyMembers(Lobby);
            if (count < 1 || count > MaxMembers) return false;
            for (int i = 0; i < count; ++i)
                if (mm->GetLobbyMemberByIndex(Lobby, i).ConvertToUint64() == Account) return true;
            return false;
        }

        Offer* Find(const Json& body)
        {
            const auto serial = Number(Text(body, "invite"));
            for (auto& offer : Offers)
                if (serial && offer.Serial == serial && offer.Expires > Clock::now()) return &offer;
            return nullptr;
        }

        Response Invite(const Json& body)
        {
            if (const auto* accept = body.Find("accept"))
            {
                if (!Fields(body, {"invite", "accept"}) || accept->AsBool(true)) return Error(400, "InvalidField");
                auto* offer = Find(body);
                if (!offer) return Error(410, "InvalidInvite");
                offer->Serial = 0;
                return {200, Object({{"ok", Json::MakeBool(true)}, {"accepted", Json::MakeBool(false)}})};
            }
            const auto peer = Number(Text(body, "playerId"));
            if (!Fields(body, {"playerId"}) || !peer) return Error(400, "InvalidField");
            if (!Lobby.IsValid() || Owner != Account) return Error(403, "NotOwner");
            if (!Friend(peer)) return Error(403, "NotFriend");
            if (!SteamMatchmaking()->InviteUserToLobby(Lobby, CSteamID(peer))) return Error(503, "InviteFailed");
            return {200, Object({{"ok", Json::MakeBool(true)}, {"sent", Json::MakeBool(true)}})};
        }

        Response Begin(NetOperation id, Request& request)
        {
            if (Lobby.IsValid() || Change.Pending) return Error(409, "LobbyBusy");
            const auto& body = request.Body;
            if (body.Find("worldPlayerId") && !WorldPlayer(Text(body, "worldPlayerId")))
                return Error(400, "InvalidPlayer");
            if (request.Method == "CreateRoom")
            {
                const int count = Integer(body, "capacity", 4, 2, MaxMembers);
                if (!Fields(body, {"code", "capacity", "worldPlayerId"}) || !WorldCode(Text(body, "code")) || count < 0)
                    return Error(400, "InvalidField");
                auto call = SteamMatchmaking()->CreateLobby(k_ELobbyTypePrivate, count);
                if (call == k_uAPICallInvalid) return Error(503, "CreateFailed");
                Created.Set(call, this, &Session::OnCreated);
            }
            else
            {
                if (!Fields(body, {"invite", "worldPlayerId"})) return Error(400, "InvalidField");
                auto* offer = Find(body);
                if (!offer) return Error(410, "InvalidInvite");
                auto call = SteamMatchmaking()->JoinLobby(CSteamID(offer->Lobby));
                if (call == k_uAPICallInvalid) return Error(503, "JoinFailed");
                Change.Invitation = *offer;
                offer->Serial = 0;
                Entered.Set(call, this, &Session::OnEntered);
            }
            Change.Pending = request.Started = true;
            Change.Owner = id;
            return {};
        }

        Response Finish(NetOperation id, const Json& body)
        {
            if (Change.Owner != id) return Error(409, "LobbyCancelled");
            if (!Change.Complete) return {};
            const auto transition = Change;
            Change = {};
            const auto& offer = transition.Invitation;
            if (!transition.Entered) return Error(403, offer.Serial ? "JoinDenied" : "CreateDenied");
            Lobby = CSteamID(transition.Entered);
            auto* mm = SteamMatchmaking();
            Owner = mm->GetLobbyOwner(Lobby).ConvertToUint64();
            if (offer.Serial)
            {
                const char* code = mm->GetLobbyData(Lobby, CodeKey);
                Code = code ? code : "";
                if (offer.Lobby != transition.Entered || !Friend(Owner) || (offer.Sender && offer.Sender != Owner)
                    || !WorldCode(Code) || offer.Expires <= Clock::now())
                {
                    Leave();
                    return Error(403, "UntrustedLobby");
                }
            }
            else
            {
                Code = Text(body, "code");
                if (Owner != Account || !mm->SetLobbyData(Lobby, CodeKey, Code.c_str()))
                {
                    Leave();
                    return Error(503, "MetadataFailed");
                }
            }
            // This is a public, untrusted routing hint. Only WorldOnline can
            // grant admission, privately, to the owner of the matching token.
            if (body.Find("worldPlayerId"))
                mm->SetLobbyMemberData(Lobby, PlayerKey, Text(body, "worldPlayerId").c_str());
            return Snapshot();
        }

        Response Snapshot() const
        {
            auto invites = Array();
            const auto now = Clock::now();
            for (const auto& offer : Offers)
            {
                if (!offer.Serial || offer.Expires <= now) continue;
                const auto seconds = std::chrono::ceil<std::chrono::seconds>(offer.Expires - now).count();
                invites.Array.push_back(Object({{"invite", Id(offer.Serial)}, {"from", Id(offer.Sender)},
                    {"lobbyId", Id(offer.Lobby)}, {"expiresIn", Json::MakeNumber(static_cast<double>(seconds))}}));
            }
            auto room = Json::Null();
            if (Lobby.IsValid())
            {
                auto* mm = SteamMatchmaking();
                auto members = Array();
                const int count = std::min(MaxMembers, mm->GetNumLobbyMembers(Lobby));
                for (int i = 0; i < count; ++i)
                {
                    auto member = mm->GetLobbyMemberByIndex(Lobby, i);
                    auto entry = Object({{"playerId", Id(member.ConvertToUint64())}});
                    const char* player = mm->GetLobbyMemberData(Lobby, member, PlayerKey);
                    if (player && WorldPlayer(player)) entry.Object.emplace_back("worldPlayerId", Json::MakeString(player));
                    members.Array.push_back(std::move(entry));
                }
                room = Object({{"lobbyId", Id(Lobby.ConvertToUint64())}, {"ownerId", Id(Owner)},
                    {"code", Json::MakeString(Code)}, {"members", std::move(members)}});
            }
            return {200, Object({{"ok", Json::MakeBool(true)}, {"playerId", Id(Account)},
                {"room", std::move(room)}, {"invites", std::move(invites)}})};
        }

        const uint64 Account;
        const int Lifetime;
        CSteamID Lobby;
        uint64 Owner = 0;
        std::string Code;
        uint64 NextOffer = GetTickCount64();
        std::array<Offer, 16> Offers{};
        Transition Change;
        CCallback<Session, LobbyInvite_t> Invited;
        CCallback<Session, GameLobbyJoinRequested_t> Requested;
        CCallResult<Session, LobbyCreated_t> Created;
        CCallResult<Session, LobbyEnter_t> Entered;
    };

    struct Provider
    {
        // The callback objects must die before SteamAPI_Shutdown and DLL unload.
        SteamLibrary Library;
        std::unique_ptr<Session> Active;
        std::map<NetOperation, Request> Requests;
        std::string Reply;
        bool CheckedLaunch = false;

        Response Pump(NetOperation id, Request& request)
        {
            const bool login = request.Method == "Guest";
            const bool capabilities = request.Method == "Capabilities";
            const int ttl = Integer(request.Body, "inviteTtlSeconds", 90, 5, 300);
            if ((login && (!Fields(request.Body, {"inviteTtlSeconds"}) || ttl < 0)) ||
                (capabilities && !Fields(request.Body, {}))) return Error(400, "InvalidField");

            if (!Active)
            {
                if (!login && !capabilities) return Error(401, "GuestRequired");
                if (auto error = Library.Open()) return Error(503, error);
                if (!SteamUser()->BLoggedOn() || !SteamUser()->GetSteamID().IsValid()) return Error(401, "SteamOffline");
                if (login)
                {
                    Active = std::make_unique<Session>(SteamUser()->GetSteamID().ConvertToUint64(), ttl);
                    if (!CheckedLaunch) Active->LaunchInvitation();
                    CheckedLaunch = true;
                }
            }
            if (Active)
            {
                SteamAPI_RunCallbacks();
                if (!Active->Current())
                {
                    Active.reset();
                    return Error(401, "SteamAccountChanged");
                }
            }
            if (capabilities)
            {
                auto methods = Array();
                for (const char* name : {"Guest", "CreateRoom", "JoinRoom", "Invite", "Leave", "Poll", "Capabilities"})
                    methods.Array.push_back(Json::MakeString(name));
                return {200, Object({{"ok", Json::MakeBool(true)}, {"provider", Json::MakeString("Steam")},
                    {"appId", Id(SteamUtils()->GetAppID())}, {"capabilities", std::move(methods)}})};
            }
            return Active->Dispatch(id, request);
        }
    };

    bool Start(void* context, NetOperation id, const char* method, const char* data, uint32_t size) noexcept
    {
        try
        {
            auto& provider = *static_cast<Provider*>(context);
            if (!id || !method || !data || size > 65536 || provider.Requests.size() >= 64) return false;
            std::string diagnostic;
            auto body = Json::Parse(std::string(data, size), &diagnostic);
            if (!body || body->type != Json::Type::Object) return false;
            // No SDK side effects until Poll. An immediate Abort is lossless.
            return provider.Requests.emplace(id, Request{method, std::move(*body)}).second;
        }
        catch (...) { return false; }
    }

    void Cancel(void* context, NetOperation id) noexcept
    {
        auto& provider = *static_cast<Provider*>(context);
        if (provider.Active) provider.Active->Cancel(id);
        provider.Requests.erase(id);
    }

    bool Poll(void* context, NetOperation id, const char** data, uint32_t* size, uint32_t* status) noexcept
    {
        auto& provider = *static_cast<Provider*>(context);
        try
        {
            auto& request = provider.Requests.at(id);
            const auto result = provider.Pump(id, request);
            if (!result.Status) return false;
            provider.Reply = result.Body.Dump();
            provider.Requests.erase(id);
            *data = provider.Reply.data();
            *size = static_cast<uint32_t>(provider.Reply.size());
            *status = result.Status;
        }
        catch (...)
        {
            Cancel(context, id);
            constexpr static char failure[] = R"({"ok":false,"error":"SteamInternal"})";
            *data = failure;
            *size = sizeof(failure) - 1;
            *status = 500;
        }
        return true;
    }

    // WorldRuntime owns the provider after registration. Its managed teardown
    // runs while this image is mapped, outside the Windows loader lock, even
    // when the plugin manager has to revoke abandoned operations on shutdown.
    Provider* Instance = nullptr;

    void Destroy(void* context) noexcept
    {
        auto* provider = static_cast<Provider*>(context);
        if (Instance == provider) Instance = nullptr;
        delete provider;
    }

    bool Install(World::WorldContext&, const WeHostApi& host) noexcept
    {
        if (Instance || host.StructSize < sizeof(WeHostApi) || host.AbiVersion != WE_PLUGIN_ABI_VERSION) return false;
        try
        {
            auto provider = std::make_unique<Provider>();
            const OnlineProviderV1 api{sizeof(OnlineProviderV1), 1, provider.get(), Start, Poll, Cancel,
                Identity | Rooms | Invitations, 0};
            if (!RegisterManagedOnlineProvider("steam", api, Destroy)) return false;
            Instance = provider.release();
            return true;
        }
        catch (...) { return false; }
    }

    void Remove(World::WorldContext&) noexcept
    {
        if (Instance) UnregisterOnlineProvider("steam", Instance);
    }
}

extern "C" __declspec(dllexport) const World::Plugins::WePlugin* WePluginQuery(uint32_t abi)
{
    using namespace World::Plugins;
    if (abi != WE_PLUGIN_ABI_VERSION) return nullptr;
    static const char* const provides[] = {"online.steam"};
    static const WePlugin plugin = [] {
        WePlugin value;
        value.Id = "we.online.steam";
        value.Name = "Steam Online";
        value.Version = "1.0.0";
        value.Provides = provides;
        value.ProvidesCount = 1;
        value.Register = Install;
        value.Unregister = Remove;
        return value;
    }();
    return &plugin;
}
