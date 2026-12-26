#include "World/Network/OnlineProvider.h"
#include "World/Plugins/WePluginApi.h"
#include "World/WUI/WuiJson.h"

#include <windows.h>
#include <delayimp.h>
#include <eos_init.h>
#include <eos_sdk.h>
#include <eos_auth.h>
#include <eos_connect.h>
#include <eos_friends.h>
#include <eos_lobby.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <string_view>
#include <type_traits>

namespace
{
    using namespace World::Network;
    using namespace World::Plugins;
    using Json = World::Wui::JsonValue;
    using Clock = std::chrono::steady_clock;
    constexpr auto Success = EOS_EResult::EOS_Success;
    constexpr auto Private = EOS_ELobbyPermissionLevel::EOS_LPL_INVITEONLY;
    constexpr char Dll[] = "EOSSDK-Win64-Shipping.dll";
    constexpr char Bucket[] = "worldonline-v1";
    constexpr char CodeKey[] = "worldonline.v1.code";
    constexpr char PlayerKey[] = "worldonline.v1.player";
    constexpr int MaxMembers = 32;

    Json Object(std::initializer_list<std::pair<std::string, Json>> fields)
    {
        Json result;
        result.type = Json::Type::Object;
        result.Object = fields;
        return result;
    }

    Json Array()
    {
        Json result;
        result.type = Json::Type::Array;
        return result;
    }

    bool Fields(const Json& value, std::initializer_list<std::string_view> allowed)
    {
        if (value.type != Json::Type::Object || value.Object.size() > allowed.size()) return false;
        for (const auto& [name, field] : value.Object)
            if (std::find(allowed.begin(), allowed.end(), name) == allowed.end() || value.Find(name) != &field)
                return false;
        return true;
    }

    std::string Text(const Json& value, const char* name)
    {
        const auto* field = value.Find(name);
        return field ? field->AsString() : std::string{};
    }

    int Integer(const Json& value, const char* name, int fallback, int low, int high)
    {
        const auto* field = value.Find(name);
        if (!field) return fallback;
        double n = field->AsNumber(-1);
        return n >= low && n <= high && std::floor(n) == n ? static_cast<int>(n) : -1;
    }

    bool WorldPlayer(std::string_view id)
    {
        return id.size() == 24 && id.find_first_not_of("0123456789abcdef") == id.npos;
    }

    bool WorldCode(std::string_view code)
    {
        return code.size() == 8 && code.find_first_not_of("ABCDEFGHJKLMNPQRSTUVWXYZ23456789") == code.npos;
    }

    std::string UserId(EOS_ProductUserId user)
    {
        char buffer[EOS_PRODUCTUSERID_MAX_LENGTH + 1]{};
        int32_t size = sizeof(buffer);
        return user && EOS_ProductUserId_ToString(user, buffer, &size) == Success ? buffer : "";
    }

    struct Response
    {
        uint32_t Status = 0;
        Json Body;
    };

    Response Error(uint32_t status, const char* name)
    {
        return {status, Object({{"ok", Json::MakeBool(false)}, {"error", Json::MakeString(name)}})};
    }

    Response State(const char* value, uint32_t status = 200)
    {
        return {status, Object({{"ok", Json::MakeBool(true)}, {"state", Json::MakeString(value)}})};
    }

    bool ResolveImports()
    {
        __try
        {
            return SUCCEEDED(__HrLoadAllImportsForDll(Dll));
        }
        __except (GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND) ||
                  GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND)
                      ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
        {
            return false;
        }
    }

    // Own the process SDK, including its initialization and shutdown. Resolve
    // the complete delay table while the trusted absolute image is pinned.
    struct Library
    {
        bool Loaded = false;
        bool Initialized = false;

        const char* Open()
        {
            if (Initialized) return nullptr;
            if (!Loaded)
            {
                if (GetModuleHandleA(Dll)) return "EOSAlreadyInUse";
                std::wstring exe(32768, L'\0');
                const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
                if (!n || n >= exe.size()) return "EOSPathUnavailable";
                exe.resize(n);
                auto file = std::filesystem::path(exe).parent_path() / L"bin/online/eos" / Dll;
                HMODULE image = LoadLibraryExW(file.c_str(), nullptr,
                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!image) return "EOSLibraryUnavailable";
                Loaded = GetModuleHandleA(Dll) == image && ResolveImports();
                FreeLibrary(image); // the delay loader owns a second reference
                if (!Loaded)
                {
                    __FUnloadDelayLoadedDLL2(Dll);
                    return "EOSLibraryIncompatible";
                }
            }
            EOS_InitializeOptions init{};
            init.ApiVersion = EOS_INITIALIZE_API_LATEST;
            init.ProductName = "WorldEngine";
            init.ProductVersion = "1.0.0";
            Initialized = EOS_Initialize(&init) == Success;
            return Initialized ? nullptr : "EOSInitFailed";
        }

        ~Library()
        {
            if (Initialized) EOS_Shutdown();
            if (Loaded) __FUnloadDelayLoadedDLL2(Dll);
        }
    };

    // Only an untrusted game client policy belongs here. Never accept tokens,
    // client credentials or deployment overrides from a script or a lobby.
    std::string Setting(const char* key)
    {
        char value[1024]{};
        DWORD n = GetEnvironmentVariableA(key, value, sizeof(value));
        return n && n < sizeof(value) ? std::string(value, n) : std::string{};
    }

    // EOS hands ownership of these results to the caller. Keep all acquired
    // references scoped, including the early exits on failed trust checks.
    template<class T, auto Release>
    struct Result
    {
        T Value = nullptr;
        Result() = default;
        Result(const Result&) = delete;
        Result& operator=(const Result&) = delete;
        ~Result() { if (Value) Release(Value); }
    };
    using Details = Result<EOS_HLobbyDetails, EOS_LobbyDetails_Release>;
    using Info = Result<EOS_LobbyDetails_Info*, EOS_LobbyDetails_Info_Release>;

    bool PrivateLobby(EOS_HLobbyDetails details, Info& info, EOS_ProductUserId owner)
    {
        EOS_LobbyDetails_CopyInfoOptions options{};
        options.ApiVersion = EOS_LOBBYDETAILS_COPYINFO_API_LATEST;
        if (EOS_LobbyDetails_CopyInfo(details, &options, &info.Value) != Success || !info.Value) return false;
        const auto& lobby = *info.Value;
        return lobby.LobbyId && *lobby.LobbyId && lobby.LobbyOwnerUserId == owner &&
               lobby.PermissionLevel == Private && lobby.BucketId && std::string_view(lobby.BucketId) == Bucket;
    }

    std::string Attribute(EOS_HLobbyDetails details, EOS_ProductUserId member = nullptr)
    {
        Result<EOS_Lobby_Attribute*, EOS_Lobby_Attribute_Release> attr;
        if (member)
        {
            EOS_LobbyDetails_CopyMemberAttributeByKeyOptions read{};
            read.ApiVersion = EOS_LOBBYDETAILS_COPYMEMBERATTRIBUTEBYKEY_API_LATEST;
            read.TargetUserId = member;
            read.AttrKey = PlayerKey;
            if (EOS_LobbyDetails_CopyMemberAttributeByKey(details, &read, &attr.Value) != Success) return {};
        }
        else
        {
            EOS_LobbyDetails_CopyAttributeByKeyOptions read{};
            read.ApiVersion = EOS_LOBBYDETAILS_COPYATTRIBUTEBYKEY_API_LATEST;
            read.AttrKey = CodeKey;
            if (EOS_LobbyDetails_CopyAttributeByKey(details, &read, &attr.Value) != Success) return {};
        }
        const auto* data = attr.Value ? attr.Value->Data : nullptr;
        return data && data->ValueType == decltype(data->ValueType)::EOS_AT_STRING && data->Value.AsUtf8
            ? data->Value.AsUtf8 : "";
    }

    bool AddAttribute(EOS_HLobbyModification modification, const std::string& text, bool member)
    {
        EOS_Lobby_AttributeData data{};
        data.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
        data.Key = member ? PlayerKey : CodeKey;
        data.ValueType = decltype(data.ValueType)::EOS_AT_STRING;
        data.Value.AsUtf8 = text.c_str();
        // EOS_LAT_PRIVATE is visible only to the setter. The lobby is invite
        // only. Both values are routing hints and never authorize gameplay.
        if (member)
        {
            EOS_LobbyModification_AddMemberAttributeOptions add{};
            add.ApiVersion = EOS_LOBBYMODIFICATION_ADDMEMBERATTRIBUTE_API_LATEST;
            add.Attribute = &data;
            add.Visibility = EOS_ELobbyAttributeVisibility::EOS_LAT_PUBLIC;
            return EOS_LobbyModification_AddMemberAttribute(modification, &add) == Success;
        }
        EOS_LobbyModification_AddAttributeOptions add{};
        add.ApiVersion = EOS_LOBBYMODIFICATION_ADDATTRIBUTE_API_LATEST;
        add.Attribute = &data;
        add.Visibility = EOS_ELobbyAttributeVisibility::EOS_LAT_PUBLIC;
        return EOS_LobbyModification_AddAttribute(modification, &add) == Success;
    }

    struct Offer
    {
        std::string Handle; // one-use local handle, never the native InviteId
        std::string Native;
        EOS_ProductUserId From = nullptr;
        Clock::time_point Expires{};
    };

    struct Request
    {
        std::string Method;
        Json Body;
        bool Started = false;
    };

    enum class Step { None, Friends, Mapping, Sending, Rejecting, Creating, Joining, Publishing, Leaving };

    // The SDK gets a stable Session pointer. No callback ever holds a request
    // pointer, and a cancelled ID can never receive a late completion.
    struct Transition
    {
        NetOperation Id = 0;
        Step Phase = Step::None;
        EOS_EResult Result = Success;
        bool Done = false;
        EOS_ProductUserId Peer = nullptr;
        Offer Invite;
        std::string ExpectedLobby;
        std::string Entered;
        std::string Player;
        const char* Rollback = nullptr;
    };

    class Session
    {
    public:
        ~Session()
        {
            Closing = true;
            if (Invited != EOS_INVALID_NOTIFICATIONID)
                EOS_Lobby_RemoveNotifyLobbyInviteReceived(Lobbies, Invited);
            if (Expiring != EOS_INVALID_NOTIFICATIONID)
                EOS_Connect_RemoveNotifyAuthExpiration(Connect, Expiring);
            if (Platform) EOS_Platform_Release(Platform);
        }

        const char* Login(int ttl, bool create)
        {
            auto product = Setting("WORLD_EOS_PRODUCT_ID");
            auto sandbox = Setting("WORLD_EOS_SANDBOX_ID");
            auto deployment = Setting("WORLD_EOS_DEPLOYMENT_ID");
            auto client = Setting("WORLD_EOS_CLIENT_ID");
            auto secret = Setting("WORLD_EOS_CLIENT_SECRET");
            if (product.empty() || sandbox.empty() || deployment.empty() || client.empty() || secret.empty())
                return "EOSConfigurationMissing";
            EOS_Platform_Options options{};
            options.ApiVersion = EOS_PLATFORM_OPTIONS_API_LATEST;
            options.ProductId = product.c_str();
            options.SandboxId = sandbox.c_str();
            options.DeploymentId = deployment.c_str();
            options.ClientCredentials.ClientId = client.c_str();
            options.ClientCredentials.ClientSecret = secret.c_str();
            options.Flags = EOS_PF_DISABLE_OVERLAY;
            options.TickBudgetInMilliseconds = 2;
            Platform = EOS_Platform_Create(&options);
            SecureZeroMemory(secret.data(), secret.size());
            if (!Platform) return "EOSPlatformFailed";
            Auth = EOS_Platform_GetAuthInterface(Platform);
            Connect = EOS_Platform_GetConnectInterface(Platform);
            Friends = EOS_Platform_GetFriendsInterface(Platform);
            Lobbies = EOS_Platform_GetLobbyInterface(Platform);
            if (!Auth || !Connect || !Friends || !Lobbies) return "EOSInterfaceUnavailable";
            EOS_Lobby_AddNotifyLobbyInviteReceivedOptions notify{};
            notify.ApiVersion = EOS_LOBBY_ADDNOTIFYLOBBYINVITERECEIVED_API_LATEST;
            Invited = EOS_Lobby_AddNotifyLobbyInviteReceived(Lobbies, &notify, this, OnInvite);
            EOS_Connect_AddNotifyAuthExpirationOptions expiration{};
            expiration.ApiVersion = EOS_CONNECT_ADDNOTIFYAUTHEXPIRATION_API_LATEST;
            Expiring = EOS_Connect_AddNotifyAuthExpiration(Connect, &expiration, this, OnExpiration);
            if (Invited == EOS_INVALID_NOTIFICATIONID || Expiring == EOS_INVALID_NOTIFICATIONID)
                return "EOSNotificationsFailed";
            Lifetime = ttl;
            AllowCreate = create;
            Deadline = Clock::now() + std::chrono::minutes(5);
            EOS_Auth_Credentials credentials{};
            credentials.ApiVersion = EOS_AUTH_CREDENTIALS_API_LATEST;
            credentials.Type = EOS_ELoginCredentialType::EOS_LCT_AccountPortal;
            EOS_Auth_LoginOptions login{};
            login.ApiVersion = EOS_AUTH_LOGIN_API_LATEST;
            login.Credentials = &credentials;
            login.ScopeFlags = EOS_EAuthScopeFlags::EOS_AS_BasicProfile | EOS_EAuthScopeFlags::EOS_AS_FriendsList;
            EOS_Auth_Login(Auth, &login, this, OnAuth);
            return nullptr;
        }

        void Cancel(NetOperation id)
        {
            if (Change.Id == id) Change.Id = 0;
        }

        bool SigningIn() const { return !User; }

        const char* Tick()
        {
            EOS_Platform_Tick(Platform);
            if (Failure) return Failure;
            if (!User) return Clock::now() >= Deadline ? "EOSLoginTimeout" : nullptr;
            if (EOS_Auth_GetLoginStatus(Auth, Account) != EOS_ELoginStatus::EOS_LS_LoggedIn ||
                EOS_Connect_GetLoginStatus(Connect, User) != EOS_ELoginStatus::EOS_LS_LoggedIn)
                return "EOSAccountChanged";
            for (auto& offer : Offers)
            {
                if (offer.Handle.empty() || offer.Expires > Clock::now()) continue;
                offer.Handle.clear();
                EOS_Lobby_RejectInviteOptions reject{};
                reject.ApiVersion = EOS_LOBBY_REJECTINVITE_API_LATEST;
                reject.LocalUserId = User;
                reject.InviteId = offer.Native.c_str();
                EOS_Lobby_RejectInvite(Lobbies, &reject, nullptr, OnExpired);
            }
            if (Change.Done && !Change.Id) Advance();
            return nullptr;
        }

        Response Dispatch(NetOperation id, Request& request)
        {
            const auto& method = request.Method;
            const auto& body = request.Body;
            if (request.Started)
            {
                if (Change.Id != id) return Error(409, "LobbyCancelled");
                return Change.Done ? Advance() : Response{};
            }
            if ((method == "Poll" || method == "Leave") && !Fields(body, {}))
                return Error(400, "InvalidField");
            if (!User)
                return method == "Guest" || method == "Poll" ? State("authorizing", 202) : Error(401, "GuestRequired");
            if (Change.Phase != Step::None) return Error(409, "LobbyBusy");
            if (method == "Leave")
            {
                if (Lobby.empty()) return State("idle");
                Change.Id = id;
                request.Started = true;
                return Leave();
            }
            if (CleanupFailed) return Error(409, "LeaveRequired");
            if (method == "Guest" || method == "Poll") return Snapshot();
            if (method == "Invite" && body.Find("accept"))
            {
                if (!Fields(body, {"invite", "accept"}) || body.Find("accept")->AsBool(true))
                    return Error(400, "InvalidField");
                auto* offer = Find(body);
                if (!offer) return Error(410, "InvalidInvite");
                Change.Id = id;
                request.Started = true;
                Change.Invite = *offer;
                offer->Handle.clear();
                EOS_Lobby_RejectInviteOptions reject{};
                reject.ApiVersion = EOS_LOBBY_REJECTINVITE_API_LATEST;
                reject.LocalUserId = User;
                reject.InviteId = Change.Invite.Native.c_str();
                Change.Phase = Step::Rejecting;
                EOS_Lobby_RejectInvite(Lobbies, &reject, this, Complete);
                return {};
            }
            if (method == "Invite")
            {
                const auto peer = Text(body, "playerId");
                if (!Fields(body, {"playerId"}) || peer.size() != EOS_PRODUCTUSERID_MAX_LENGTH ||
                    peer.find_first_not_of("0123456789abcdef") != peer.npos) return Error(400, "InvalidField");
                if (Lobby.empty() || Owner != User) return Error(403, "NotOwner");
                const auto target = EOS_ProductUserId_FromString(peer.c_str());
                if (!target || target == User || !EOS_ProductUserId_IsValid(target)) return Error(400, "InvalidPlayer");
                Change.Peer = target;
            }
            else if (method == "CreateRoom" || method == "JoinRoom")
            {
                if (!Lobby.empty()) return Error(409, "LobbyBusy");
                const auto player = Text(body, "worldPlayerId");
                if (body.Find("worldPlayerId") && !WorldPlayer(player)) return Error(400, "InvalidPlayer");
                if (method == "CreateRoom")
                {
                    const auto capacity = Integer(body, "capacity", 4, 2, MaxMembers);
                    const auto code = Text(body, "code");
                    if (!Fields(body, {"capacity", "code", "worldPlayerId"}) || capacity < 0 || !WorldCode(code))
                        return Error(400, "InvalidField");
                    Change.Id = id;
                    Change.Player = player;
                    request.Started = true;
                    Code = code;
                    EOS_Lobby_CreateLobbyOptions create{};
                    create.ApiVersion = EOS_LOBBY_CREATELOBBY_API_LATEST;
                    create.LocalUserId = User;
                    create.MaxLobbyMembers = static_cast<uint32_t>(capacity);
                    create.PermissionLevel = Private;
                    create.bAllowInvites = EOS_TRUE;
                    create.bDisableHostMigration = EOS_TRUE;
                    create.bRejoinAfterKickRequiresInvite = EOS_TRUE;
                    create.BucketId = Bucket;
                    Change.Phase = Step::Creating;
                    EOS_Lobby_CreateLobby(Lobbies, &create, this, Complete);
                    return {};
                }
                if (!Fields(body, {"invite", "worldPlayerId"})) return Error(400, "InvalidField");
                auto* offer = Find(body);
                if (!offer) return Error(410, "InvalidInvite");
                Change.Peer = offer->From;
                Change.Invite = *offer;
                Change.Player = player;
                offer->Handle.clear();
            }
            else return Error(501, "Unsupported");

            // Both sending and joining require a current EAS friendship. Map
            // the actual PUID used by EOS Lobbies, not an account hint in JSON.
            Change.Id = id;
            request.Started = true;
            EOS_Friends_QueryFriendsOptions query{};
            query.ApiVersion = EOS_FRIENDS_QUERYFRIENDS_API_LATEST;
            query.LocalUserId = Account;
            Change.Phase = Step::Friends;
            EOS_Friends_QueryFriends(Friends, &query, this, Complete);
            return {};
        }

    private:
        static void EOS_CALL OnAuth(const EOS_Auth_LoginCallbackInfo* data) noexcept
        {
            auto& s = *static_cast<Session*>(data->ClientData);
            if (s.Closing || !EOS_EResult_IsOperationComplete(data->ResultCode)) return;
            if (data->ResultCode == EOS_EResult::EOS_Canceled) s.Failure = "EOSLoginCancelled";
            else if (data->ResultCode != Success || !data->LocalUserId) s.Failure = "EOSLoginDenied";
            else
            {
                s.Account = data->LocalUserId;
                s.ConnectAccount();
            }
        }

        void ConnectAccount() noexcept
        {
            EOS_Auth_CopyIdTokenOptions copy{};
            copy.ApiVersion = EOS_AUTH_COPYIDTOKEN_API_LATEST;
            copy.AccountId = Account;
            Result<EOS_Auth_IdToken*, EOS_Auth_IdToken_Release> token;
            if (EOS_Auth_CopyIdToken(Auth, &copy, &token.Value) != Success || !token.Value || !token.Value->JsonWebToken)
            {
                Failure = "EOSTokenUnavailable";
                return;
            }
            EOS_Connect_Credentials credentials{};
            credentials.ApiVersion = EOS_CONNECT_CREDENTIALS_API_LATEST;
            credentials.Type = EOS_EExternalCredentialType::EOS_ECT_EPIC_ID_TOKEN;
            credentials.Token = token.Value->JsonWebToken;
            EOS_Connect_LoginOptions login{};
            login.ApiVersion = EOS_CONNECT_LOGIN_API_LATEST;
            login.Credentials = &credentials;
            Refreshing = true;
            EOS_Connect_Login(Connect, &login, this, OnConnect);
        }

        static void EOS_CALL OnConnect(const EOS_Connect_LoginCallbackInfo* data) noexcept
        {
            auto& s = *static_cast<Session*>(data->ClientData);
            if (s.Closing || !EOS_EResult_IsOperationComplete(data->ResultCode)) return;
            s.Refreshing = false;
            if (data->ResultCode == EOS_EResult::EOS_InvalidUser && !s.User && data->ContinuanceToken)
            {
                if (!s.AllowCreate)
                {
                    s.Failure = "EOSCreateUserRequired";
                    return;
                }
                EOS_Connect_CreateUserOptions create{};
                create.ApiVersion = EOS_CONNECT_CREATEUSER_API_LATEST;
                create.ContinuanceToken = data->ContinuanceToken;
                EOS_Connect_CreateUser(s.Connect, &create, &s, OnCreatedUser);
            }
            else if (data->ResultCode != Success || !data->LocalUserId || (s.User && s.User != data->LocalUserId))
                s.Failure = "EOSConnectDenied";
            else s.User = data->LocalUserId;
        }

        static void EOS_CALL OnCreatedUser(const EOS_Connect_CreateUserCallbackInfo* data) noexcept
        {
            auto& s = *static_cast<Session*>(data->ClientData);
            if (s.Closing || !EOS_EResult_IsOperationComplete(data->ResultCode)) return;
            if (data->ResultCode == Success && data->LocalUserId) s.User = data->LocalUserId;
            else s.Failure = "EOSCreateUserFailed";
        }

        static void EOS_CALL OnExpiration(const EOS_Connect_AuthExpirationCallbackInfo* data) noexcept
        {
            auto& s = *static_cast<Session*>(data->ClientData);
            if (!s.Closing && s.User && data->LocalUserId == s.User && !s.Refreshing) s.ConnectAccount();
        }

        static void EOS_CALL OnInvite(const EOS_Lobby_LobbyInviteReceivedCallbackInfo* data) noexcept
        {
            auto& s = *static_cast<Session*>(data->ClientData);
            if (s.Closing || !s.User || data->LocalUserId != s.User || !data->TargetUserId ||
                data->TargetUserId == s.User || !data->InviteId || !*data->InviteId) return;
            try
            {
                auto* slot = &s.Offers.front();
                for (auto& item : s.Offers)
                {
                    if (item.Native == data->InviteId) return;
                    if (item.Expires < slot->Expires) slot = &item;
                }
                *slot = {std::to_string(++s.Serial), data->InviteId, data->TargetUserId,
                         Clock::now() + std::chrono::seconds(s.Lifetime)};
            }
            catch (...) { s.Failure = "EOSInternal"; }
        }

        static void EOS_CALL OnExpired(const EOS_Lobby_RejectInviteCallbackInfo*) noexcept
        {
            // Expiry is enforced locally even when the remote offer is gone.
        }

        Offer* Find(const Json& body)
        {
            const auto key = Text(body, "invite");
            if (!key.empty())
                for (auto& offer : Offers)
                    if (offer.Handle == key && offer.Expires > Clock::now()) return &offer;
            return nullptr;
        }

        template<class T>
        static void EOS_CALL Complete(const T* data) noexcept
        {
            auto& s = *static_cast<Session*>(data->ClientData);
            if (s.Closing || !EOS_EResult_IsOperationComplete(data->ResultCode)) return;
            if constexpr (std::is_same_v<T, EOS_Lobby_CreateLobbyCallbackInfo> ||
                          std::is_same_v<T, EOS_Lobby_JoinLobbyCallbackInfo>)
            {
                if (data->ResultCode == Success && data->LobbyId)
                {
                    try { s.Change.Entered = data->LobbyId; }
                    catch (...) { s.Failure = "EOSInternal"; }
                }
            }
            s.Change.Result = data->ResultCode;
            s.Change.Done = true;
        }

        bool IsFriend() const
        {
            EOS_Connect_GetProductUserIdMappingOptions get{};
            get.ApiVersion = EOS_CONNECT_GETPRODUCTUSERIDMAPPING_API_LATEST;
            get.LocalUserId = User;
            get.AccountIdType = EOS_EExternalAccountType::EOS_EAT_EPIC;
            get.TargetProductUserId = Change.Peer;
            char id[EOS_EPICACCOUNTID_MAX_LENGTH + 1]{};
            int32_t length = sizeof(id);
            if (EOS_Connect_GetProductUserIdMapping(Connect, &get, id, &length) != Success) return false;
            EOS_Friends_GetStatusOptions status{};
            status.ApiVersion = EOS_FRIENDS_GETSTATUS_API_LATEST;
            status.LocalUserId = Account;
            status.TargetUserId = EOS_EpicAccountId_FromString(id);
            return status.TargetUserId && EOS_Friends_GetStatus(Friends, &status) == EOS_EFriendsStatus::EOS_FS_Friends;
        }

        bool ReadRoom(Json& room)
        {
            Details details;
            Info info;
            EOS_Lobby_CopyLobbyDetailsHandleOptions copy{};
            copy.ApiVersion = EOS_LOBBY_COPYLOBBYDETAILSHANDLE_API_LATEST;
            copy.LocalUserId = User;
            copy.LobbyId = Lobby.c_str();
            if (EOS_Lobby_CopyLobbyDetailsHandle(Lobbies, &copy, &details.Value) != Success ||
                !PrivateLobby(details.Value, info, Owner) || info.Value->LobbyId != Lobby) return false;
            const auto code = Attribute(details.Value);
            if (!WorldCode(code) || (!Code.empty() && Code != code)) return false;
            EOS_LobbyDetails_GetMemberCountOptions count{};
            count.ApiVersion = EOS_LOBBYDETAILS_GETMEMBERCOUNT_API_LATEST;
            const auto size = EOS_LobbyDetails_GetMemberCount(details.Value, &count);
            if (!size || size > MaxMembers) return false;
            auto members = Array();
            bool local = false, owner = false;
            for (uint32_t i = 0; i < size; ++i)
            {
                EOS_LobbyDetails_GetMemberByIndexOptions read{};
                read.ApiVersion = EOS_LOBBYDETAILS_GETMEMBERBYINDEX_API_LATEST;
                read.MemberIndex = i;
                auto member = EOS_LobbyDetails_GetMemberByIndex(details.Value, &read);
                if (!member) return false;
                local |= member == User;
                owner |= member == Owner;
                auto entry = Object({{"playerId", Json::MakeString(UserId(member))}});
                const auto player = Attribute(details.Value, member);
                if (WorldPlayer(player)) entry.Object.emplace_back("worldPlayerId", Json::MakeString(player));
                members.Array.push_back(std::move(entry));
            }
            if (!local || !owner) return false;
            Code = code;
            room = Object({{"lobbyId", Json::MakeString(Lobby)}, {"ownerId", Json::MakeString(UserId(Owner))},
                           {"code", Json::MakeString(Code)}, {"members", std::move(members)}});
            return true;
        }

        Response Snapshot()
        {
            Json room;
            if (!Lobby.empty() && !ReadRoom(room)) return Error(409, "LobbyChanged");
            auto invites = Array();
            const auto now = Clock::now();
            for (const auto& offer : Offers)
            {
                if (offer.Handle.empty() || offer.Expires <= now) continue;
                const auto seconds = std::chrono::ceil<std::chrono::seconds>(offer.Expires - now).count();
                invites.Array.push_back(Object({{"invite", Json::MakeString(offer.Handle)},
                    {"from", Json::MakeString(UserId(offer.From))},
                    {"expiresIn", Json::MakeNumber(static_cast<double>(seconds))}}));
            }
            return {200, Object({{"ok", Json::MakeBool(true)}, {"state", Json::MakeString("connected")},
                {"playerId", Json::MakeString(UserId(User))}, {"inviteTtlSeconds", Json::MakeNumber(Lifetime)},
                {"room", std::move(room)}, {"invites", std::move(invites)}})};
        }

        Response Finish(Response result)
        {
            Change = {};
            return result;
        }

        Response Leave(const char* rollback = nullptr)
        {
            Change.Phase = Step::Leaving;
            Change.Rollback = rollback;
            Change.Done = false;
            if (Owner == User)
            {
                EOS_Lobby_DestroyLobbyOptions destroy{};
                destroy.ApiVersion = EOS_LOBBY_DESTROYLOBBY_API_LATEST;
                destroy.LobbyId = Lobby.c_str();
                destroy.LocalUserId = User;
                EOS_Lobby_DestroyLobby(Lobbies, &destroy, this, Complete);
            }
            else
            {
                EOS_Lobby_LeaveLobbyOptions leave{};
                leave.ApiVersion = EOS_LOBBY_LEAVELOBBY_API_LATEST;
                leave.LocalUserId = User;
                leave.LobbyId = Lobby.c_str();
                EOS_Lobby_LeaveLobby(Lobbies, &leave, this, Complete);
            }
            return {};
        }

        Response Join()
        {
            if (Change.Invite.Expires <= Clock::now()) return Finish(Error(410, "InvalidInvite"));
            Details details;
            Info info;
            EOS_Lobby_CopyLobbyDetailsHandleByInviteIdOptions copy{};
            copy.ApiVersion = EOS_LOBBY_COPYLOBBYDETAILSHANDLEBYINVITEID_API_LATEST;
            copy.InviteId = Change.Invite.Native.c_str();
            if (EOS_Lobby_CopyLobbyDetailsHandleByInviteId(Lobbies, &copy, &details.Value) != Success ||
                !PrivateLobby(details.Value, info, Change.Peer))
                return Finish(Error(403, "UntrustedLobby"));
            Change.ExpectedLobby = info.Value->LobbyId;
            EOS_Lobby_JoinLobbyOptions join{};
            join.ApiVersion = EOS_LOBBY_JOINLOBBY_API_LATEST;
            join.LobbyDetailsHandle = details.Value;
            join.LocalUserId = User;
            Change.Phase = Step::Joining;
            EOS_Lobby_JoinLobby(Lobbies, &join, this, Complete);
            return {};
        }

        Response Publish()
        {
            Result<EOS_HLobbyModification, EOS_LobbyModification_Release> edit;
            EOS_Lobby_UpdateLobbyModificationOptions modify{};
            modify.ApiVersion = EOS_LOBBY_UPDATELOBBYMODIFICATION_API_LATEST;
            modify.LocalUserId = User;
            modify.LobbyId = Lobby.c_str();
            if (EOS_Lobby_UpdateLobbyModification(Lobbies, &modify, &edit.Value) != Success ||
                (Owner == User && !AddAttribute(edit.Value, Code, false)) ||
                (!Change.Player.empty() && !AddAttribute(edit.Value, Change.Player, true)))
                return Leave("MetadataFailed");
            EOS_Lobby_UpdateLobbyOptions update{};
            update.ApiVersion = EOS_LOBBY_UPDATELOBBY_API_LATEST;
            update.LobbyModificationHandle = edit.Value;
            Change.Phase = Step::Publishing;
            EOS_Lobby_UpdateLobby(Lobbies, &update, this, Complete);
            return {};
        }

        Response Entered()
        {
            if (!Change.Id) return Leave("LobbyCancelled");
            if (Owner != User && Change.Invite.Expires <= Clock::now()) return Leave("InvalidInvite");
            auto snapshot = Snapshot();
            if (snapshot.Status != 200) return Leave("UntrustedLobby");
            return Finish(std::move(snapshot));
        }

        Response Advance()
        {
            const bool success = Change.Result == Success;
            Change.Done = false;
            switch (Change.Phase)
            {
            case Step::Friends:
            {
                if (!Change.Id || !success) return Finish(Error(403, "FriendsUnavailable"));
                EOS_Connect_QueryProductUserIdMappingsOptions query{};
                query.ApiVersion = EOS_CONNECT_QUERYPRODUCTUSERIDMAPPINGS_API_LATEST;
                query.LocalUserId = User;
                query.ProductUserIds = &Change.Peer;
                query.ProductUserIdCount = 1;
                Change.Phase = Step::Mapping;
                EOS_Connect_QueryProductUserIdMappings(Connect, &query, this, Complete);
                return {};
            }
            case Step::Mapping:
            {
                if (!Change.Id || !success || !IsFriend()) return Finish(Error(403, "NotFriend"));
                if (!Change.Invite.Native.empty()) return Join();
                Json current;
                if (Owner != User || !ReadRoom(current)) return Finish(Error(409, "LobbyChanged"));
                EOS_Lobby_SendInviteOptions send{};
                send.ApiVersion = EOS_LOBBY_SENDINVITE_API_LATEST;
                send.LobbyId = Lobby.c_str();
                send.LocalUserId = User;
                send.TargetUserId = Change.Peer;
                Change.Phase = Step::Sending;
                EOS_Lobby_SendInvite(Lobbies, &send, this, Complete);
                return {};
            }
            case Step::Sending:
                if (!success) return Finish(Error(503, "InviteFailed"));
                return Finish({200, Object({{"ok", Json::MakeBool(true)}, {"sent", Json::MakeBool(true)}})});
            case Step::Rejecting:
                if (!success) return Finish(Error(410, "InvalidInvite"));
                return Finish({200, Object({{"ok", Json::MakeBool(true)}, {"accepted", Json::MakeBool(false)}})});
            case Step::Creating:
            case Step::Joining:
            {
                const bool creating = Change.Phase == Step::Creating;
                if (!success || Change.Entered.empty())
                {
                    Code.clear();
                    return Finish(Error(403, creating ? "CreateDenied" : "JoinDenied"));
                }
                Lobby = std::move(Change.Entered);
                Owner = creating ? User : Change.Peer;
                if (!Change.Id) return Leave("LobbyCancelled");
                if (!creating)
                {
                    Code.clear();
                    Json room;
                    if (Lobby != Change.ExpectedLobby || Change.Invite.Expires <= Clock::now() || !ReadRoom(room))
                        return Leave("UntrustedLobby");
                    if (Change.Player.empty()) return Entered();
                }
                return Publish();
            }
            case Step::Publishing:
                if (!success) return Leave("MetadataFailed");
                return Entered();
            case Step::Leaving:
                if (!success && Change.Result != EOS_EResult::EOS_NotFound)
                {
                    CleanupFailed = true;
                    return Finish(Error(503, "LeaveFailed"));
                }
                Lobby.clear();
                Code.clear();
                Owner = nullptr;
                CleanupFailed = false;
                if (Change.Rollback) return Finish(Error(409, Change.Rollback));
                return Finish(State("idle"));
            default:
                return Finish(Error(500, "EOSInternal"));
            }
        }

        EOS_HPlatform Platform = nullptr;
        EOS_HAuth Auth = nullptr;
        EOS_HConnect Connect = nullptr;
        EOS_HFriends Friends = nullptr;
        EOS_HLobby Lobbies = nullptr;
        EOS_NotificationId Invited = EOS_INVALID_NOTIFICATIONID;
        EOS_NotificationId Expiring = EOS_INVALID_NOTIFICATIONID;
        EOS_EpicAccountId Account = nullptr;
        EOS_ProductUserId User = nullptr;
        EOS_ProductUserId Owner = nullptr;
        bool AllowCreate = false, Refreshing = false, Closing = false, CleanupFailed = false;
        const char* Failure = nullptr;
        int Lifetime = 90;
        Clock::time_point Deadline{};
        std::string Lobby, Code;
        std::array<Offer, 32> Offers{};
        uint64_t Serial = GetTickCount64();
        Transition Change;
    };

    struct Provider
    {
        Library Sdk; // destroy the platform and its callback context first
        std::unique_ptr<Session> Active;
        std::map<NetOperation, Request> Requests;
        std::string Reply;

        Response Pump(NetOperation id, Request& request)
        {
            const auto& body = request.Body;
            const auto& method = request.Method;
            if (method == "Capabilities")
            {
                if (!Fields(body, {})) return Error(400, "InvalidField");
                auto methods = Array();
                for (auto* name : {"Guest", "Poll", "CreateRoom", "JoinRoom", "Invite", "Leave", "Capabilities"})
                    methods.Array.push_back(Json::MakeString(name));
                return {200, Object({{"ok", Json::MakeBool(true)}, {"provider", Json::MakeString("EOS")},
                    {"capabilities", std::move(methods)}})};
            }
            if (Active)
            {
                if (method == "Leave" && Fields(body, {}) && Active->SigningIn())
                {
                    Active.reset();
                    return State("idle");
                }
                if (auto failure = Active->Tick())
                {
                    Active.reset();
                    return Error(401, failure);
                }
            }
            if (method == "Guest")
            {
                int ttl = Integer(body, "inviteTtlSeconds", 90, 5, 300);
                auto* create = body.Find("createUser");
                if (!Fields(body, {"inviteTtlSeconds", "createUser"}) || ttl < 0 ||
                    (create && create->type != Json::Type::Bool)) return Error(400, "InvalidField");
                if (!Active)
                {
                    if (auto error = Sdk.Open()) return Error(503, error);
                    auto session = std::make_unique<Session>();
                    if (auto error = session->Login(ttl, create && create->AsBool())) return Error(503, error);
                    Active = std::move(session);
                }
            }
            if (!Active) return Error(401, "GuestRequired");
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
            const auto result = provider.Pump(id, provider.Requests.at(id));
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
            provider.Active.reset();
            constexpr static char failure[] = R"({"ok":false,"error":"EOSInternal"})";
            *data = failure;
            *size = sizeof(failure) - 1;
            *status = 500;
        }
        return true;
    }

    Provider* Instance = nullptr;

    void Destroy(void* context) noexcept
    {
        Instance = nullptr;
        delete static_cast<Provider*>(context);
    }

    bool Install(World::WorldContext&, const WeHostApi& host) noexcept
    {
        if (Instance || host.AbiVersion != WE_PLUGIN_ABI_VERSION || host.StructSize < sizeof(WeHostApi)) return false;
        try
        {
            auto provider = std::make_unique<Provider>();
            const OnlineProviderV1 api{sizeof(OnlineProviderV1), 1, provider.get(), Start, Poll, Cancel,
                Identity | Rooms | Invitations, 0};
            if (!RegisterManagedOnlineProvider("eos", api, Destroy)) return false;
            Instance = provider.release();
            return true;
        }
        catch (...) { return false; }
    }

    void Remove(World::WorldContext&) noexcept
    {
        if (Instance) UnregisterOnlineProvider("eos", Instance);
    }
}

extern "C" __declspec(dllexport) const World::Plugins::WePlugin* WePluginQuery(uint32_t abi)
{
    using namespace World::Plugins;
    if (abi != WE_PLUGIN_ABI_VERSION) return nullptr;
    static const char* const provides[] = {"online.eos"};
    static const WePlugin plugin = [] {
        WePlugin value;
        value.Id = "we.online.eos";
        value.Name = "Epic Online Services";
        value.Version = "1.0.0";
        value.Provides = provides;
        value.ProvidesCount = 1;
        value.Register = Install;
        value.Unregister = Remove;
        return value;
    }();
    return &plugin;
}
