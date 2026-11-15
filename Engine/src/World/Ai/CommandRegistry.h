#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace World::Ai
{
	enum class CommandEffect : uint8_t
	{
		Read,
		Write,
		Exec
	};

	enum class CommandScope : uint8_t
	{
		EditorOnly,
		RuntimeOnly,
		Both
	};

	WLD_API const char* CommandEffectToString(CommandEffect effect);
	WLD_API CommandEffect StringToCommandEffect(const std::string& str);

	WLD_API const char* CommandScopeToString(CommandScope scope);
	WLD_API CommandScope StringToCommandScope(const std::string& str);

	struct WLD_API CommandDescriptor
	{
		using Handler = std::function<bool(const std::map<std::string, std::string>& args,
			std::string& result, std::string& error)>;

		std::string name;
		std::string description;
		CommandEffect effect = CommandEffect::Read;
		CommandScope scope = CommandScope::Both;
		std::string owner = "engine";
		std::string paramsSchema = "{}";
		std::string resultSchema = "{}";
		Handler handler;
	};

	class WLD_API CommandRegistry
	{
	public:
		static CommandRegistry& Get();
		static void Shutdown();

		CommandRegistry();
		~CommandRegistry() = default;

		CommandRegistry(const CommandRegistry&) = delete;
		CommandRegistry& operator=(const CommandRegistry&) = delete;

		bool RegisterCommand(CommandDescriptor desc);
		bool UnregisterCommand(const std::string& name);
		void UnregisterByOwner(const std::string& owner);
		bool HasCommand(const std::string& name) const;
		const CommandDescriptor* GetDescriptor(const std::string& name) const;
		std::vector<CommandDescriptor> GetAllDescriptors() const;

		bool Dispatch(const std::string& name,
			const std::map<std::string, std::string>& args,
			std::string& result,
			std::string& error);

		std::string ExportCapabilities(const std::string& filterScope = "",
			const std::string& filterEffect = "") const;

		void ClearUserCommands();

		void ResetAll();

	private:
		void RegisterBuiltinCommands();

		mutable std::mutex m_Mutex;
		std::map<std::string, CommandDescriptor> m_Commands;
	};
}
