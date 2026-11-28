#include "wldpch.h"
#include "WUI/Panels/ContentBrowserPanel.h"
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


		constexpr float kSliceMinSize = 96.0f;
		constexpr float kSliceIconSize = 48.0f;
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


		struct NewMaterialTemplate
		{
			const char* LabelKey;
			const char* LabelEn;
			const char* DocKey;
			const char* DocEn;
		};
		const NewMaterialTemplate kNewMaterialTemplates[] = {
			{ "panel.content_browser.new_material.tpl.standard", "Standard",
				"panel.content_browser.new_material.tpl.standard.doc",
				"Engine defaults: opaque, single sided, no emissive." },
			{ "panel.content_browser.new_material.tpl.unlit", "Unlit-ish",
				"panel.content_browser.new_material.tpl.unlit.doc",
				"Approximation: emissive = base colour and metallic/roughness = 0. A real unlit shading "
				"model is M3 work." },
			{ "panel.content_browser.new_material.tpl.transparent", "Transparent",
				"panel.content_browser.new_material.tpl.transparent.doc",
				"BlendMode = Transparent (alpha blend, no depth write) and double sided off." },
			{ "panel.content_browser.new_material.tpl.additive", "Additive",
				"panel.content_browser.new_material.tpl.additive.doc",
				"Approximation: the .wmat blend enum only has Opaque/Transparent, so this writes "
				"Transparent + emissive = base x 2. A real additive blend value is M3 work." },
		};
		constexpr int kNewMaterialTemplateCount =
			static_cast<int>(sizeof(kNewMaterialTemplates) / sizeof(kNewMaterialTemplates[0]));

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
				"Compilable starting code: Surface Evaluate(MaterialInputs input) with every field "
				"already defaulted by the engine, plus a comment header with the three hard rules "
				"(strict types, combined sampler, explicit [[vk::binding]])." },
			{ "panel.content_browser.new_shader.tpl.params", "Surface + annotated parameters",
				"panel.content_browser.new_shader.tpl.params.doc",
				"Same starting code plus a block of `//! param` declarations that show every type "
				"(float / colour / texture / bool / int) and how ranges, groups and labels are written "
				"(the hard-rules comment header is on both templates)." },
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
