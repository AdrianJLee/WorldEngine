#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace World::Settings
{
	//
	//
	enum class SettingType : uint8_t
	{
		Bool = 0,
		Int = 1,
		Float = 2,
		Enum = 3,
		Text = 4,
		Path = 5,
	};

	enum class SettingScope : uint8_t
	{
		Project = 0,
		Editor = 1,
		Import = 2,
		World = 3,
	};

	enum class SettingApply : uint8_t
	{
		Immediate = 0,
		Restart = 1,
		NextPlay = 2,
	};

	struct SettingOption
	{
		std::string Value;
		std::string Label;
	};

	struct SettingDescriptor
	{
		std::string Id;
		std::string Group;
		SettingType Type = SettingType::Bool;
		SettingScope Scope = SettingScope::Editor;
		SettingApply Apply = SettingApply::Immediate;
		std::string Label;
		std::string Term;
		std::string Tooltip;
		std::string Unit;
		double Min = 0.0;
		double Max = 0.0;
		double Step = 0.0;
		std::vector<SettingOption> Options;   // Type == Enum
		bool Advanced = false;
		bool Searchable = false;

		std::function<std::string()> Read;
		std::function<bool(const std::string&, std::string*)> Write;
		std::function<bool()> IsDefault;
		std::function<bool()> Reset;
		std::function<bool()> IsEnabled;
		std::string DisabledReason;
	};

	class WLD_API SettingsRegistry
	{
	public:
		static SettingsRegistry& Get();

		void Register(SettingDescriptor descriptor);
		void ClearScope(SettingScope scope);
		void Clear();

		const SettingDescriptor* Find(std::string_view id) const;
		size_t Count() const { return m_Items.size(); }

		std::vector<const SettingDescriptor*> OfScope(SettingScope scope, std::string_view group = {}) const;
		std::vector<std::string> Groups(SettingScope scope) const;
		std::vector<const SettingDescriptor*> Search(SettingScope scope, std::string_view query, bool onlyModified) const;
		bool HasModified(SettingScope scope) const;

		bool Set(std::string_view id, const std::string& value, std::string* error);
		bool Reset(std::string_view id, std::string* error);

		std::string ReadText(std::string_view id, const std::string& fallback = std::string()) const;
		bool ReadBool(std::string_view id, bool fallback) const;
		int64_t ReadInt(std::string_view id, int64_t fallback) const;
		double ReadFloat(std::string_view id, double fallback) const;

	private:
		SettingsRegistry() = default;
		std::vector<SettingDescriptor> m_Items;
	};
}
