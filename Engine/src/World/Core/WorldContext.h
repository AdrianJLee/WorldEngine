#pragma once

#include "World/Core/RuntimeContract.h"
#include "World/Modules/ModuleManager.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Core/Vfs/Vfs.h"
#include "World/Core/ResourceTable.h"

#include <cstddef>
#include <vector>

namespace World
{
	class Scene;

	class WLD_API WorldContext
	{
	public:
		WorldContext();
		~WorldContext();
		WorldContext(const WorldContext&) = delete;
		WorldContext& operator=(const WorldContext&) = delete;

		Schema::SchemaRegistry& Schemas() { return m_Schemas; }
		const Schema::SchemaRegistry& Schemas() const { return m_Schemas; }
		Modules::ModuleManager& Modules() { return m_Modules; }
		const Modules::ModuleManager& Modules() const { return m_Modules; }
		World::Vfs::Vfs& Vfs() { return m_Vfs; }
		const World::Vfs::Vfs& Vfs() const { return m_Vfs; }

		ResourceTable& Resources() { return m_Resources; }
		const ResourceTable& Resources() const { return m_Resources; }

		//
		//
		//
		void AddSceneSystemsHook(void (*attach)(Scene&), void (*detach)(Scene&));
		void RemoveSceneSystemsHook(void (*attach)(Scene&), void (*detach)(Scene&));
		void RunSceneAttachHooks(Scene& scene);
		void RunSceneDetachHooks(Scene& scene);
		bool HasSceneSystemsHooks() const { return !m_SceneSystemsHooks.empty(); }

		static uint64_t LayoutFingerprint();
	private:
		struct SceneSystemsHook
		{
			void (*Attach)(Scene&) = nullptr;
			void (*Detach)(Scene&) = nullptr;
		};

		World::Vfs::Vfs m_Vfs;
		Schema::SchemaRegistry m_Schemas;
		Modules::ModuleManager m_Modules;
		std::vector<SceneSystemsHook> m_SceneSystemsHooks;
		ResourceTable m_Resources;
	};

}

namespace World
{
	inline uint64_t WorldContext::LayoutFingerprint()
	{
		uint64_t h = LayoutHash::kOffsetBasis;
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(WorldContext, m_Vfs)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(WorldContext, m_Schemas)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(WorldContext, m_Modules)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(WorldContext, m_SceneSystemsHooks)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(WorldContext, m_Resources)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(sizeof(WorldContext)));
		return h;
	}
}
