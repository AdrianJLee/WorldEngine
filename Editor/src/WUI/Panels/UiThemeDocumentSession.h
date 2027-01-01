#pragma once

#include "WUI/UiDocumentSession.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiWidgets.h"
#include <yaml-cpp/yaml.h>
#include <deque>
#include <optional>

namespace World
{
	// One editor tab owns one theme draft. Page previews never borrow mutable
	// layout state. Only ApplyToPage publishes to a shared layout session.
	class UiThemeDocumentSession final
	{
	public:
		using Change = std::pair<std::string, std::optional<std::string>>;
		bool Open(const std::string& logical, bool packageSource, std::string& error, bool discard = false);
		bool Reload(std::string& error);
		bool Relocate(const std::string& logical, std::string& error);
		bool Save(std::string& error);
		bool Copy(const std::string& target, std::string& error) const;
		bool CheckSource(std::string& error) const;
		void Discard();

		bool Loaded() const { return !m_Disk.empty(); }
		bool ReadOnly() const { return m_ReadOnly; }
		bool Dirty() const { return m_Text != m_Disk; }
		const std::string& Logical() const { return m_Logical; }
		const std::string& Source() const { return m_Text; }
		const YAML::Node& Root() const { return m_Data; }
		const Wui::WuiTheme& Palette() const { return m_Resolved; }
		// A missing preset value means this field originally inherited its value.
		std::optional<std::string> PresetValue(const std::string& scope, const std::string& key) const;
		bool DiffersFromPreset(const std::string& scope, const Wui::WuiComponentProperty& property) const;
		bool EditField(const std::string& scope, const Wui::WuiComponentProperty& property,
			const std::string& value, Wui::WuiId gesture, std::string& error);
		bool RestorePreset(const std::string& scope, const Wui::WuiComponentProperty& property, std::string& error);
		uint64_t Revision() const { return m_Revision; }
		// Empty scope is the theme itself. Other scopes are Palette or a control type.
		bool Edit(const std::string& scope, const std::vector<Change>& changes,
			Wui::WuiId gesture, std::string& error);
		void EndGesture() { m_Gesture = 0; }
		void CancelGesture(Wui::WuiId gesture);
		bool CanNavigate(bool redo) const { return !(redo ? m_Redo : m_Undo).empty(); }
		bool Navigate(bool redo, std::string& error);

		static UiDocumentSession::Ptr OpenPage(const std::string& logical, std::string& error);
		static bool CheckPage(const std::string& logical, const UiDocumentSession::Ptr& page,
			uint64_t previewRevision, std::string& error);
		static bool ApplyToPage(const std::string& logical, const UiDocumentSession::Ptr& page,
			uint64_t previewRevision, const std::string& theme, std::string& error);
	private:
		void Adopt(const std::string& source);
		std::string m_Logical, m_Disk, m_Text;
		std::filesystem::path m_File, m_Project;
		YAML::Node m_Data, m_Preset, m_Saved;
		Wui::WuiTheme m_Resolved;
		bool m_ReadOnly = true, m_PackageSource = false;
		std::deque<std::string> m_Undo, m_Redo;
		uint64_t m_Revision = 0;
		Wui::WuiId m_Gesture = 0;
	};
}
