#include "wldpch.h"
#include "MaterialEditorPanel_DraftIO.h"
#include "WUI/Panels/MaterialEditorPanel.h"
#include "WUI/Language/SlangFormat.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "WUI/Panels/ViewportPanel.h"
#include "Core/EditorPreferences.h"
#include "WUI/Common/TextureRefCatalog.h"

#include "World/Core/KeyCodes.h"
#include "World/Core/Application.h"
#include "World/Renderer/ProjectionConventions.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Asset/WModelIO.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/MaterialSurfaceRuntime.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/Asset/AssetThumbnailCache.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "World/WUI/WuiWidgets.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <shellapi.h>
#endif

namespace World
{
namespace MaterialEditorPanelDetail {}
using namespace MaterialEditorPanelDetail;
	namespace MaterialEditorPanelDetail
	{
		constexpr float kHeaderBaseHeight = 50.0f;
		constexpr float kGroupHeaderHeight = 26.0f;
		constexpr float kRowHeight = 26.0f;
		constexpr float kRowHeightStacked = 46.0f;
		constexpr float kTwoColumnMinWidth = 560.0f;
		constexpr float kLabelColumnMax = 150.0f;
		constexpr float kStackedThreshold = 380.0f;
		constexpr float kPreviewTargetMaxSide = 2048.0f;
		constexpr float kPreviewTargetMinSide = 128.0f;
		constexpr float kPitchLimit = 1.55334f;
		constexpr float kUvCheckerCells = 8.0f;
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kGroupIndent = 10.0f;
		constexpr float kGroupGap = 6.0f;
		constexpr float kPreviewTabHeight = 26.0f;
		constexpr float kPreviewNoteHeight = 16.0f;
		constexpr float kPreviewImageMinSide = 96.0f;
		constexpr float kPreviewInlineMinWidth = 240.0f;
		constexpr float kParamsMinHeight = 120.0f;
		constexpr float kSplitterMinPreviewWidth = 220.0f;
		constexpr float kSplitterMinParamsWidth = 260.0f;
		constexpr float kSplitterDefaultRatio = 0.40f;
		constexpr float kSplitterDefaultMaxWidth = 340.0f;
		constexpr float kGridCellMinWidth = 300.0f;
		constexpr int kGridMaxColumns = 3;
		constexpr float kShaderThreeColumnMinWidth = 900.0f;
		constexpr float kShaderPreviewMinWidth = 200.0f;
		constexpr float kShaderCodeMinWidth = 240.0f;
		constexpr float kShaderParamsMinWidth = 260.0f;
		constexpr float kShaderDefaultCodeRatio = 0.45f;
		constexpr float kShaderRowHeight = 26.0f;
		constexpr float kShaderGroupHeaderHeight = 20.0f;
float ShaderParamRowHeight(ParamType type, float rowHeight);


		constexpr float kTexturePickerMinWidth = 96.0f;
		constexpr float kTextureControlLineHeight = 22.0f;
		constexpr float kTextureLabelLineHeight = 18.0f;
		constexpr float kTextureWarningGap = 2.0f;
		inline float ShaderParamRowWidth(float columnWidth)
		{
			return std::max(0.0f, columnWidth - kGroupIndent - 6.0f);
		}

		inline float ShaderParamLabelWidth(float columnWidth)
		{
			return std::clamp(columnWidth * 0.30f, 84.0f, kLabelColumnMax);
		}

std::string ShaderParamRowTooltip(const MaterialParamDecl& decl, const std::string& meta);

void RegisterShaderParamDocNode(const MaterialParamDecl& decl, const std::string& label, const Wui::WuiRect& rowRect);

float& SessionPreviewColumnWidth();

		constexpr float kHeaderTextHeight = 13.0f;
		constexpr float kHeaderStatusHeight = 11.0f;

		constexpr float kActionMinWidth = 52.0f;
		constexpr float kRefsRowHeight = 22.0f;
		constexpr float kRefsItemHeight = 20.0f;
		constexpr size_t kRefsMaxShown = 8;
		constexpr double kRefsTtlSeconds = 2.0;
bool ActionButton(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label, const std::string& tooltip, bool enabled, bool primary, const Wui::WuiTheme& theme);

std::string LowerExtension(const std::string& path);

std::string MaterialBaseName(const std::string& raw);

int PreviewTabFor(const std::string& key);


		//
		constexpr float kMaterialValueStep = 1000.0f;
float QuantizeMaterialValue(float value);

glm::vec4 QuantizeMaterialValue(const glm::vec4& value);

glm::vec3 QuantizeMaterialValue(const glm::vec3& value);

std::string ShortenPath(const std::string& path);

std::string ToLowerAscii(const std::string& text);

std::string EllipsizeToWidth(const Wui::WuiContext& ctx, const std::string& text, float width, float fontSize);

std::string NewMaterialPathError(const std::string& raw);

std::filesystem::path ContentRootPath();

bool IsMaterialLibraryShaderPath(const std::string& logicalPath);

std::vector<std::filesystem::path> SurfaceIncludeRoots(const std::filesystem::path& contentRoot, const std::string& shaderLogicalPath);


		struct GroupDesc
		{
			const char* Key;
			const char* Label;
			int Index;
		};

		const GroupDesc kGroups[] = {
			{ "base", "Base Appearance", 0 },
			{ "detail", "Surface Detail", 1 },
			{ "emissive", "Emissive", 2 },
			{ "blend", "Transparency & Blend", 3 },
			{ "sampling", "Texture Sampling", 4 },
			{ "advanced", "Advanced", 5 },
		};
		constexpr int kGroupCount = static_cast<int>(sizeof(kGroups) / sizeof(kGroups[0]));
		static_assert(kGroupCount == 6, "m_SectionOpen");
const GroupDesc* FindGroup(const std::string& key);

const std::string& GroupLabel(const GroupDesc& group);


		struct RowSpec
		{
			const char* Group;
			const char* Key;
			const char* LabelKey;
			const char* LabelEn;
			const char* DocKey;
			const char* DocEn;
			bool ReadOnly;
			bool HasReset;
		};

		const RowSpec kRowSpecs[] = {
			{ "preview", "preview.mesh", "material.prop.preview.mesh", "Mesh",
				"material.prop.preview.mesh.doc",
				"Preview mesh: sphere / cube / plane. Preview only, never saved into the .wmat. Default: Sphere.",
				0, 1 },
			{ "preview", "preview.bg", "material.prop.preview.bg", "Background",
				"material.prop.preview.bg.doc",
				"Preview background: solid colour or gradient. Preview only. Default: Solid.",
				0, 1 },
			{ "preview", "preview.light", "material.prop.preview.light", "Lighting",
				"material.prop.preview.light.doc",
				"Lighting preset: three-point / single directional / none (unlit shows emissive only). "
				"Preview only. Default: Three-Point.",
				0, 1 },
			{ "preview", "preview.light.intensity", "material.prop.preview.light.intensity",
				"Light Intensity", "material.prop.preview.light.intensity.doc",
				"Key light intensity multiplier, 0-4. Preview only. Default: 1.",
				0, 1 },
			{ "preview", "preview.light.azimuth", "material.prop.preview.light.azimuth",
				"Light Azimuth", "material.prop.preview.light.azimuth.doc",
				"Key light azimuth in degrees, -180 to 180. Preview only. Default: 35.",
				0, 1 },
			{ "preview", "preview.light.elevation", "material.prop.preview.light.elevation",
				"Light Elevation", "material.prop.preview.light.elevation.doc",
				"Key light elevation in degrees, -85 to 85. Preview only. Default: 45.",
				0, 1 },
			{ "preview", "preview.wireframe", "material.prop.preview.wireframe", "Wireframe",
				"material.prop.preview.wireframe.doc",
				"Draw a wireframe overlay (every triangle edge) on the preview mesh. Default: off.",
				0, 1 },
			{ "preview", "preview.normals", "material.prop.preview.normals", "Normals",
				"material.prop.preview.normals.doc",
				"Draw per-vertex normal ticks on the preview mesh to spot flipped normals. Default: off.",
				0, 1 },
			{ "preview", "preview.uvchecker", "material.prop.preview.uvchecker", "UV Checker",
				"material.prop.preview.uvchecker.doc",
				"Show an 8x8 checker in UV space instead of the material, to spot stretched or flipped UVs. "
				"Default: off.",
				0, 1 },
			{ "base", "base", "material.prop.base", "Base Color", "material.prop.base.doc",
				"Base colour in sRGB; albedo when no albedo texture is set. Default: white.", 0, 1 },
			// Clean grouping ensures primary texture slots are visible without scrolling
			{ "base", "albedo", "material.prop.albedo", "Albedo Texture", "material.prop.albedo.doc",
				"Base colour texture; decoded from sRGB to linear by the hardware. Pick a texture asset "
				"(.wtex, listed by asset name) or an image source (.png/.jpg/.jpeg/.tga/.bmp); an asset "
				"row shows its source image next to it. Empty = base colour only. Default: none.",
				0, 1 },
			{ "base", "metallic", "material.prop.metallic", "Metallic", "material.prop.metallic.doc",
				"0 = dielectric, 1 = metal; shifts the diffuse/specular balance. Default: 0.", 0, 1 },
			{ "base", "roughness", "material.prop.roughness", "Roughness", "material.prop.roughness.doc",
				"0 = mirror-like highlight, 1 = fully diffuse. Default: 0.5.", 0, 1 },
			{ "base", "mr_tex", "material.prop.mr_tex", "Metallic-Roughness Map", "material.prop.mr_tex.doc",
				"Linear glTF 2.0 ORM/MR texture (G = Roughness, B = Metallic). Multiplies scalar Metallic/Roughness. Default: none.", 0, 1 },
			{ "base", "occ_tex", "material.prop.occ_tex", "Occlusion (AO) Map", "material.prop.occ_tex.doc",
				"Linear ambient occlusion texture (R channel). Attenuates indirect IBL/GI without dimming direct lights. Default: none.", 0, 1 },
			{ "base", "occ_strength", "material.prop.occ_strength", "Occlusion Strength", "material.prop.occ_strength.doc",
				"Strength of the Occlusion (AO) texture [0..1]. Default: 1.0.", 0, 1 },
			{ "detail", "shading_model", "material.prop.shading_model", "Shading Model", "material.prop.shading_model.doc",
				"Shading model: DefaultLit, SubsurfaceSkin, Eye, Hair, or Unlit (bypasses scene lighting, GI, and screen-space AO/SSR). Default: DefaultLit.", 0, 1 },
			{ "detail", "normal", "material.prop.normal", "Normal Texture", "material.prop.normal.doc",
				"Tangent-space normal map (linear colour space). Pick a texture asset (.wtex) or an "
				"image source; empty = flat surface. Default: none.",
				0, 1 },
			{ "detail", "height_tex", "material.prop.height_tex", "Height Map (POM)", "material.prop.height_tex.doc",
				"Linear grayscale height map (R channel) for Steep Parallax Occlusion Mapping. Default: none.", 0, 1 },
			{ "detail", "height_scale", "material.prop.height_scale", "Parallax Depth", "material.prop.height_scale.doc",
				"Parallax Occlusion Mapping depth scale [0..0.25]. Set > 0 with a Height Map to enable POM. Default: 0.", 0, 1 },
			{ "detail", "subsurface", "material.prop.subsurface", "Subsurface / SSS", "material.prop.subsurface.doc",
				"Burley subsurface scattering and backlit transmission weight [0..1] for skin, wax, foliage. Default: 0.", 0, 1 },
			{ "detail", "subsurface_color", "material.prop.subsurface_color", "Subsurface Tint", "material.prop.subsurface_color.doc",
				"Subsurface scattering transmission tint (sRGB). Default: warm skin (1.0, 0.86, 0.72).", 0, 1 },
			{ "detail", "anisotropy", "material.prop.anisotropy", "Anisotropy", "material.prop.anisotropy.doc",
				"Anisotropic GGX highlight stretch [-0.95..0.95] along MikkTSpace tangent/bitangent for brushed metal & hair. Default: 0.", 0, 1 },
			{ "detail", "sheen", "material.prop.sheen", "Cloth Sheen", "material.prop.sheen.doc",
				"Charlie microfiber grazing sheen [0..1] for velvet, cloth, and fabric. Default: 0.", 0, 1 },
			{ "detail", "clearcoat", "material.prop.clearcoat", "Clear Coat", "material.prop.clearcoat.doc",
				"Physical dielectric clearcoat layer weight [0..1] for car paint, lacquer, wet surfaces. Default: 0.", 0, 1 },
			{ "detail", "clearcoat_roughness", "material.prop.clearcoat_roughness", "Clear Coat Roughness", "material.prop.clearcoat_roughness.doc",
				"Roughness of the dielectric clearcoat layer [0.04..1.0]. Default: 0.08.", 0, 1 },
			{ "detail", "normal.space", "material.prop.normal.space", "Normal Colour Space",
				"material.prop.normal.space.doc",
				"Normal maps are read as linear data (UNORM, no sRGB decode). Fixed by the engine.",
				1, 0 },
			{ "emissive", "emissive", "material.prop.emissive", "Emissive", "material.prop.emissive.doc",
				"Self-illumination added after lighting, sRGB, range 0-8. Visible with lights off. "
				"Default: 0,0,0.",
				0, 1 },
			{ "emissive", "emissive_tex", "material.prop.emissive_tex", "Emissive Map", "material.prop.emissive_tex.doc",
				"sRGB emissive colour map multiplied by Emissive factor. Default: none.", 0, 1 },
			{ "blend", "blend", "material.prop.blend", "Blend Mode", "material.prop.blend.doc",
				"Opaque writes depth; Masked discards below Alpha Cutoff; Transparent alpha-blends; Additive blends SrcAlpha + One without depth write. Default: Opaque.",
				0, 1 },
			{ "blend", "alpha_cutoff", "material.prop.alpha_cutoff", "Alpha Cutoff", "material.prop.alpha_cutoff.doc",
				"Alpha discard threshold [0..1] when Blend Mode is Masked (hair cards, foliage, grates). Default: 0.5.", 0, 1 },
			{ "blend", "doublesided", "material.prop.doublesided", "Double Sided",
				"material.prop.doublesided.doc",
				"Draw back faces as well (no back-face culling); useful for planes. Default: off.",
				0, 1 },
			{ "sampling", "albedo.space", "material.prop.albedo.space", "Albedo Colour Space",
				"material.prop.albedo.space.doc",
				"Albedo textures are created as sRGB; sampling decodes them to linear. Fixed by the engine.",
				1, 0 },
			{ "sampling", "sampler", "material.prop.sampler", "Sampler", "material.prop.sampler.doc",
				"Material textures use linear filtering with repeat wrap; anisotropy comes from "
				"Project Settings. Fixed by the engine.",
				1, 0 },
			{ "advanced", "name", "material.prop.name", "Display Name", "material.prop.name.doc",
				"Display name written into the .wmat. Free text (no default); asset identity is the file path.",
				0, 0 },
			{ "advanced", "format", "material.prop.format", "Format Version", "material.prop.format.doc",
				"Material format version written by the engine on save.", 1, 0 },
			{ "advanced", "revision", "material.prop.revision", "Revision", "material.prop.revision.doc",
				"In-memory revision counter; every edit bumps it so the renderer rebuilds GPU state.",
				1, 0 },
			{ "advanced", "disk", "material.prop.disk", "Disk State", "material.prop.disk.doc",
				"clean = the file on disk matches memory; modified = unsaved edits are kept in memory.",
				1, 0 },
			{ "advanced", "reset_all", "material.prop.reset_all", "Revert All to Parent",
				"material.prop.reset_all.doc",
				"Drop every field this file overrides so each one inherits again from its parent "
				"(no parent = the engine default). The .wmat is not written until you press Save.",
				0, 0 },
		};
		constexpr int kRowSpecCount = static_cast<int>(sizeof(kRowSpecs) / sizeof(kRowSpecs[0]));
std::string ResetIdFor(const std::string& key);

struct CachedRowSpecText
{
	std::string Label;
	std::string Doc;
	std::string SearchBase;
};
const CachedRowSpecText& RowSpecText(int index);


		enum class RowControl : uint8_t
		{
			Button = 0,
			Color = 1,
			Vec3 = 2,
			DragBar = 3,
			Combo = 4,
			Segmented = 5,
			Checkbox = 6,
			Asset = 7,
			Text = 8,
			ReadOnly = 9,
		};
RowControl RowControlFor(const std::string& key);

bool FieldDiffersFromDefault(const std::string& key, const MaterialDesc& desc, const MaterialDesc& defaults);


		struct MeshBuilder
		{
			std::vector<uint8_t> Vertices;
			std::vector<uint32_t> Indices;

			uint32_t Add(const glm::vec3& position, const glm::vec3& normal, const glm::vec2& uv)
			{
				const float data[8] = { position.x, position.y, position.z,
					normal.x, normal.y, normal.z, uv.x, uv.y };
				const uint32_t index = static_cast<uint32_t>(Vertices.size() / sizeof(data));
				const uint8_t* bytes = reinterpret_cast<const uint8_t*>(data);
				Vertices.insert(Vertices.end(), bytes, bytes + sizeof(data));
				return index;
			}
			void Triangle(uint32_t a, uint32_t b, uint32_t c)
			{
				Indices.push_back(a);
				Indices.push_back(b);
				Indices.push_back(c);
			}
			void Quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
			{
				Triangle(a, b, c);
				Triangle(a, c, d);
			}
			Ref<Mesh> Build(const std::string& name)
			{
				MeshDesc desc;
				desc.DebugName = name;
				desc.VertexData = Vertices;
				desc.Indices = Indices;
				desc.Layout = Mesh::MakeStandardLayout();
				desc.VertexLayoutId = Mesh::kVertexLayoutStandard;
				return Mesh::Create(desc);
			}
		};

		struct SourceVertex
		{
			glm::vec3 Position { 0.0f };
			glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
			glm::vec2 Uv { 0.0f };
		};
std::vector<SourceVertex> ReadStandardVertices(const Mesh& mesh);

glm::vec3 SafeNormalize(const glm::vec3& value, const glm::vec3& fallback = { 0.0f, 1.0f, 0.0f });

void OrthonormalBasis(const glm::vec3& direction, glm::vec3* u, glm::vec3* v);

Ref<Mesh> BuildWireMesh(const Mesh& source, float thickness, float offset);

Ref<Mesh> BuildNormalMesh(const Mesh& source, float length, float radius, float offset);

void BuildCheckerMeshes(const Mesh& source, Ref<Mesh>* light, Ref<Mesh>* dark);

LightUniforms BuildPreviewLightUniforms(int preset, float intensity, float azimuthDeg, float elevationDeg);

void AnnotateNode(Wui::WuiContext& ctx, Wui::WuiId id, const std::string& label, const std::string& tooltip);

void RegisterReadOnlyNode(Wui::WuiId id, const std::string& label, const std::string& value, const Wui::WuiRect& rect, const std::string& tooltip, const char* kind = "text");

	}

	//
	namespace MaterialEditorPanelDetail
	{
double ShaderWallClockSeconds();

std::string FormatShaderMilliseconds(double value);

bool ShaderBackendIsVulkan();

	}

	namespace MaterialEditorPanelDetail
	{
std::string FormatShaderSwatchHex(const glm::vec4& rgba);

	}
}
