#include "wldpch.h"
#include "WUI/Panels/ContentBrowserPanel.h"
#include "WUI/UiAssetOperations.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Common/EditorAssetTypes.h"
#include "WUI/Shell/EditorShell.h"
#include "Core/EditorResources.h"

#include "World/Core/KeyCodes.h"
#include "World/Core/Application.h"
#include "World/Utils/PlatformUtils.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/Asset/AssetThumbnailCache.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/ModelExporter.h"
#include "World/Renderer/Texture/TextureExporter.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "World/RHI/Rhi.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Scene/Components.h"
#include "World/Scene/SceneSerializer.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <shellapi.h>
#include <string_view>

#pragma comment(lib, "shell32.lib")

namespace World
{
namespace ContentBrowserPanelDetail {}
using namespace ContentBrowserPanelDetail;
	namespace ContentBrowserPanelDetail
	{
bool IsPluginManifestPath(const std::filesystem::path& path);

void RegisterDisabledMenuItem(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label, const std::string& reason);

std::string FormatBytes(size_t bytes);

std::string TextureArtifactBadgeText(Editor::TextureArtifactState state);

const char* TextureArtifactBadgeCode(Editor::TextureArtifactState state);

bool IsWithinOrEqual(const std::filesystem::path& candidate, const std::filesystem::path& root);

bool IsHiddenContentArtifact(const std::filesystem::path& path);

std::filesystem::path MakeUniqueFileName(const std::filesystem::path& dir, const std::string& fileName);

bool IsTextureSourcePath(const std::filesystem::path& path);

void AppendInjectedDroppedFiles(std::vector<std::string>& dropped);

std::string RenameNameWithExtension(const std::filesystem::path& target, const std::string& stemEdit);

bool EqualsNoCaseAscii(const std::string& left, const std::string& right);

std::string RenameErrorFor(const std::filesystem::path& target, const std::string& newName);


		struct AssetTypeOption { uint32_t Bit; const char* Id; const char* Key; const char* Fallback; };
		inline constexpr AssetTypeOption kTypeOptions[] = {
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Level),        "level",     "panel.content_browser.filter.type.level",         "Level" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Model),        "model",     "panel.content_browser.filter.type.model",         "Model" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Material),     "material",  "panel.content_browser.filter.type.material",      "Material" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Texture),      "texture",   "panel.content_browser.filter.type.texture",       "Texture" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Shader),       "shader",    "panel.content_browser.filter.type.shader",        "Shader" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Prefab),       "prefab",    "panel.content_browser.filter.type.prefab",        "Prefab" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Animation),    "anim",      "panel.content_browser.filter.type.animation",     "Animation" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::VFX),          "vfx",       "panel.content_browser.filter.type.vfx",           "VFX" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Audio),        "audio",     "panel.content_browser.filter.type.audio",         "Audio" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::UI),           "ui",        "panel.content_browser.filter.type.ui",            "UI" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Script),       "script",    "panel.content_browser.filter.type.script",        "Script" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Sprite2D),     "2d",        "panel.content_browser.filter.type.sprite2d",      "2D Asset" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::AIAndPCG),     "aipc",      "panel.content_browser.filter.type.ai_pcg",        "AI & PCG" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::PhysicsCurve), "physcurve", "panel.content_browser.filter.type.physics_curve", "Physics & Curve" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Cpp),          "cpp",       "panel.content_browser.filter.type.cpp",           "C++ Source" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Environment),  "environment", "panel.content_browser.filter.type.environment", "Environment" },
			{ static_cast<uint32_t>(BrowserAssetFilterBit::Data),         "data",       "panel.content_browser.filter.type.data",        "Data" },
		};

		struct BrowserCommand
		{
			Wui::WuiId Id;
			std::string Label, Icon, Shortcut;
			bool Enabled, Danger;
			std::function<void()> Action;
			std::string Reason;
		};
		void RenderBrowserMenu(Wui::WuiContext& ctx, Wui::WuiId popup, glm::vec2 origin,
			const std::vector<BrowserCommand>& items, const Wui::WuiTheme& theme, const char* source);

		constexpr float kSliceMinSize = 96.0f;
		constexpr float kSliceIconSize = 48.0f;
		constexpr float kFavoriteMarkSize = 12.0f;
		constexpr float kSliceHoverIconScale = 1.04f;
		constexpr float kSelectedHoverLighten = 0.25f;
		constexpr float kListRowHeight = 22.0f;
		constexpr float kListIconSize = 16.0f;
		constexpr float kTableHeaderHeight = 22.0f;
		constexpr float kListTypeColumnWidth = 96.0f;
		constexpr float kListSizeColumnWidth = 96.0f;
		constexpr float kListColumnShare = 0.24f;

		constexpr Wui::WuiColor kShaderIconTint { 0.62f, 0.80f, 1.00f, 1.00f };
		constexpr Wui::WuiColor kShaderBadgeFill { 0.20f, 0.42f, 0.78f, 1.00f };
		constexpr Wui::WuiColor kShaderBadgeText { 0.93f, 0.96f, 1.00f, 1.00f };
		constexpr Wui::WuiColor kUiIconTint { 0.78f, 0.70f, 1.00f, 1.00f };
		constexpr Wui::WuiColor kUiBadgeFill { 0.44f, 0.28f, 0.78f, 1.00f };
		constexpr Wui::WuiColor kUiBadgeText { 0.95f, 0.93f, 1.00f, 1.00f };
Wui::WuiColor MixColor(const Wui::WuiColor& from, const Wui::WuiColor& to, float amount);

std::string LowerAscii(std::string text);

std::string EllipsizeToWidth(const Wui::WuiContext& ctx, std::string_view text, float maxWidth, float fontSize);

std::filesystem::path MakeUniqueAssetPath(const std::filesystem::path& dir, const std::string& base, const std::string& extension);

std::string SanitizeAssetName(const std::string& raw);

std::string AssetBaseName(const std::string& raw);

std::string ShaderBaseName(const std::string& raw);


		struct NewShaderTemplate
		{
			const char* LabelKey;
			const char* LabelEn;
			const char* DocKey;
			const char* DocEn;
		};
		const NewShaderTemplate kNewShaderTemplates[] = {
			{ "panel.content_browser.new_shader.tpl.surface", "Standard surface",
				"panel.content_browser.new_shader.tpl.surface.doc",
				"Minimal compilable Surface Evaluate(MaterialInputs input) using MakeDefaultSurface(), "
				"including the Slang contract rules comment header." },
			{ "panel.content_browser.new_shader.tpl.params", "Surface + PBR maps",
				"panel.content_browser.new_shader.tpl.params.doc",
				"Full PBR surface starter with //! param albedo, normal map toggle/strength, metallic, "
				"roughness, emissive, UV scale, and working UV0/UV1 switching." },
			{ "panel.content_browser.new_shader.tpl.masked", "Masked cutout / foliage",
				"panel.content_browser.new_shader.tpl.masked.doc",
				"Alpha cutout & foliage starter driving BaseColor, Opacity (for Masked AlphaCutoff), "
				"VertexColor tinting, and backlit Subsurface scattering." },
			{ "panel.content_browser.new_shader.tpl.unlit", "Unlit / rim glow",
				"panel.content_browser.new_shader.tpl.unlit.doc",
				"View-angle Fresnel rim glow driving BaseColor, Emissive, and Opacity for holograms, "
				"shields, and Unlit / Additive materials." },
			{ "panel.content_browser.new_shader.tpl.library", "Material function (library)",
				"panel.content_browser.new_shader.tpl.library.doc",
				"Reusable pure functions for materials to `#include`: no Evaluate entry, no material "
				"parameters, not compiled on its own. Lives under assets/shaders/lib/ and is included "
				"as `#include \"lib/<file>.slang\"`; editing it re-bakes every material that includes it." },
		};
		constexpr int kNewShaderTemplateCount =
			static_cast<int>(sizeof(kNewShaderTemplates) / sizeof(kNewShaderTemplates[0]));
		constexpr int kNewShaderLibraryTemplate = kNewShaderTemplateCount - 1;
std::pair<std::string, std::string> WrapTwoLines(const Wui::WuiContext& ctx, const std::string& text, float width, float fontSize);

bool ModalActionButton(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label, const std::string& tooltip, bool enabled, bool primary, const Wui::WuiTheme& theme);

	}
}
