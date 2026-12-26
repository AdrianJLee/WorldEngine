#include "wldpch.h"
#include "World/Modules/ModuleManager.h"
#include "World/Network/OnlineProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Utils/DynamicLibrary.h"

#include <algorithm>
#include <vector>

namespace World::Modules
{
	namespace
	{
		const char* ModuleContractError(const WeModule* module)
		{
			if (!module) return "module query returned null (host ABI rejected)";
			if (module->StructSize != sizeof(WeModule)) return "module struct size mismatch";
			if (module->AbiVersion != WE_MODULE_ABI_VERSION) return "module ABI version mismatch";
			if (!module->Register) return "module has no registration entry";
			return nullptr;
		}

	}

	ModuleManager::~ModuleManager()
	{
		// WorldContext normally calls UnloadAll. A refused unload can leave a
		// client alive beyond the context; revoke its DLL calls before FreeLibrary.
		for (auto it = m_Entries.rbegin(); it != m_Entries.rend(); ++it)
		{
			Network::ProviderModules::Scope closing(it->Library.get());
		}
	}

	const char* ModuleManager::StatusName(Status status)
	{
		switch (status)
		{
			case Status::Ok: return "ok";
			case Status::NotFound: return "module file not found";
			case Status::LoadFailed: return "library load failed";
			case Status::MissingEntry: return "missing WeGameModuleQuery export";
			case Status::AbiMismatch: return "module ABI/struct mismatch";
			case Status::RegistrationFailed: return "module registration failed";
			case Status::AlreadyLoaded: return "module id already loaded";
			case Status::NotSafePoint: return "not at a script reload safe point";
			default: return "unknown";
		}
	}

	ModuleManager::Status ModuleManager::Load(const std::filesystem::path& path, WorldContext& context, std::string* error)
	{
		if (!std::filesystem::exists(path))
		{
			if (error) *error = "module not found: " + path.string();
			return Status::NotFound;
		}

		auto library = std::make_unique<DynamicLibrary>();
		if (!library->Load(path.string()))
		{
			const std::string message = library->GetLastError();
			if (error) *error = message + " (" + path.string() + ")";
			return Status::LoadFailed;
		}

		using QueryFunc = const WeModule* (*)(uint32_t hostAbiVersion);
		const auto query = reinterpret_cast<QueryFunc>(library->GetSymbol("WeGameModuleQuery"));
		if (!query)
		{
			library->Unload();
			if (error) *error = "WeGameModuleQuery export missing in " + path.string();
			return Status::MissingEntry;
		}

		const WeModule* module = query(WE_MODULE_ABI_VERSION);
		if (const char* contractError = ModuleContractError(module))
		{
			library->Unload();
			if (error) *error = std::string(contractError) + " (" + path.string() + ")";
			return Status::AbiMismatch;
		}

		Network::ProviderModules::Scope registration(library.get(), reinterpret_cast<const void*>(module->Register));
		bool registered = false;
		try
		{
			registered = module->Register(context);
		}
		catch (...)
		{
			if (error) *error = "module registration raised an exception for " + path.string();
			return Status::RegistrationFailed;
		}
		if (!registered)
		{
			if (error) *error = "module registration failed for " + path.string();
			return Status::RegistrationFailed;
		}

		m_Entries.push_back({ path.string(), std::move(library), module });
		registration.Commit();
		WLD_CORE_INFO("Module '{0}' loaded and registered", module->Id ? module->Id : "(unnamed)");
		return Status::Ok;
	}

	ModuleManager::Status ModuleManager::UnloadAt(size_t index, WorldContext& context, std::string* error)
	{
		if (index >= m_Entries.size())
		{
			if (error) *error = "module index out of range";
			return Status::NotFound;
		}

		if (!Network::ProviderModules::CanUnload(m_Entries[index].Library.get(), error))
			return Status::NotSafePoint;

		Entry entry = std::move(m_Entries[index]);
		m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(index));

		const std::string moduleId = entry.Module && entry.Module->Id ? entry.Module->Id : std::string("(unnamed)");
		{
			Network::ProviderModules::Scope closing(entry.Library.get());
			if (entry.Module && entry.Module->Unregister)
				entry.Module->Unregister(context);
		}
		if (entry.Library)
			entry.Library->Unload();
		WLD_CORE_INFO("Module '{0}' unloaded", moduleId);
		return Status::Ok;
	}

	ModuleManager::Status ModuleManager::Unload(const std::string& moduleId, WorldContext& context, std::string* error)
	{
		for (size_t index = 0; index < m_Entries.size(); ++index)
		{
			const WeModule* module = m_Entries[index].Module;
			if (module && module->Id && moduleId == module->Id)
				return UnloadAt(index, context, error);
		}
		if (error) *error = "module not loaded: " + moduleId;
		return Status::NotFound;
	}

	const WeModule* ModuleManager::FindById(const std::string& moduleId) const
	{
		for (const Entry& entry : m_Entries)
			if (entry.Module && entry.Module->Id && moduleId == entry.Module->Id)
				return entry.Module;
		return nullptr;
	}

	std::filesystem::path ModuleManager::PathOf(const std::string& moduleId) const
	{
		for (const Entry& entry : m_Entries)
			if (entry.Module && entry.Module->Id && moduleId == entry.Module->Id)
				return entry.Path;
		return {};
	}

	void ModuleManager::UnloadAll(WorldContext& context)
	{
		for (size_t index = m_Entries.size(); index > 0; --index)
		{
			std::string reason;
			if (UnloadAt(index - 1, context, &reason) != Status::Ok)
				WLD_CORE_WARN("Module unload deferred: {0}", reason);
		}
	}
}
