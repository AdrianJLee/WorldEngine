#pragma once

#include "World/Core/Export.h"
#include "World/Core/Core.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Scene.h"

#include <map>
#include <memory>
#include <string>

namespace World
{
	class WorldContext;
}

namespace World::Ai
{
	//
	//
	class WLD_API SceneAuthoring
	{
	public:
		static SceneAuthoring& Get();
		static void RegisterCommands(class CommandRegistry& reg);

		bool Open(const std::string& path, std::string* outError);
		bool CreateLevel(const std::string& path, const std::string& id, std::string* outError);
		bool Save(std::string* outError);
		void Close();

		bool IsOpen() const { return m_Scene != nullptr; }
		bool IsDirty() const { return m_Dirty; }
		const std::string& EntryPath() const { return m_EntryPath; }
		Scene* GetScene() const { return m_Scene.get(); }
		Level::LevelPackage* GetPackage() { return &m_Package; }

		void MarkDirty() { m_Dirty = true; }

		Entity ResolveEntity(const std::map<std::string, std::string>& args, std::string* outError);

		std::string ResolveEntryPath(const std::string& path) const;

	private:
		SceneAuthoring() = default;

		std::unique_ptr<WorldContext> m_Context;
		Ref<Scene> m_Scene;
		Level::LevelPackage m_Package;
		std::string m_EntryPath;
		bool m_Dirty = false;
	};
}
