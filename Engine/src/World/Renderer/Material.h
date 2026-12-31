#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/Export.h"
#include "World/Core/Core.h"
#include "World/Renderer/MaterialParams.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>

namespace World
{
	enum class MaterialBlendMode : uint8_t
	{
		Opaque = 0,
		Transparent = 1,
		Masked = 2,
		Additive = 3,
	};

	enum class MaterialShadingModel : uint8_t
	{
		DefaultLit = 0,
		SubsurfaceSkin = 1,
		Eye = 2,
		Hair = 3,
		Unlit = 4,
	};

	inline constexpr bool IsTranslucentBlendMode(MaterialBlendMode mode)
	{
		return mode == MaterialBlendMode::Transparent || mode == MaterialBlendMode::Additive;
	}

	//
	struct WLD_API MaterialDesc
	{
		std::string Name = "Material";
		glm::vec4 BaseColor { 1.0f };
		float Metallic = 0.0f;
		float Roughness = 0.5f;
		glm::vec3 Emissive { 0.0f };
		std::string AlbedoTexture;
		std::string NormalTexture;
		std::string MetallicRoughnessTexture;
		std::string OcclusionTexture;
		std::string EmissiveTexture;
		std::string HeightTexture;
		float OcclusionStrength = 1.0f;
		float AlphaCutoff = 0.5f;
		float HeightScale = 0.0f;
		float Subsurface = 0.0f;
		glm::vec3 SubsurfaceColor { 1.0f, 0.86f, 0.72f };
		float Anisotropy = 0.0f;
		float Sheen = 0.0f;
		float ClearCoat = 0.0f;
		float ClearCoatRoughness = 0.08f;
		float SssScatterRadius = 0.35f;
		float IrisRefractionDepth = 0.12f;
		float IrisLimbusDarkening = 0.45f;
		std::string WrinkleNormalTexture;
		float WrinkleStrength = 0.0f;
		MaterialShadingModel ShadingModel = MaterialShadingModel::DefaultLit;
		MaterialBlendMode BlendMode = MaterialBlendMode::Opaque;
		bool DoubleSided = false;
		std::string ShaderPath;

		bool operator==(const MaterialDesc& other) const
		{
			return Name == other.Name
				&& BaseColor == other.BaseColor
				&& Metallic == other.Metallic
				&& Roughness == other.Roughness
				&& Emissive == other.Emissive
				&& AlbedoTexture == other.AlbedoTexture
				&& NormalTexture == other.NormalTexture
				&& MetallicRoughnessTexture == other.MetallicRoughnessTexture
				&& OcclusionTexture == other.OcclusionTexture
				&& EmissiveTexture == other.EmissiveTexture
				&& HeightTexture == other.HeightTexture
				&& OcclusionStrength == other.OcclusionStrength
				&& AlphaCutoff == other.AlphaCutoff
				&& HeightScale == other.HeightScale
				&& Subsurface == other.Subsurface
				&& SubsurfaceColor == other.SubsurfaceColor
				&& Anisotropy == other.Anisotropy
				&& Sheen == other.Sheen
				&& ClearCoat == other.ClearCoat
				&& ClearCoatRoughness == other.ClearCoatRoughness
				&& SssScatterRadius == other.SssScatterRadius
				&& IrisRefractionDepth == other.IrisRefractionDepth
				&& IrisLimbusDarkening == other.IrisLimbusDarkening
				&& WrinkleNormalTexture == other.WrinkleNormalTexture
				&& WrinkleStrength == other.WrinkleStrength
				&& ShadingModel == other.ShadingModel
				&& BlendMode == other.BlendMode
				&& DoubleSided == other.DoubleSided
				&& ShaderPath == other.ShaderPath;
		}
		bool operator!=(const MaterialDesc& other) const { return !(*this == other); }
	};

	//
	constexpr uint32_t kMaterialFormatVersion = 4;

	enum class MaterialField : uint8_t
	{
		Name = 0,
		BaseColor,
		Metallic,
		Roughness,
		Emissive,
		AlbedoTexture,
		NormalTexture,
		MetallicRoughnessTexture,
		OcclusionTexture,
		EmissiveTexture,
		HeightTexture,
		OcclusionStrength,
		AlphaCutoff,
		HeightScale,
		Subsurface,
		SubsurfaceColor,
		Anisotropy,
		Sheen,
		ClearCoat,
		ClearCoatRoughness,
		ShadingModel,
		BlendMode,
		DoubleSided,
		SssScatterRadius,
		IrisRefractionDepth,
		IrisLimbusDarkening,
		WrinkleNormalTexture,
		WrinkleStrength,
		Count,
	};

	constexpr size_t kMaterialFieldCount = static_cast<size_t>(MaterialField::Count);

	constexpr uint32_t MaterialFieldBit(MaterialField field)
	{
		return static_cast<uint32_t>(1u << static_cast<uint8_t>(field));
	}

	struct WLD_API MaterialFieldSet
	{
		uint32_t Bits = 0;

		bool Has(MaterialField field) const { return (Bits & MaterialFieldBit(field)) != 0; }
		void Set(MaterialField field) { Bits |= MaterialFieldBit(field); }
		void Clear(MaterialField field) { Bits &= ~MaterialFieldBit(field); }
		bool Empty() const { return Bits == 0; }
		bool All() const { return Bits == Everything().Bits; }
		int Count() const;
		static MaterialFieldSet Everything()
		{
			MaterialFieldSet set;
			set.Bits = static_cast<uint32_t>((1u << kMaterialFieldCount) - 1u);
			return set;
		}
		bool operator==(const MaterialFieldSet& other) const { return Bits == other.Bits; }
		bool operator!=(const MaterialFieldSet& other) const { return Bits != other.Bits; }
	};

	struct MaterialParamBinding
	{
		std::string ShaderPath;
		ParamType Type = ParamType::Float;
		bool operator==(const MaterialParamBinding& other) const
		{
			return ShaderPath == other.ShaderPath && Type == other.Type;
		}
	};

	struct WLD_API MaterialDocument
	{
		uint32_t FormatVersion = kMaterialFormatVersion;
		std::string ParentPath;
		MaterialDesc Values;
		MaterialFieldSet Overridden;
		bool HasShader = false;
		std::vector<MaterialParamOverride> Params;
		AssetId Identity;
		std::map<std::string, MaterialParamBinding> ParamBindings;
	};

	struct WLD_API MaterialLoadResult;

	//
	class WLD_API Material
	{
	public:
		const MaterialDesc& GetDesc() const { return m_Desc; }
		MaterialDesc& GetMutableDesc() { return m_Desc; }
		const std::string& GetPath() const { return m_Path; }
		uint32_t GetRevision() const { return m_Revision; }
		uint32_t FormatVersion() const { return m_FormatVersion; }
		const std::string* SourceText() const { return m_SourceText.get(); }
		AssetId Identity() const { return m_Identity; }

		// Independent editor state. The resolved parent stays a read-only reference.
		Ref<Material> CloneForEditing() const;
		MaterialDocument ToDocument() const;
		bool RestoreDocument(const MaterialDocument& document, std::string* error);
		// Re-resolve inherited values without authoring an edit or clearing dirty state.
		bool Rebase(const Ref<Material>& parent, std::string* error = nullptr);
		const Material* FieldOwner(MaterialField field) const;
		const Material* ParamOwner(const std::string& name, bool skipLocal = false) const;
		void OverrideField(MaterialField field);

		void SetDesc(const MaterialDesc& desc);
		void SetBaseColor(const glm::vec4& color) { if (m_Desc.BaseColor != color) { m_Desc.BaseColor = color; m_Overrides.Set(MaterialField::BaseColor); BumpRevision(); } }
		void SetMetallic(float value) { if (m_Desc.Metallic != value) { m_Desc.Metallic = value; m_Overrides.Set(MaterialField::Metallic); BumpRevision(); } }
		void SetRoughness(float value) { if (m_Desc.Roughness != value) { m_Desc.Roughness = value; m_Overrides.Set(MaterialField::Roughness); BumpRevision(); } }
		void SetEmissive(const glm::vec3& emissive) { if (m_Desc.Emissive != emissive) { m_Desc.Emissive = emissive; m_Overrides.Set(MaterialField::Emissive); BumpRevision(); } }
		void SetAlbedoTexture(const std::string& path) { if (m_Desc.AlbedoTexture != path) { m_Desc.AlbedoTexture = path; m_Overrides.Set(MaterialField::AlbedoTexture); BumpRevision(); } }
		void SetNormalTexture(const std::string& path) { if (m_Desc.NormalTexture != path) { m_Desc.NormalTexture = path; m_Overrides.Set(MaterialField::NormalTexture); BumpRevision(); } }
		void SetMetallicRoughnessTexture(const std::string& path) { if (m_Desc.MetallicRoughnessTexture != path) { m_Desc.MetallicRoughnessTexture = path; m_Overrides.Set(MaterialField::MetallicRoughnessTexture); BumpRevision(); } }
		void SetOcclusionTexture(const std::string& path) { if (m_Desc.OcclusionTexture != path) { m_Desc.OcclusionTexture = path; m_Overrides.Set(MaterialField::OcclusionTexture); BumpRevision(); } }
		void SetEmissiveTexture(const std::string& path) { if (m_Desc.EmissiveTexture != path) { m_Desc.EmissiveTexture = path; m_Overrides.Set(MaterialField::EmissiveTexture); BumpRevision(); } }
		void SetHeightTexture(const std::string& path) { if (m_Desc.HeightTexture != path) { m_Desc.HeightTexture = path; m_Overrides.Set(MaterialField::HeightTexture); BumpRevision(); } }
		void SetOcclusionStrength(float value) { if (m_Desc.OcclusionStrength != value) { m_Desc.OcclusionStrength = value; m_Overrides.Set(MaterialField::OcclusionStrength); BumpRevision(); } }
		void SetAlphaCutoff(float value) { if (m_Desc.AlphaCutoff != value) { m_Desc.AlphaCutoff = value; m_Overrides.Set(MaterialField::AlphaCutoff); BumpRevision(); } }
		void SetHeightScale(float value) { if (m_Desc.HeightScale != value) { m_Desc.HeightScale = value; m_Overrides.Set(MaterialField::HeightScale); BumpRevision(); } }
		void SetSubsurface(float value) { if (m_Desc.Subsurface != value) { m_Desc.Subsurface = value; m_Overrides.Set(MaterialField::Subsurface); BumpRevision(); } }
		void SetSubsurfaceColor(const glm::vec3& color) { if (m_Desc.SubsurfaceColor != color) { m_Desc.SubsurfaceColor = color; m_Overrides.Set(MaterialField::SubsurfaceColor); BumpRevision(); } }
		void SetAnisotropy(float value) { if (m_Desc.Anisotropy != value) { m_Desc.Anisotropy = value; m_Overrides.Set(MaterialField::Anisotropy); BumpRevision(); } }
		void SetSheen(float value) { if (m_Desc.Sheen != value) { m_Desc.Sheen = value; m_Overrides.Set(MaterialField::Sheen); BumpRevision(); } }
		void SetClearCoat(float value) { if (m_Desc.ClearCoat != value) { m_Desc.ClearCoat = value; m_Overrides.Set(MaterialField::ClearCoat); BumpRevision(); } }
		void SetClearCoatRoughness(float value) { if (m_Desc.ClearCoatRoughness != value) { m_Desc.ClearCoatRoughness = value; m_Overrides.Set(MaterialField::ClearCoatRoughness); BumpRevision(); } }
		void SetShadingModel(MaterialShadingModel model) { if (m_Desc.ShadingModel != model) { m_Desc.ShadingModel = model; m_Overrides.Set(MaterialField::ShadingModel); BumpRevision(); } }
		void SetBlendMode(MaterialBlendMode mode) { if (m_Desc.BlendMode != mode) { m_Desc.BlendMode = mode; m_Overrides.Set(MaterialField::BlendMode); BumpRevision(); } }
		void SetDoubleSided(bool value) { if (m_Desc.DoubleSided != value) { m_Desc.DoubleSided = value; m_Overrides.Set(MaterialField::DoubleSided); BumpRevision(); } }
		void SetSssScatterRadius(float value) { if (m_Desc.SssScatterRadius != value) { m_Desc.SssScatterRadius = value; m_Overrides.Set(MaterialField::SssScatterRadius); BumpRevision(); } }
		void SetIrisRefractionDepth(float value) { if (m_Desc.IrisRefractionDepth != value) { m_Desc.IrisRefractionDepth = value; m_Overrides.Set(MaterialField::IrisRefractionDepth); BumpRevision(); } }
		void SetIrisLimbusDarkening(float value) { if (m_Desc.IrisLimbusDarkening != value) { m_Desc.IrisLimbusDarkening = value; m_Overrides.Set(MaterialField::IrisLimbusDarkening); BumpRevision(); } }
		void SetWrinkleNormalTexture(const std::string& path) { if (m_Desc.WrinkleNormalTexture != path) { m_Desc.WrinkleNormalTexture = path; m_Overrides.Set(MaterialField::WrinkleNormalTexture); BumpRevision(); } }
		void SetWrinkleStrength(float value) { if (m_Desc.WrinkleStrength != value) { m_Desc.WrinkleStrength = value; m_Overrides.Set(MaterialField::WrinkleStrength); BumpRevision(); } }


		bool HasOverride(MaterialField field) const { return m_Overrides.Has(field); }
		const MaterialFieldSet& Overrides() const { return m_Overrides; }
		int OverrideCount() const { return m_Overrides.Count(); }

		void RevertField(MaterialField field);

		const std::string& ParentPath() const { return m_ParentPath; }
		const Ref<Material>& ResolvedParent() const { return m_Parent; }
		bool IsParentMissing() const { return !m_ParentPath.empty() && !m_Parent; }
		const std::string& ParentWarning() const { return m_ParentWarning; }


		//

		const std::string& ShaderPath() const { return m_Desc.ShaderPath; }
		std::string SurfaceKey() const;
		void SetSurfaceKeyOverride(std::string key) { m_SurfaceKeyOverride = std::move(key); }
		const std::string& SurfaceKeyOverride() const { return m_SurfaceKeyOverride; }
		void InvalidateShader() { BumpRevision(); }
		bool HasShaderOverride() const { return m_HasShaderOverride; }
		const std::string& ShaderWarning() const { return m_ShaderWarning; }
		const std::vector<MaterialParamDecl>& Params() const { return m_ParamDecls; }
		const std::vector<MaterialParamOverride>& ParamOverrides() const { return m_ParamOverrides; }
		const std::vector<std::string>& ParamWarnings() const { return m_ParamWarnings; }

		bool HasParamOverride(const std::string& name) const;
		const std::string* FindParamOverride(const std::string& name) const;
		MaterialParamSource ParamSource(const std::string& name) const;
		std::string ParamDefaultValue(const std::string& name) const;
		std::string ResolvedParamValue(const std::string& name) const;
		bool ParamMatchesDefault(const std::string& name) const;

		void SetShaderPath(const std::string& path);
		void RevertShader();
		void SetParamOverride(const std::string& name, const std::string& value);
		void RevertParam(const std::string& name);

		void InvalidateTextures() { BumpRevision(); }

		bool IsDirty() const { return m_Dirty; }
		void MarkDirty(bool dirty = true) { m_Dirty = dirty; }

	private:
		friend class MaterialLibrary;
		friend struct MaterialLoadResult;

		explicit Material(MaterialDesc desc, std::string path)
			: m_Desc(std::move(desc)), m_Path(std::move(path)) {}

		void BumpRevision() { ++m_Revision; }
		void SetPath(std::string path) { m_Path = std::move(path); }

		MaterialDesc m_Desc;
		std::string m_Path;
		std::string m_ParentPath;
		MaterialFieldSet m_Overrides;
		bool m_HasShaderOverride = false;
		std::vector<MaterialParamOverride> m_ParamOverrides;
		std::map<std::string, MaterialParamBinding> m_ParamBindings;
		std::vector<MaterialParamDecl> m_ParamDecls;
		std::vector<std::string> m_ParamWarnings;
		std::string m_ShaderWarning;
		AssetId m_Identity;
		Ref<Material> m_Parent;
		std::string m_ParentWarning;
		std::string m_SurfaceKeyOverride;
		// The bytes last parsed for this layer only. Clones share the immutable
		// baseline so checked publication can detect even same-timestamp changes.
		Ref<const std::string> m_SourceText;
		uint32_t m_FormatVersion = kMaterialFormatVersion;
		uint32_t m_Revision = 1;
		bool m_Dirty = false;
		void RecomputeParamWarnings();
		std::filesystem::file_time_type m_FileTime = std::filesystem::file_time_type::min();
	};

	struct WLD_API MaterialLoadResult
	{
		bool Success = false;
		std::string Error;
	};

	namespace MaterialIO
	{
		constexpr uint32_t kFormatVersion = kMaterialFormatVersion;

		WLD_API const MaterialDesc& DefaultMaterialDesc();

		WLD_API std::string NormalizePath(const std::string& path);

		WLD_API const char* FieldKey(MaterialField field);
		WLD_API std::string FormatFieldValue(const MaterialDesc& desc, MaterialField field);

		WLD_API MaterialLoadResult ParseDocument(const std::string& text, MaterialDocument& out, std::string* error);
		WLD_API MaterialLoadResult ParsePatch(const std::string& text, MaterialDocument& out, std::string* error);

		WLD_API MaterialDesc MergeDocument(const MaterialDocument& document, const MaterialDesc* parentDesc);


		WLD_API MaterialLoadResult Parse(const std::string& text, MaterialDesc& out, std::string* error);

		WLD_API std::string SerializeDocument(const MaterialDocument& document,
			const std::vector<MaterialParamDecl>* paramDecls = nullptr);
		WLD_API std::string Serialize(const MaterialDesc& desc, AssetId identity);
		WLD_API bool EquivalentForSave(const MaterialDesc& actual, const MaterialDesc& expected,
			float tolerance = 1e-6f);

		WLD_API bool ReadFileText(const std::string& path, std::string& out);
		WLD_API bool WriteFileText(const std::string& path, const std::string& text, std::string* error);
	}
}
