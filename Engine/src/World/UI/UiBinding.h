#pragma once

//
//

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	class WLD_API UiScreen;

	enum class UiBindingScheme : uint8_t
	{
		Const = 0,   // const:<literal>
		Ecs,
		Script,      // script:<path>.<field>
		Service,     // service:<name>
		Unknown,
	};

	WLD_API const char* UiBindingSchemeName(UiBindingScheme scheme);
	WLD_API bool ParseUiBindingScheme(std::string_view name, UiBindingScheme& out);

	//   Const   → [literal]
	//   Service → [name]
	struct UiBindingSource
	{
		UiBindingScheme Scheme = UiBindingScheme::Unknown;
		std::string Text;
		std::vector<std::string> Parts;
	};

	using UiBindingResolverFn = bool (*)(const UiBindingSource& source, void* context,
		std::string& out, std::string* error);

	struct WLD_API UiBinding
	{
		std::string NodeId;
		std::string Target;
		UiBindingSource Source;

		static bool Parse(std::string_view source, UiBindingSource& out, std::string* error = nullptr);

		static bool RegisterResolver(std::string_view scheme, UiBindingResolverFn fn);
		static UiBindingResolverFn FindResolver(std::string_view scheme);
	};

	struct UiBindingDataSource
	{
		uint64_t Version = 0;
		void* Context = nullptr;
		bool Simulation = false;
	};

	struct UiBindingWarning
	{
		std::string NodeId;
		std::string Target;
		std::string Source;
		std::string Message;
	};

	class WLD_API UiBindingTable
	{
	public:
		void Attach(const UiScreen& screen);

		std::size_t Refresh(const UiBindingDataSource& dataSource);

		bool Value(std::string_view nodeId, std::string_view target, std::string& out) const;
		bool HasValue(std::string_view nodeId, std::string_view target) const;

		std::size_t Count() const { return m_Entries.size(); }
		const std::vector<UiBinding>& Entries() const { return m_Entries; }
		const std::vector<UiBindingWarning>& Warnings() const { return m_Warnings; }

		void Reset();

	private:
		std::vector<UiBinding> m_Entries;
		std::vector<std::string> m_Values;
		std::vector<char> m_Resolved;
		std::vector<UiBindingWarning> m_Warnings;
		uint64_t m_Version = 0;
		bool m_HasVersion = false;
		bool m_Simulation = false;
	};
}
