#include "wldpch.h"

#include "World/Modules/GameModuleReload.h"
#include "World/Core/WorldContext.h"
#include "World/Modules/GameModuleHost.h"
#include "World/Scene/Scene.h"

#include <filesystem>
#include <system_error>

namespace World::Modules
{
	namespace
	{
		std::string RollbackFileName()
		{
			return "Game.rollback-" + std::to_string(WE_MODULE_ABI_VERSION) + ".dll";
		}

		bool HasRunningScene(const WorldContext& context, std::string* reason)
		{
			if (!context.HasSceneSystemsHooks())
				return false;
			for (const Scene* scene : Scene::LiveScenes(&context))
			{
				if (scene && scene->IsRunning())
				{
					if (reason)
						*reason = "a scene is running (stop Play/Simulate before unloading module systems)";
					return true;
				}
			}
			return false;
		}

		// The unload and load steps can straddle a project's first build.
		// Only the rollback copy belongs to the previous image.
		std::filesystem::path s_LastRollback;
	}

	bool GameModuleReload::IsUnloaded(const WorldContext& context)
	{
		return context.Modules().FindById(GameModuleId) == nullptr;
	}

	bool GameModuleReload::Unload(WorldContext& context, Scene* scene, GameModuleReloadResult* result)
	{
		GameModuleReloadResult local;
		GameModuleReloadResult& out = result ? *result : local;
		out = GameModuleReloadResult {};

		if (scene && !scene->CanApplyModuleReload())
		{
			out.Status = ModuleManager::Status::NotSafePoint;
			out.Message = "not at a script reload safe point (inside a callback, structural commit or stop)";
			return false;
		}
		{
			std::string reason;
			if (HasRunningScene(context, &reason))
			{
				out.Status = ModuleManager::Status::NotSafePoint;
				out.Message = reason;
				return false;
			}
		}

		const std::filesystem::path loaded = context.Modules().PathOf(GameModuleId);
		if (loaded.empty())
		{
			out.Status = ModuleManager::Status::NotFound;
			out.Message = "Game module is not loaded";
			return false;
		}
		out.ModulePath = loaded.string();

		const std::filesystem::path rollback = loaded.parent_path() / RollbackFileName();
		std::error_code copyError;
		if (loaded != rollback)
			std::filesystem::copy_file(loaded, rollback, std::filesystem::copy_options::overwrite_existing, copyError);
		if (copyError)
			out.Diagnostics.push_back("rollback copy failed: " + copyError.message());
		else
			out.RollbackPath = rollback.string();

		std::string error;
		out.Status = context.Modules().Unload(GameModuleId, context, &error);
		if (out.Status != ModuleManager::Status::Ok)
		{
			out.Message = "unload failed: " + error;
			return false;
		}
		s_LastRollback = copyError ? std::filesystem::path{} : rollback;
		out.ModuleUnloaded = true;
		out.Message = "Game module unloaded, file can be rebuilt";
		return true;
	}

	bool GameModuleReload::Load(WorldContext& context, Scene* scene, GameModuleReloadResult* result)
	{
		GameModuleReloadResult local;
		GameModuleReloadResult& out = result ? *result : local;
		out = GameModuleReloadResult {};

		if (context.Modules().FindById(GameModuleId))
		{
			out.Status = ModuleManager::Status::AlreadyLoaded;
			out.Message = "Game module is already loaded";
			return false;
		}
		if (scene && !scene->CanApplyModuleReload())
		{
			out.Status = ModuleManager::Status::NotSafePoint;
			out.Message = "not at a script reload safe point (inside a callback, structural commit or stop)";
			return false;
		}

		const auto path = GameModuleHost::ResolveDefaultPath();
		out.ModulePath = path.string();

		std::string error;
		out.Status = context.Modules().Load(path, context, &error);
		if (out.Status == ModuleManager::Status::Ok)
		{
			if (const WeModule* module = context.Modules().FindById(GameModuleId))
				out.AbiVersion = module->AbiVersion;
			s_LastRollback.clear();
			out.Message = "Game module loaded";
			return true;
		}

		out.Message = "load failed: " + error;
		const std::filesystem::path rollback = s_LastRollback;
		if (rollback.empty() || !std::filesystem::exists(rollback))
		{
			out.Diagnostics.push_back("no rollback copy at " + rollback.string());
			return false;
		}
		std::string rollbackError;
		const ModuleManager::Status rollbackStatus = context.Modules().Load(rollback, context, &rollbackError);
		if (rollbackStatus != ModuleManager::Status::Ok)
		{
			out.Diagnostics.push_back("rollback load failed: " + rollbackError);
			return false;
		}
		out.RolledBack = true;
		out.ModulePath = rollback.string();
		out.RollbackPath = rollback.string();
		if (const WeModule* module = context.Modules().FindById(GameModuleId))
			out.AbiVersion = module->AbiVersion;
		out.Message += "; rolled back to the previous module copy";
		return false;
	}

	bool GameModuleReload::Reload(WorldContext& context, Scene* scene, GameModuleReloadResult* result)
	{
		GameModuleReloadResult unloaded;
		if (!Unload(context, scene, &unloaded))
		{
			if (result) *result = unloaded;
			return false;
		}

		GameModuleReloadResult loaded;
		const bool ok = Load(context, scene, &loaded);
		if (result)
		{
			*result = loaded;
			result->InstancesDrained = unloaded.InstancesDrained;
			result->ModuleUnloaded = false;
			if (result->ModulePath.empty()) result->ModulePath = unloaded.ModulePath;
			if (result->RollbackPath.empty()) result->RollbackPath = unloaded.RollbackPath;
			result->Diagnostics.insert(result->Diagnostics.begin(),
				unloaded.Diagnostics.begin(), unloaded.Diagnostics.end());
			if (!result->Message.empty())
				result->Message = unloaded.Message + " -> " + result->Message;
		}
		return ok;
	}
}
