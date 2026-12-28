#include "wldpch.h"
#include "WUI/Shell/EditorShell.h"

#include <cstdio>
#include <fstream>
#include <shellapi.h>
#include "Core/EditorPreferences.h"
#include "App/EditorLayer.h"
#include "Project/ProjectLauncher.h"
#include "Project/ProjectScaffolder.h"
#include "Project/GameProjectSource.h"

#include "World/Core/Application.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/KeyCodes.h"
#include "World/Renderer/Renderer.h"
#include "World/Plugins/PluginManager.h"
#include "World/Utils/Paths.h"
#include "World/Utils/PlatformUtils.h"
#include "World/WUI/WuiLayoutStore.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "WUI/Panels/MaterialEditorPanel.h"
#include "WUI/Panels/ClothAssetEditorPanel.h"
#include "WUI/Panels/ModelPreviewPanel.h"
#include "WUI/Panels/PrefabPanel.h"
#include "WUI/Panels/SettingsPanel.h"
#include "WUI/Panels/PreferencesPanel.h"
#include "WUI/Panels/TerrainPanel.h"
#include "WUI/Panels/FoliagePanel.h"
#include "WUI/Panels/NavMeshPanel.h"
#include "WUI/Panels/PhysicsPainterPanel.h"
#include "WUI/Panels/SequencerPanel.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <map>
#include <tuple>

#include <chrono>

namespace World
{
namespace EditorShellDetail {}
using namespace EditorShellDetail;
	namespace EditorShellDetail
	{
		constexpr float kPrefabBarHeight = 26.0f;
double ShellNowSeconds();

std::string TrimProjectNameText(const std::string& text);

std::string PluginIdOwnerPrefix();

std::string PluginIdSuffixFromName(const std::string& name);

std::string DefaultPluginIdForName(const std::string& name);

std::string PluginRequiresSurface(const std::string& requires);

void RegisterShellAccessNode(Wui::WuiId id, const char* kind, const std::string& label, const std::string& value, const Wui::WuiRect& rect, bool interactive, bool enabled, const std::string& tooltip);

std::string AsciiLowerCopy(const std::string& text);

bool ContainsCaseInsensitive(const std::string& haystack, const std::string& loweredNeedle);


		enum class LauncherDeleteVariant { Delete, Missing, Reject };
LauncherDeleteVariant ClassifyLauncherDeleteTarget(const std::string& path);

Wui::WuiTheme DangerButtonTheme(const Wui::WuiTheme& base);

const char* ZoneName(Wui::DropZone zone);

bool IsCppSourcePath(const std::string& path);

void RegisterAttachNode(const std::string& panel, const Wui::WuiRect& rect, const char* state, std::string label, bool interactive);


		struct PanelSpec
		{
			const char* Id;
			EditorShell::PanelForm Form;
			Wui::WuiRect DefaultFloatRect;
		};

		const PanelSpec kPanelSpecs[] =
		{
			{ "hierarchy",       EditorShell::PanelForm::Docked, {} },
			{ "properties",      EditorShell::PanelForm::Docked, {} },
			{ "content_browser", EditorShell::PanelForm::Docked, {} },
			{ "view",            EditorShell::PanelForm::Docked, {} },


			{ "profiler",        EditorShell::PanelForm::Docked, {} },
			{ "network",         EditorShell::PanelForm::Independent, { 0.0f, 0.0f, 672.0f, 480.0f } },
			{ "systems",         EditorShell::PanelForm::Docked, {} },
			{ "texture_settings", EditorShell::PanelForm::Independent, { 260.0f, 180.0f, 720.0f, 520.0f } },
			{ "settings",        EditorShell::PanelForm::Independent, { 180.0f, 110.0f, 820.0f, 580.0f } },
			{ "prefs",           EditorShell::PanelForm::Independent, { 0.0f, 0.0f, 900.0f, 560.0f } },
			{ "memory",          EditorShell::PanelForm::Docked, {} },
			{ "operations",      EditorShell::PanelForm::Docked, {} },
			{ "save",            EditorShell::PanelForm::Docked, {} },
			{ "levels",          EditorShell::PanelForm::Docked, {} },
			{ "data_layers",     EditorShell::PanelForm::Docked, {} },
			{ "input",           EditorShell::PanelForm::Independent, { 660.0f, 120.0f, 440.0f, 340.0f } },
			{ "scripts",         EditorShell::PanelForm::Independent, { 120.0f, 160.0f, 760.0f, 470.0f } },
			{ "plugins",         EditorShell::PanelForm::Independent, { 200.0f, 120.0f, 760.0f, 500.0f } },
			{ "ui_designer",     EditorShell::PanelForm::Independent, { 140.0f, 120.0f, 1000.0f, 640.0f } },
			{ "physics_material_editor", EditorShell::PanelForm::Independent, { 220.0f, 150.0f, 740.0f, 540.0f } },
			{ "sequencer_panel", EditorShell::PanelForm::Docked, {} },
			{ "sound_event_editor",     EditorShell::PanelForm::Independent, { 180.0f, 140.0f, 840.0f, 600.0f } },
			{ "curve_editor",    EditorShell::PanelForm::Independent, { 180.0f, 180.0f, 760.0f, 480.0f } },
			{ "animgraph",       EditorShell::PanelForm::Independent, { 80.0f, 40.0f, 1120.0f, 680.0f } },
			{ "behaviortree",    EditorShell::PanelForm::Independent, { 80.0f, 40.0f, 1120.0f, 680.0f } },
			{ "particle_editor", EditorShell::PanelForm::Independent, { 160.0f, 140.0f, 840.0f, 580.0f } },
			{ "terrain_editor",  EditorShell::PanelForm::Docked, {} },
			{ "foliage_editor",  EditorShell::PanelForm::Docked, {} },
			{ "pcg_editor",      EditorShell::PanelForm::Docked, {} },
			{ "navmesh",         EditorShell::PanelForm::Docked, {} },
			{ "physicspainter",  EditorShell::PanelForm::Docked, {} },
		};

		constexpr const char* kMaterialPanelPrefix = "material:";
		constexpr const char* kUiThemePanelPrefix = "ui_theme:";
		constexpr const char* kAssetInfoPanelPrefix = "asset_info:";
		constexpr const char* kClothPanelPrefix = "cloth:";
		constexpr const char* kModelPanelPrefix = "model:";
		constexpr const char* kScriptPanelPrefix = "script:";
		constexpr const char* kPrefabPanelPrefix = "prefab:";
		constexpr const char* kPluginPanelPrefix = "plugin.panel.";
		constexpr const char* kAtlasPanelPrefix = "atlas:";
		constexpr const char* kAnimPanelPrefix = "anim:";
		constexpr const char* kTilemapPanelPrefix = "tilemap:";
		constexpr const char* kRuleTilePanelPrefix = "ruletile:";

		struct DynamicPanelSpec
		{
			const char* Prefix;
			float Width, Height;
			void (EditorShell::*Ensure)(const std::string&);
		};

		inline const DynamicPanelSpec* DynamicPanel(const std::string& id)
		{
			static const DynamicPanelSpec specs[] = {
				{ kMaterialPanelPrefix, 760, 470, &EditorShell::EnsureMaterialPanelFromId },
				{ kUiThemePanelPrefix, 1120, 720, &EditorShell::EnsureUiThemePanelFromId },
				{ kAssetInfoPanelPrefix, 760, 560, &EditorShell::EnsureAssetInfoPanelFromId },
				{ kClothPanelPrefix, 1120, 720, &EditorShell::EnsureClothPanelFromId },
				{ kModelPanelPrefix, 620, 660, &EditorShell::EnsureModelPanelFromId },
				{ kScriptPanelPrefix, 900, 620, &EditorShell::EnsureScriptPanelFromId },
				{ kPrefabPanelPrefix, 620, 560, &EditorShell::EnsurePrefabPanelFromId },
				{ kPluginPanelPrefix, 540, 520, &EditorShell::EnsurePluginPanelFromId },
				{ kAtlasPanelPrefix, 820, 540, &EditorShell::EnsureAtlasPanelFromId },
				{ kAnimPanelPrefix, 820, 540, &EditorShell::EnsureAnimationPanelFromId },
				{ kTilemapPanelPrefix, 880, 580, &EditorShell::EnsureTilemapPanelFromId },
				{ kRuleTilePanelPrefix, 960, 620, &EditorShell::EnsureRuleTilePanelFromId },
			};
			for (const auto& spec : specs)
				if (id.rfind(spec.Prefix, 0) == 0) return &spec;
			return nullptr;
		}
	}

	//
	namespace EditorShellDetail
	{
std::string CppScriptBaseName(const std::string& text);

bool IsValidCppIdentifier(const std::string& name);


		constexpr int kCppScriptKindComponent = 0;
		constexpr int kCppScriptKindSystem = 1;
		constexpr int kCppScriptKindEmpty = 2;
		const char* const kCppScriptKindComponentTerm = "Component";
		const char* const kCppScriptKindSystemTerm = "System";
		const char* const kCppScriptKindEmptyTerm = "Empty";
const char* CppScriptKindTerm(int kind);

const char* CppScriptKindLabelKey(int kind);

std::string CppScriptRelativePath(int kind, const std::string& name);

std::string CppScriptRelativeDir(int kind);

std::string LuaSystemBaseName(const std::string& text);

bool IsValidLuaScriptFileName(const std::string& name);

std::string NewLuaSystemTemplateSource();


		constexpr int kLuaScriptKindSystem = 0;
		constexpr int kLuaScriptKindLibrary = 1;
		constexpr int kLuaScriptKindEmpty = 2;
		const char* const kLuaScriptKindSystemTerm = "System";
		const char* const kLuaScriptKindLibraryTerm = "Library";
		const char* const kLuaScriptKindEmptyTerm = "Empty";
const char* LuaScriptKindTerm(int kind);

const char* LuaScriptKindLabelKey(int kind);

std::string LuaScriptRelativePath(int kind, const std::string& name);

std::string LuaScriptRelativeDir(int kind);

std::string NewLuaLibraryTemplateSource();

std::string NewLuaEmptyTemplateSource();

std::string NewCppScriptTemplateSource(const std::string& name);

std::string LowerFileExtension(const std::filesystem::path& path);

std::string DeclaredTypeInLine(const std::string& line);

std::vector<std::string> CollectProjectDeclaredTypes(const std::filesystem::path& sourceRoot);

bool TextRegistersSystem(const std::string& text, const std::string& name);

std::string NewCppEmptyTemplateSource(const std::string& name);

	}

	//
	namespace Editor
	{
	}
}


