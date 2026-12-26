#include "GameAPI.h"
#include "Systems/VaultAuthority.h"
#include "World/Core/Application.h"
#include "World/Core/EngineHostMode.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiHost.h"

namespace World::Game::Vault
{
    class Client final : public ISystem
    {
    public:
        std::string_view Name() const override { return "VaultClient"; }

        Client()
        {
            // Bind before the first FixedStep so a late join never misses its baseline.
            for (uint32_t id : {Result, State, Inventory})
            {
                if (NetSession::Get().OnRequired(id, [](const MessageView& message, void* context) {
                    static_cast<Client*>(context)->Receive(message);
                }, this))
                    m_Subscriptions[m_Count++] = id;
                else
                    WLD_CORE_ERROR("[Vault] cannot bind message {}", id);
            }
        }

        ~Client() override
        {
            for (size_t i = 0; i < m_Count; ++i)
                NetSession::Get().On(m_Subscriptions[i], nullptr, nullptr);
            if (m_Commands.IsValid() && Gameplay::GameApp::Exists())
                Gameplay::GameApp::Get().Events().Unsubscribe(m_Commands);
            if (m_Ui && UiHost::GetActive() == m_Ui)
                m_Ui->CloseDocument();
        }

        void Update(Scene&, Timestep) override
        {
            // Runtime captures the cursor after loading the level. Open the HUD
            // and release the pointer on the first frame, never on a server.
            if (!m_Attempted)
            {
                auto* ui = UiHost::GetActive();
                auto* app = Gameplay::GameApp::TryGet();
                if (!ui || !app)
                    return;
                m_Attempted = true;
                if (!ui->OpenDocument("ui/Vault.wui"))
                    return;
                m_Ui = ui;
                if (!NetSession::Get().CanHost())
                {
                    ui->SetProperty("host", "disabled", "true");
                    ui->SetProperty("host", "label", "Client build");
                }
                if (Application::HasInstance())
                {
                    auto& window = Application::Get().GetWindow();
                    window.SetCursorLocked(false);
                    window.SetCursorVisible(true);
                }
                m_Commands = app->Events().Subscribe<UI::UiCommandEvent>(
                    [this](const auto& event) { Command(event.Command); });
            }
            if (!m_Ui || m_Ui != UiHost::GetActive())
                return;

            auto& net = NetSession::Get();
            CheckSession();
            const auto player = net.LocalId();
            const auto members = net.PlayerCount();
            const bool ready = net.Ready(player);
            if (m_Phase != net.State() || player != m_Player || members != m_Members || ready != m_Ready)
            {
                m_Player = player;
                m_Members = members;
                m_Phase = net.State();
                m_Ready = ready;
                m_Dirty = true;
                if (!player)
                    m_Carrying = false;
                if (m_Phase == Network::Phase::Failed)
                    m_Hint = net.Error();
            }
            if (!m_Dirty)
                return;
            m_Dirty = false;
            const std::string status = !player
                ? (m_Phase == Network::Phase::Connecting ? "Connecting..." : "Offline")
                : "Player " + std::to_string(player) + (ready ? "   Ready" : "   Not ready")
                    + "   Members " + std::to_string(members);
            m_Ui->SetProperty("status", "text", status + "   Inventory: " + (m_Carrying ? "key" : "empty"));
            m_Ui->SetProperty("hint", "text", m_Hint);
        }

    private:
        void Command(std::string_view command)
        {
            auto& net = NetSession::Get();
            if (command == "vault.host" || command == "vault.join")
            {
                if (net.GetRole() != Network::Role::Offline || (command == "vault.host" && !net.CanHost()))
                    return;
                const auto operation = command == "vault.host" ? net.Host() : net.Join("127.0.0.1");
                m_Hint = operation && net.Operation(operation) != Network::OperationState::Failed
                    ? "Press Ready once connected." : net.Error();
            }
            else if (command == "vault.ready")
                m_Hint = net.SetReady(true) ? "Take the amber key." : "Connect to a room first.";
            else if (command == "vault.take" || command == "vault.open")
            {
                const std::string_view action = command == "vault.take" ? "take" : "open";
                if (!net.Send(Action, action.data(), uint32_t(action.size()), 0, Key))
                    m_Hint = "Join a room and press Ready.";
            }
            else
                return;
            m_Dirty = true;
        }

        void CheckSession()
        {
            const auto generation = NetSession::Get().SessionGeneration();
            if (generation == m_Generation) return;
            m_Generation = generation;
            m_Hint = "Ready up and take the amber key.";
            m_Dirty = true;
            m_Carrying = false;
        }

        void Receive(const MessageView& message)
        {
            CheckSession();
            const auto body = Body(message);
            if (message.Id == Result)
                m_Hint = body;
            else if (message.Object != Key)
                return;
            else if (message.Id == Inventory)
            {
                m_Carrying = message.Type == Network::Notice::Field && body == "key";
                if (message.Type == Network::Notice::Field)
                    LogEvent(m_Carrying ? "private inventory key" : "private inventory empty");
            }
            else if (message.Id == State)
            {
                if (body == "open")
                    m_Hint = "Vault open!";
                else if (body == "available")
                    m_Hint = "The key is available again.";
                else if (body.substr(0, 6) == "taken:")
                    m_Hint = "Player " + std::string(body.substr(6)) + " took the key.";
            }
            m_Dirty = true;
        }

        UiHost* m_Ui = nullptr;
        uint64_t m_Generation = 0;
        Gameplay::EventBus::Subscription m_Commands;
        uint32_t m_Subscriptions[3]{};
        size_t m_Count = 0;
        std::string m_Hint = "Host or join a local room, then press Ready.";
        uint32_t m_Player = 0, m_Members = 0;
        Network::Phase m_Phase = Network::Phase::Offline;
        bool m_Ready = false, m_Carrying = false, m_Dirty = true, m_Attempted = false;
    };
}

namespace World::Game
{
    void AttachProjectSystems(Scene& scene)
    {
        scene.RegisterSystem<Vault::Authority>(scene);
        if (!EngineEnvironment::IsHeadless())
            scene.RegisterSystem<Vault::Client>();
    }

    void DetachProjectSystems(Scene& scene)
    {
        scene.UnregisterSystem<Vault::Client>();
        scene.UnregisterSystem<Vault::Authority>();
    }
}
