#include "GameAPI.h"
#include "Systems/VaultAuthority.h"

namespace World::Game
{
    // The level script owns only the client UI and its three subscriptions.
    void AttachProjectSystems(Scene& scene)
    {
        scene.RegisterSystem<Vault::Authority>(scene);
    }

    void DetachProjectSystems(Scene& scene)
    {
        scene.UnregisterSystem<Vault::Authority>();
    }
}
