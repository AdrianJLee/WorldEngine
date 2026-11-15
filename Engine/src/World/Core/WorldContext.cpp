#include "wldpch.h"
#include "World/Core/WorldContext.h"
#include "World/Core/RuntimeContract.h"
#include "World/Schema/Generated/World/WorldSchemaRegistration.h"
#include "World/Scene/Scene.h"
#include "World/Utils/DynamicLibrary.h"

#include <algorithm>

namespace World
{
	WorldContext::WorldContext()
	{
		if (!Schema::RegisterWorldSchemaModule(m_Schemas))
			WLD_CORE_ERROR("WorldContext: built-in World schema module reported a registration error");
	}

	WorldContext::~WorldContext()
	{
		m_Modules.UnloadAll(*this);
		Schema::UnregisterWorldSchemaModule(m_Schemas);
	}

	void WorldContext::AddSceneSystemsHook(void (*attach)(Scene&), void (*detach)(Scene&))
	{
		if (attach == nullptr)
			return;
		const auto existing = std::find_if(m_SceneSystemsHooks.begin(), m_SceneSystemsHooks.end(),
			[attach, detach](const SceneSystemsHook& hook) { return hook.Attach == attach && hook.Detach == detach; });
		if (existing != m_SceneSystemsHooks.end())
			return;
		m_SceneSystemsHooks.push_back({ attach, detach });
	}

	void WorldContext::RemoveSceneSystemsHook(void (*attach)(Scene&), void (*detach)(Scene&))
	{
		m_SceneSystemsHooks.erase(
			std::remove_if(m_SceneSystemsHooks.begin(), m_SceneSystemsHooks.end(),
				[attach, detach](const SceneSystemsHook& hook) { return hook.Attach == attach && hook.Detach == detach; }),
			m_SceneSystemsHooks.end());
	}

	void WorldContext::RunSceneAttachHooks(Scene& scene)
	{
		for (const SceneSystemsHook& hook : m_SceneSystemsHooks)
		{
			if (hook.Attach)
				hook.Attach(scene);
		}
	}

	void WorldContext::RunSceneDetachHooks(Scene& scene)
	{
		for (auto it = m_SceneSystemsHooks.rbegin(); it != m_SceneSystemsHooks.rend(); ++it)
		{
			if (it->Detach)
				it->Detach(scene);
		}
	}

	bool RuntimeLayoutMatches(uint64_t hostSceneSize, uint64_t hostWorldContextSize,
		uint64_t hostSceneFingerprint, uint64_t hostWorldContextFingerprint,
		uint32_t hostModuleAbiVersion)
	{
		return hostSceneSize == sizeof(Scene)
			&& hostWorldContextSize == sizeof(WorldContext)
			&& hostSceneFingerprint == Scene::LayoutFingerprint()
			&& hostWorldContextFingerprint == WorldContext::LayoutFingerprint()
			&& hostModuleAbiVersion == Modules::WE_MODULE_ABI_VERSION;
	}
}
