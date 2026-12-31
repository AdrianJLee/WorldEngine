#include "wldpch.h"

#include "World/Renderer/Material.h"
#include "World/Core/AssetId.h"

#include "World/Core/Application.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace World
{
	namespace
	{
		std::string Trim(const std::string& text)
		{
			const size_t begin = text.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos)
				return {};
			const size_t end = text.find_last_not_of(" \t\r\n");
			return text.substr(begin, end - begin + 1);
		}

		bool InRange(float value, float min, float max)
		{
			return value >= min && value <= max;
		}

		void ClampWarn(float& value, float min, float max, const char* name, std::string* warning)
		{
			if (InRange(value, min, max))
				return;
			const float clamped = std::clamp(value, min, max);
			if (warning)
			{
				if (!warning->empty())
					warning->append("; ");
				warning->append(name);
				warning->append(" is out of range [")
					.append(std::to_string(min)).append(", ").append(std::to_string(max))
					.append("], clamped to ").append(std::to_string(clamped));
			}
			value = clamped;
		}

		glm::vec4 ReadVec4(const YAML::Node& node, const glm::vec4& fallback, const char* field, std::string* warning)
		{
			if (!node)
				return fallback;
			if (!node.IsSequence() || node.size() != 4)
			{
				if (warning)
				{
					if (!warning->empty()) warning->append("; ");
					warning->append(field).append(" requires 4 numbers; using the default");
				}
				return fallback;
			}
			glm::vec4 out;
			for (int i = 0; i < 4; ++i)
			{
				try { out[i] = node[i].as<float>(); }
				catch (const YAML::Exception&)
				{
					if (warning)
					{
						if (!warning->empty()) warning->append("; ");
						warning->append(field).append(": contains non-numeric entries; using the default");
					}
					return fallback;
				}
			}
			return out;
		}

		glm::vec3 ReadVec3(const YAML::Node& node, const glm::vec3& fallback, const char* field, std::string* warning)
		{
			if (!node)
				return fallback;
			if (!node.IsSequence() || node.size() != 3)
			{
				if (warning)
				{
					if (!warning->empty()) warning->append("; ");
					warning->append(field).append(" requires 3 numbers; using the default");
				}
				return fallback;
			}
			glm::vec3 out;
			for (int i = 0; i < 3; ++i)
			{
				try { out[i] = node[i].as<float>(); }
				catch (const YAML::Exception&)
				{
					if (warning)
					{
						if (!warning->empty()) warning->append("; ");
						warning->append(field).append(": contains non-numeric entries; using the default");
					}
					return fallback;
				}
			}
			return out;
		}

		const char* BlendModeName(MaterialBlendMode mode)
		{
			switch (mode)
			{
			case MaterialBlendMode::Transparent: return "Transparent";
			case MaterialBlendMode::Masked: return "Masked";
			case MaterialBlendMode::Additive: return "Additive";
			case MaterialBlendMode::Opaque:
			default: return "Opaque";
			}
		}

		const char* ShadingModelName(MaterialShadingModel model)
		{
			switch (model)
			{
			case MaterialShadingModel::SubsurfaceSkin: return "SubsurfaceSkin";
			case MaterialShadingModel::Eye: return "Eye";
			case MaterialShadingModel::Hair: return "Hair";
			case MaterialShadingModel::Unlit: return "Unlit";
			case MaterialShadingModel::DefaultLit:
			default: return "DefaultLit";
			}
		}

		std::string FormatFloat(float value)
		{
			//
			//
			if (std::isfinite(value))
			{
				char buffer[64] = {};
				const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
				if (result.ec == std::errc())
					return std::string(buffer, result.ptr);
			}
			std::ostringstream stream;
			stream.precision(6);
			stream << std::fixed << value;
			std::string text = stream.str();
			while (text.size() > 3 && text.back() == '0' && text[text.size() - 2] != '.')
				text.pop_back();
			return text;
		}

		std::string FormatVec(const glm::vec4& value)
		{
			return "[" + FormatFloat(value.x) + ", " + FormatFloat(value.y) + ", "
				+ FormatFloat(value.z) + ", " + FormatFloat(value.w) + "]";
		}

		std::string FormatVec(const glm::vec3& value)
		{
			return "[" + FormatFloat(value.x) + ", " + FormatFloat(value.y) + ", "
				+ FormatFloat(value.z) + "]";
		}

		std::string Quote(const std::string& text)
		{
			std::string out = "\"";
			for (const char c : text)
			{
				if (c == '"' || c == '\\')
					out.push_back('\\');
				out.push_back(c);
			}
			out.push_back('"');
			return out;
		}

		bool NeedsQuoting(const std::string& text)
		{
			if (text.empty())
				return true;
			if (text.front() == ' ' || text.front() == '\t' || text.back() == ' ' || text.back() == '\t')
				return true;
			for (std::size_t index = 0; index < text.size(); ++index)
			{
				const char c = text[index];
				if (c == '#' || c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t')
					return true;
				if (c == ':' && index + 1 < text.size() && text[index + 1] == ' ')
					return true;
			}
			return false;
		}

		std::string FormatLogicalPath(const std::string& text)
		{
			return NeedsQuoting(text) ? Quote(text) : text;
		}

		bool ReadParamValueText(const YAML::Node& node, std::string* out)
		{
			if (node.IsScalar())
			{
				if (out) *out = Trim(node.Scalar());
				return true;
			}
			if (node.IsSequence())
			{
				std::string text;
				for (const YAML::Node& element : node)
				{
					if (!element.IsScalar())
						return false;
					if (!text.empty())
						text.append(", ");
					text.append(Trim(element.Scalar()));
				}
				if (out) *out = text;
				return true;
			}
			return false;
		}

		std::string FormatParamValueText(const std::string& name, const std::string& value,
			const std::vector<MaterialParamDecl>* paramDecls)
		{
			const MaterialParamDecl* decl = paramDecls ? FindParamDecl(*paramDecls, name) : nullptr;
			if (decl)
			{
				switch (decl->Type)
				{
					case ParamType::Texture2D:
						return Quote(value);
					case ParamType::Bool:
					case ParamType::Float:
					case ParamType::Int:
						return IsParamValueCompatible(decl->Type, value) ? value : Quote(value);
					case ParamType::Vec2:
					case ParamType::Vec3:
					case ParamType::Vec4:
					case ParamType::Color:
					{
						std::string normalized;
						std::string reason;
						if (NormalizeParamValue(decl->Type, value, &normalized, &reason))
							return "[" + normalized + "]";
						return Quote(value);
					}
				}
			}
			return FormatLogicalPath(value);
		}

		void AssignField(MaterialDesc& target, const MaterialDesc& source, MaterialField field)
		{
			switch (field)
			{
			case MaterialField::Name: target.Name = source.Name; break;
			case MaterialField::BaseColor: target.BaseColor = source.BaseColor; break;
			case MaterialField::Metallic: target.Metallic = source.Metallic; break;
			case MaterialField::Roughness: target.Roughness = source.Roughness; break;
			case MaterialField::Emissive: target.Emissive = source.Emissive; break;
			case MaterialField::AlbedoTexture: target.AlbedoTexture = source.AlbedoTexture; break;
			case MaterialField::NormalTexture: target.NormalTexture = source.NormalTexture; break;
			case MaterialField::MetallicRoughnessTexture: target.MetallicRoughnessTexture = source.MetallicRoughnessTexture; break;
			case MaterialField::OcclusionTexture: target.OcclusionTexture = source.OcclusionTexture; break;
			case MaterialField::EmissiveTexture: target.EmissiveTexture = source.EmissiveTexture; break;
			case MaterialField::HeightTexture: target.HeightTexture = source.HeightTexture; break;
			case MaterialField::OcclusionStrength: target.OcclusionStrength = source.OcclusionStrength; break;
			case MaterialField::AlphaCutoff: target.AlphaCutoff = source.AlphaCutoff; break;
			case MaterialField::HeightScale: target.HeightScale = source.HeightScale; break;
			case MaterialField::Subsurface: target.Subsurface = source.Subsurface; break;
			case MaterialField::SubsurfaceColor: target.SubsurfaceColor = source.SubsurfaceColor; break;
			case MaterialField::Anisotropy: target.Anisotropy = source.Anisotropy; break;
			case MaterialField::Sheen: target.Sheen = source.Sheen; break;
			case MaterialField::ClearCoat: target.ClearCoat = source.ClearCoat; break;
			case MaterialField::ClearCoatRoughness: target.ClearCoatRoughness = source.ClearCoatRoughness; break;
			case MaterialField::SssScatterRadius: target.SssScatterRadius = source.SssScatterRadius; break;
			case MaterialField::IrisRefractionDepth: target.IrisRefractionDepth = source.IrisRefractionDepth; break;
			case MaterialField::IrisLimbusDarkening: target.IrisLimbusDarkening = source.IrisLimbusDarkening; break;
			case MaterialField::WrinkleNormalTexture: target.WrinkleNormalTexture = source.WrinkleNormalTexture; break;
			case MaterialField::WrinkleStrength: target.WrinkleStrength = source.WrinkleStrength; break;
			case MaterialField::ShadingModel: target.ShadingModel = source.ShadingModel; break;
			case MaterialField::BlendMode: target.BlendMode = source.BlendMode; break;
			case MaterialField::DoubleSided: target.DoubleSided = source.DoubleSided; break;
			case MaterialField::Count: break;
			}
		}

		bool FieldsEqual(const MaterialDesc& a, const MaterialDesc& b, MaterialField field)
		{
			switch (field)
			{
			case MaterialField::Name: return a.Name == b.Name;
			case MaterialField::BaseColor: return a.BaseColor == b.BaseColor;
			case MaterialField::Metallic: return a.Metallic == b.Metallic;
			case MaterialField::Roughness: return a.Roughness == b.Roughness;
			case MaterialField::Emissive: return a.Emissive == b.Emissive;
			case MaterialField::AlbedoTexture: return a.AlbedoTexture == b.AlbedoTexture;
			case MaterialField::NormalTexture: return a.NormalTexture == b.NormalTexture;
			case MaterialField::MetallicRoughnessTexture: return a.MetallicRoughnessTexture == b.MetallicRoughnessTexture;
			case MaterialField::OcclusionTexture: return a.OcclusionTexture == b.OcclusionTexture;
			case MaterialField::EmissiveTexture: return a.EmissiveTexture == b.EmissiveTexture;
			case MaterialField::HeightTexture: return a.HeightTexture == b.HeightTexture;
			case MaterialField::OcclusionStrength: return a.OcclusionStrength == b.OcclusionStrength;
			case MaterialField::AlphaCutoff: return a.AlphaCutoff == b.AlphaCutoff;
			case MaterialField::HeightScale: return a.HeightScale == b.HeightScale;
			case MaterialField::Subsurface: return a.Subsurface == b.Subsurface;
			case MaterialField::SubsurfaceColor: return a.SubsurfaceColor == b.SubsurfaceColor;
			case MaterialField::Anisotropy: return a.Anisotropy == b.Anisotropy;
			case MaterialField::Sheen: return a.Sheen == b.Sheen;
			case MaterialField::ClearCoat: return a.ClearCoat == b.ClearCoat;
			case MaterialField::ClearCoatRoughness: return a.ClearCoatRoughness == b.ClearCoatRoughness;
			case MaterialField::SssScatterRadius: return a.SssScatterRadius == b.SssScatterRadius;
			case MaterialField::IrisRefractionDepth: return a.IrisRefractionDepth == b.IrisRefractionDepth;
			case MaterialField::IrisLimbusDarkening: return a.IrisLimbusDarkening == b.IrisLimbusDarkening;
			case MaterialField::WrinkleNormalTexture: return a.WrinkleNormalTexture == b.WrinkleNormalTexture;
			case MaterialField::WrinkleStrength: return a.WrinkleStrength == b.WrinkleStrength;
			case MaterialField::ShadingModel: return a.ShadingModel == b.ShadingModel;
			case MaterialField::BlendMode: return a.BlendMode == b.BlendMode;
			case MaterialField::DoubleSided: return a.DoubleSided == b.DoubleSided;
			case MaterialField::Count: break;
			}
			return false;
		}
	}

	int MaterialFieldSet::Count() const
	{
		int count = 0;
		for (uint8_t index = 0; index < static_cast<uint8_t>(MaterialField::Count); ++index)
			if (Has(static_cast<MaterialField>(index)))
				++count;
		return count;
	}

	Ref<Material> Material::CloneForEditing() const
	{
		return Ref<Material>(new Material(*this));
	}

	MaterialDocument Material::ToDocument() const
	{
		MaterialDocument document;
		document.FormatVersion = m_FormatVersion;
		document.ParentPath = m_ParentPath;
		document.Values = m_Desc;
		document.Overridden = m_Overrides;
		document.HasShader = m_HasShaderOverride;
		document.Params = m_ParamOverrides;
		document.ParamBindings = m_ParamBindings;
		document.Identity = m_Identity;
		return document;
	}

	bool Material::RestoreDocument(const MaterialDocument& document, std::string* error)
	{
		Ref<Material> parent;
		if (!document.ParentPath.empty())
		{
			if (MaterialLibrary::NormalizePath(document.ParentPath) == m_Path)
			{
				if (error) *error = "Material cannot inherit from itself";
				return false;
			}
			parent = m_Parent && document.ParentPath == m_ParentPath ? m_Parent
				: MaterialLibrary::Get().Load(document.ParentPath, error);
			if (!parent) return false;
			for (const Material* ancestor = parent.get(); ancestor; ancestor = ancestor->m_Parent.get())
			{
				if (ancestor == this || (!m_Path.empty() && ancestor->GetPath() == m_Path))
				{
					if (error) *error = "Material parent cycle detected";
					return false;
				}
			}
		}
		m_Desc = MaterialIO::MergeDocument(document, parent ? &parent->GetDesc() : nullptr);
		m_Parent = std::move(parent);
		m_ParentPath = document.ParentPath;
		m_ParentWarning.clear();
		m_Overrides = document.Overridden;
		m_HasShaderOverride = document.HasShader;
		m_ParamOverrides = document.Params;
		m_ParamBindings = document.ParamBindings;
		m_Identity = document.Identity;
		MaterialLibrary::Get().RefreshParams(*this);
		BumpRevision();
		MarkDirty();
		return true;
	}

	bool Material::Rebase(const Ref<Material>& parent, std::string* error)
	{
		if ((parent ? parent->GetPath() : std::string()) != m_ParentPath)
		{
			if (error) *error = "Parent does not match the material document";
			return false;
		}
		for (const Material* layer = parent.get(); layer; layer = layer->m_Parent.get())
		{
			if (layer == this || (!m_Path.empty() && layer->m_Path == m_Path))
			{
				if (error) *error = "Material parent cycle detected";
				return false;
			}
		}
		m_Desc = MaterialIO::MergeDocument(ToDocument(), parent ? &parent->m_Desc : nullptr);
		m_Parent = parent;
		m_ParentWarning.clear();
		MaterialLibrary::Get().RefreshParams(*this);
		BumpRevision();
		return true;
	}

	const Material* Material::FieldOwner(MaterialField field) const
	{
		if (field >= MaterialField::Count) return nullptr;
		for (const Material* layer = this; layer; layer = layer->m_Parent.get())
			if (layer->HasOverride(field)) return layer;
		return nullptr;
	}

	void Material::OverrideField(MaterialField field)
	{
		if (field >= MaterialField::Count || HasOverride(field)) return;
		m_Overrides.Set(field);
		BumpRevision();
		MarkDirty();
	}

	void Material::SetDesc(const MaterialDesc& desc)
	{
		if (m_Desc == desc)
			return;
		for (uint8_t index = 0; index < static_cast<uint8_t>(MaterialField::Count); ++index)
		{
			const MaterialField field = static_cast<MaterialField>(index);
			if (!FieldsEqual(m_Desc, desc, field))
				m_Overrides.Set(field);
		}
		const bool shaderChanged = m_Desc.ShaderPath != desc.ShaderPath;
		m_Desc = desc;
		if (shaderChanged)
		{
			m_HasShaderOverride = true;
			MaterialLibrary::Get().RefreshParams(*this);
		}
		BumpRevision();
	}

	void Material::RevertField(MaterialField field)
	{
		if (!m_Overrides.Has(field))
			return;
		const MaterialDesc& inherited = m_Parent ? m_Parent->GetDesc() : MaterialIO::DefaultMaterialDesc();
		AssignField(m_Desc, inherited, field);
		m_Overrides.Clear(field);
		BumpRevision();
		MarkDirty(true);
	}


	void Material::RecomputeParamWarnings()
	{
		m_ParamWarnings = BuildParamWarnings(m_ParamDecls, m_ParamOverrides, m_Desc.ShaderPath);
		for (const auto& item : m_ParamOverrides)
		{
			const auto* decl = FindParamDecl(m_ParamDecls, item.Name);
			if (!decl) continue;
			// Legacy assets gain a binding in memory on their first successful
			// resolution. Hot reload never silently changes the stored type.
			m_ParamBindings.try_emplace(item.Name, MaterialParamBinding { ShaderPath(), decl->Type });
			if (IsParamValueCompatible(decl->Type, item.Value) && ParamOwner(item.Name) != this)
				m_ParamWarnings.push_back("Parameter '" + item.Name
					+ "' has a different shader, type or range. Its original value is retained but inactive.");
		}
	}

	const std::string* Material::FindParamOverride(const std::string& name) const
	{
		for (const MaterialParamOverride& entry : m_ParamOverrides)
			if (entry.Name == name)
				return &entry.Value;
		return nullptr;
	}

	bool Material::HasParamOverride(const std::string& name) const
	{
		return FindParamOverride(name) != nullptr;
	}

	const Material* Material::ParamOwner(const std::string& name, bool skipLocal) const
	{
		const auto* decl = FindParamDecl(m_ParamDecls, name);
		for (const Material* layer = skipLocal ? m_Parent.get() : this; layer; layer = layer->m_Parent.get())
		{
			// A new shader defines a new parameter namespace. A coincidental
			// name match must not leak an override into an unrelated declaration.
			if (layer->ShaderPath() != ShaderPath()) break;
			const auto* value = layer->FindParamOverride(name);
			if (!value) continue;
			const auto* source = FindParamDecl(layer->m_ParamDecls, name);
			const auto binding = layer->m_ParamBindings.find(name);
			if (binding != layer->m_ParamBindings.end()
				&& (binding->second.ShaderPath != ShaderPath() || !decl || binding->second.Type != decl->Type))
				continue;
			if (!decl || !source || source->Type != decl->Type || !IsParamValueCompatible(decl->Type, *value))
				continue;
			float scalar = 0.0f;
			int integer = 0;
			if (decl->Type == ParamType::Float
				&& (!ParseParamFloat(*value, &scalar) || !InRange(scalar, decl->Min, decl->Max))) continue;
			if (decl->Type == ParamType::Int
				&& (!ParseParamInt(*value, &integer) || !InRange(static_cast<float>(integer), decl->Min, decl->Max))) continue;
			return layer;
		}
		return nullptr;
	}

	MaterialParamSource Material::ParamSource(const std::string& name) const
	{
		const auto* owner = ParamOwner(name);
		return owner == this ? MaterialParamSource::Local
			: owner ? MaterialParamSource::Parent : MaterialParamSource::ShaderDefault;
	}

	std::string Material::ParamDefaultValue(const std::string& name) const
	{
		const MaterialParamDecl* decl = FindParamDecl(m_ParamDecls, name);
		return decl ? decl->Default : std::string();
	}

	std::string Material::ResolvedParamValue(const std::string& name) const
	{
		if (const auto* owner = ParamOwner(name))
			return *owner->FindParamOverride(name);
		return ParamDefaultValue(name);
	}

	bool Material::ParamMatchesDefault(const std::string& name) const
	{
		const std::string* local = FindParamOverride(name);
		if (!local)
			return false;
		const MaterialParamDecl* decl = FindParamDecl(m_ParamDecls, name);
		if (!decl)
			return false;
		std::string normalized;
		std::string reason;
		if (!NormalizeParamValue(decl->Type, *local, &normalized, &reason))
			return false;
		std::string defaultNormalized;
		if (!NormalizeParamValue(decl->Type, decl->Default, &defaultNormalized, &reason))
			return false;
		return normalized == defaultNormalized;
	}

	std::string Material::SurfaceKey() const
	{
		if (!m_SurfaceKeyOverride.empty())
			return m_SurfaceKeyOverride;
		if (m_Desc.ShaderPath.empty())
			return {};
		return MaterialIO::NormalizePath(m_Desc.ShaderPath);
	}

	void Material::SetShaderPath(const std::string& path)
	{
		const std::string normalized = MaterialIO::NormalizePath(path);
		if (m_HasShaderOverride && m_Desc.ShaderPath == normalized)
			return;
		m_Desc.ShaderPath = normalized;
		m_HasShaderOverride = true;
		MaterialLibrary::Get().RefreshParams(*this);
		BumpRevision();
		MarkDirty(true);
	}

	void Material::RevertShader()
	{
		if (!m_HasShaderOverride)
			return;
		m_Desc.ShaderPath = m_Parent ? m_Parent->GetDesc().ShaderPath : std::string();
		m_HasShaderOverride = false;
		MaterialLibrary::Get().RefreshParams(*this);
		BumpRevision();
		MarkDirty(true);
	}

	void Material::SetParamOverride(const std::string& name, const std::string& value)
	{
		if (name.empty())
			return;
		std::string stored = value;
		bool rebound = false;
		if (const MaterialParamDecl* decl = FindParamDecl(m_ParamDecls, name))
		{
			const MaterialParamBinding binding { ShaderPath(), decl->Type };
			const auto old = m_ParamBindings.find(name);
			rebound = old == m_ParamBindings.end() || !(old->second == binding);
			if (rebound) m_ParamBindings[name] = binding;
			std::string normalized;
			std::string reason;
			if (NormalizeParamValue(decl->Type, value, &normalized, &reason))
				stored = normalized;
		}
		for (MaterialParamOverride& entry : m_ParamOverrides)
		{
			if (entry.Name != name)
				continue;
			if (entry.Value == stored && !rebound)
				return;
			entry.Value = stored;
			RecomputeParamWarnings();
			BumpRevision();
			MarkDirty(true);
			return;
		}
		m_ParamOverrides.push_back(MaterialParamOverride { name, stored });
		RecomputeParamWarnings();
		BumpRevision();
		MarkDirty(true);
	}

	void Material::RevertParam(const std::string& name)
	{
		for (auto entry = m_ParamOverrides.begin(); entry != m_ParamOverrides.end(); ++entry)
		{
			if (entry->Name != name)
				continue;
			m_ParamOverrides.erase(entry);
			m_ParamBindings.erase(name);
			RecomputeParamWarnings();
			BumpRevision();
			MarkDirty(true);
			return;
		}
	}

	namespace MaterialIO
	{
		const MaterialDesc& DefaultMaterialDesc()
		{
			static const MaterialDesc kDefault;
			return kDefault;
		}

		std::string NormalizePath(const std::string& path)
		{
			std::string normalized;
			normalized.reserve(path.size());
			for (const char c : path)
				normalized.push_back(c == '\\' ? '/' : c);
			while (normalized.rfind("./", 0) == 0)
				normalized.erase(0, 2);
			normalized.erase(std::unique(normalized.begin(), normalized.end(),
				[](char a, char b) { return a == '/' && b == '/'; }), normalized.end());
			return normalized;
		}

		const char* FieldKey(MaterialField field)
		{
			switch (field)
			{
			case MaterialField::Name: return "Name";
			case MaterialField::BaseColor: return "BaseColor";
			case MaterialField::Metallic: return "Metallic";
			case MaterialField::Roughness: return "Roughness";
			case MaterialField::Emissive: return "Emissive";
			case MaterialField::AlbedoTexture: return "AlbedoTexture";
			case MaterialField::NormalTexture: return "NormalTexture";
			case MaterialField::MetallicRoughnessTexture: return "MetallicRoughnessTexture";
			case MaterialField::OcclusionTexture: return "OcclusionTexture";
			case MaterialField::EmissiveTexture: return "EmissiveTexture";
			case MaterialField::HeightTexture: return "HeightTexture";
			case MaterialField::OcclusionStrength: return "OcclusionStrength";
			case MaterialField::AlphaCutoff: return "AlphaCutoff";
			case MaterialField::HeightScale: return "HeightScale";
			case MaterialField::Subsurface: return "Subsurface";
			case MaterialField::SubsurfaceColor: return "SubsurfaceColor";
			case MaterialField::Anisotropy: return "Anisotropy";
			case MaterialField::Sheen: return "Sheen";
			case MaterialField::ClearCoat: return "ClearCoat";
			case MaterialField::ClearCoatRoughness: return "ClearCoatRoughness";
			case MaterialField::SssScatterRadius: return "SssScatterRadius";
			case MaterialField::IrisRefractionDepth: return "IrisRefractionDepth";
			case MaterialField::IrisLimbusDarkening: return "IrisLimbusDarkening";
			case MaterialField::WrinkleNormalTexture: return "WrinkleNormalTexture";
			case MaterialField::WrinkleStrength: return "WrinkleStrength";
			case MaterialField::ShadingModel: return "ShadingModel";
			case MaterialField::BlendMode: return "BlendMode";
			case MaterialField::DoubleSided: return "DoubleSided";
			case MaterialField::Count: break;
			}
			return "";
		}

		std::string FormatFieldValue(const MaterialDesc& desc, MaterialField field)
		{
			switch (field)
			{
			case MaterialField::Name: return desc.Name;
			case MaterialField::BaseColor: return FormatVec(desc.BaseColor);
			case MaterialField::Metallic: return FormatFloat(desc.Metallic);
			case MaterialField::Roughness: return FormatFloat(desc.Roughness);
			case MaterialField::Emissive: return FormatVec(desc.Emissive);
			case MaterialField::AlbedoTexture: return desc.AlbedoTexture.empty() ? "(none)" : desc.AlbedoTexture;
			case MaterialField::NormalTexture: return desc.NormalTexture.empty() ? "(none)" : desc.NormalTexture;
			case MaterialField::MetallicRoughnessTexture: return desc.MetallicRoughnessTexture.empty() ? "(none)" : desc.MetallicRoughnessTexture;
			case MaterialField::OcclusionTexture: return desc.OcclusionTexture.empty() ? "(none)" : desc.OcclusionTexture;
			case MaterialField::EmissiveTexture: return desc.EmissiveTexture.empty() ? "(none)" : desc.EmissiveTexture;
			case MaterialField::HeightTexture: return desc.HeightTexture.empty() ? "(none)" : desc.HeightTexture;
			case MaterialField::OcclusionStrength: return FormatFloat(desc.OcclusionStrength);
			case MaterialField::AlphaCutoff: return FormatFloat(desc.AlphaCutoff);
			case MaterialField::HeightScale: return FormatFloat(desc.HeightScale);
			case MaterialField::Subsurface: return FormatFloat(desc.Subsurface);
			case MaterialField::SubsurfaceColor: return FormatVec(desc.SubsurfaceColor);
			case MaterialField::Anisotropy: return FormatFloat(desc.Anisotropy);
			case MaterialField::Sheen: return FormatFloat(desc.Sheen);
			case MaterialField::ClearCoat: return FormatFloat(desc.ClearCoat);
			case MaterialField::ClearCoatRoughness: return FormatFloat(desc.ClearCoatRoughness);
			case MaterialField::SssScatterRadius: return FormatFloat(desc.SssScatterRadius);
			case MaterialField::IrisRefractionDepth: return FormatFloat(desc.IrisRefractionDepth);
			case MaterialField::IrisLimbusDarkening: return FormatFloat(desc.IrisLimbusDarkening);
			case MaterialField::WrinkleNormalTexture: return desc.WrinkleNormalTexture.empty() ? "(none)" : desc.WrinkleNormalTexture;
			case MaterialField::WrinkleStrength: return FormatFloat(desc.WrinkleStrength);
			case MaterialField::ShadingModel: return ShadingModelName(desc.ShadingModel);
			case MaterialField::BlendMode: return BlendModeName(desc.BlendMode);
			case MaterialField::DoubleSided: return desc.DoubleSided ? "true" : "false";
			case MaterialField::Count: break;
			}
			return std::string();
		}

		static MaterialLoadResult ParseLayer(const std::string& text, MaterialDocument& out,
			std::string* error, bool patch)
		{
			MaterialLoadResult result;
			out = MaterialDocument {};

			YAML::Node root;
			try
			{
				root = YAML::Load(text);
			}
			catch (const YAML::Exception& exception)
			{
				result.Error = std::string("YAML parse failed: ") + exception.what();
				if (error) *error = result.Error;
				return result;
			}
			if (!root || !root.IsMap())
			{
				result.Error = "Material file is empty or is not a mapping";
				if (error) *error = result.Error;
				return result;
			}

			uint32_t version = kFormatVersion;
			try
			{
				if (root["FormatVersion"])
					version = root["FormatVersion"].as<uint32_t>();
			}
			catch (const YAML::Exception&)
			{
				result.Error = "FormatVersion is not an integer";
				if (error) *error = result.Error;
				return result;
			}
			if (version == 0 || version > kFormatVersion)
			{
				result.Error = "Unsupported material format version " + std::to_string(version)
					+ " (this engine supports versions 1.." + std::to_string(kFormatVersion) + ")";
				if (error) *error = result.Error;
				return result;
			}
			out.FormatVersion = version;

			std::string warning;
			try
			{
				if (patch && (root["Parent"] || root["Shader"] || root["AssetId"]))
				{
					result.Error = "Material patch cannot replace AssetId, Parent or Shader";
					if (error) *error = result.Error;
					return result;
				}
				if (root["Parent"])
				{
					out.ParentPath = NormalizePath(root["Parent"].as<std::string>());
				}
				if (!patch && !root["AssetId"])
				{
					result.Error = "Material is missing AssetId (stable asset identity); re-import or re-save it in the editor";
					if (error) *error = result.Error;
					return result;
				}
				if (!patch && !ParseAssetId(root["AssetId"].as<std::string>(), &out.Identity))
				{
					result.Error = "AssetId is not a valid hexadecimal identity: " + root["AssetId"].as<std::string>();
					if (error) *error = result.Error;
					return result;
				}
				if (root["Shader"])
				{
					out.Values.ShaderPath = NormalizePath(root["Shader"].as<std::string>());
					out.HasShader = true;
				}
				if (root["Params"])
				{
					const YAML::Node params = root["Params"];
					if (!params.IsMap())
					{
						result.Error = "Params must be a mapping (parameter name: value)";
						if (error) *error = result.Error;
						return result;
					}
					for (const auto& entry : params)
					{
						MaterialParamOverride override;
						override.Name = entry.first.as<std::string>();
						if (override.Name.empty())
						{
							result.Error = "Params contains an empty parameter name";
							if (error) *error = result.Error;
							return result;
						}
						for (const MaterialParamOverride& existing : out.Params)
						{
							if (existing.Name == override.Name)
							{
								result.Error = "Params parameter '" + override.Name + "' is duplicated";
								if (error) *error = result.Error;
								return result;
							}
						}
						if (!ReadParamValueText(entry.second, &override.Value))
						{
							result.Error = "Parameter '" + override.Name + "' value must be a scalar or sequence (nested structures are not supported)";
							if (error) *error = result.Error;
							return result;
						}
						out.Params.push_back(std::move(override));
					}
				}
				if (const auto bindings = root["ParamBindings"])
				{
					if (!bindings.IsMap())
					{
						result.Error = "ParamBindings must be a mapping";
						if (error) *error = result.Error;
						return result;
					}
					for (const auto& item : bindings)
					{
						const auto key = item.first.as<std::string>();
						MaterialParamBinding binding;
						if (!item.second.IsMap() || !item.second["ShaderPath"] || !item.second["Type"]
							|| !ParseParamTypeName(item.second["Type"].as<std::string>(), &binding.Type)
							|| out.ParamBindings.count(key) || std::none_of(out.Params.begin(), out.Params.end(),
								[&key](const auto& param) { return param.Name == key; }))
						{
							result.Error = "Invalid parameter binding: " + key;
							if (error) *error = result.Error;
							return result;
						}
						binding.ShaderPath = NormalizePath(item.second["ShaderPath"].as<std::string>());
						out.ParamBindings.emplace(key, std::move(binding));
					}
				}
				if (root["Name"])
				{
					out.Values.Name = root["Name"].as<std::string>();
					out.Overridden.Set(MaterialField::Name);
				}
				if (root["BaseColor"])
				{
					out.Values.BaseColor = ReadVec4(root["BaseColor"], out.Values.BaseColor, "BaseColor", &warning);
					out.Overridden.Set(MaterialField::BaseColor);
				}
				if (root["Metallic"])
				{
					out.Values.Metallic = root["Metallic"].as<float>();
					out.Overridden.Set(MaterialField::Metallic);
				}
				if (root["Roughness"])
				{
					out.Values.Roughness = root["Roughness"].as<float>();
					out.Overridden.Set(MaterialField::Roughness);
				}
				if (root["Emissive"])
				{
					out.Values.Emissive = ReadVec3(root["Emissive"], out.Values.Emissive, "Emissive", &warning);
					out.Overridden.Set(MaterialField::Emissive);
				}
				if (root["AlbedoTexture"])
				{
					out.Values.AlbedoTexture = root["AlbedoTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::AlbedoTexture);
				}
				if (root["NormalTexture"])
				{
					out.Values.NormalTexture = root["NormalTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::NormalTexture);
				}
				if (root["MetallicRoughnessTexture"])
				{
					out.Values.MetallicRoughnessTexture = root["MetallicRoughnessTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::MetallicRoughnessTexture);
				}
				if (root["OcclusionTexture"])
				{
					out.Values.OcclusionTexture = root["OcclusionTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::OcclusionTexture);
				}
				if (root["EmissiveTexture"])
				{
					out.Values.EmissiveTexture = root["EmissiveTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::EmissiveTexture);
				}
				if (root["HeightTexture"])
				{
					out.Values.HeightTexture = root["HeightTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::HeightTexture);
				}
				if (root["OcclusionStrength"])
				{
					out.Values.OcclusionStrength = root["OcclusionStrength"].as<float>();
					out.Overridden.Set(MaterialField::OcclusionStrength);
				}
				if (root["AlphaCutoff"])
				{
					out.Values.AlphaCutoff = root["AlphaCutoff"].as<float>();
					out.Overridden.Set(MaterialField::AlphaCutoff);
				}
				if (root["HeightScale"])
				{
					out.Values.HeightScale = root["HeightScale"].as<float>();
					out.Overridden.Set(MaterialField::HeightScale);
				}
				if (root["Subsurface"])
				{
					out.Values.Subsurface = root["Subsurface"].as<float>();
					out.Overridden.Set(MaterialField::Subsurface);
				}
				if (root["SubsurfaceColor"])
				{
					out.Values.SubsurfaceColor = ReadVec3(root["SubsurfaceColor"], out.Values.SubsurfaceColor, "SubsurfaceColor", &warning);
					out.Overridden.Set(MaterialField::SubsurfaceColor);
				}
				if (root["Anisotropy"])
				{
					out.Values.Anisotropy = root["Anisotropy"].as<float>();
					out.Overridden.Set(MaterialField::Anisotropy);
				}
				if (root["Sheen"])
				{
					out.Values.Sheen = root["Sheen"].as<float>();
					out.Overridden.Set(MaterialField::Sheen);
				}
				if (root["ClearCoat"])
				{
					out.Values.ClearCoat = root["ClearCoat"].as<float>();
					out.Overridden.Set(MaterialField::ClearCoat);
				}
				if (root["ClearCoatRoughness"])
				{
					out.Values.ClearCoatRoughness = root["ClearCoatRoughness"].as<float>();
					out.Overridden.Set(MaterialField::ClearCoatRoughness);
				}
				if (root["SssScatterRadius"])
				{
					out.Values.SssScatterRadius = root["SssScatterRadius"].as<float>();
					out.Overridden.Set(MaterialField::SssScatterRadius);
				}
				if (root["IrisRefractionDepth"])
				{
					out.Values.IrisRefractionDepth = root["IrisRefractionDepth"].as<float>();
					out.Overridden.Set(MaterialField::IrisRefractionDepth);
				}
				if (root["IrisLimbusDarkening"])
				{
					out.Values.IrisLimbusDarkening = root["IrisLimbusDarkening"].as<float>();
					out.Overridden.Set(MaterialField::IrisLimbusDarkening);
				}
				if (root["WrinkleNormalTexture"])
				{
					out.Values.WrinkleNormalTexture = root["WrinkleNormalTexture"].as<std::string>();
					out.Overridden.Set(MaterialField::WrinkleNormalTexture);
				}
				if (root["WrinkleStrength"])
				{
					out.Values.WrinkleStrength = root["WrinkleStrength"].as<float>();
					out.Overridden.Set(MaterialField::WrinkleStrength);
				}
				if (root["ShadingModel"])
				{
					const std::string sm = root["ShadingModel"].as<std::string>();
					if (sm == "DefaultLit" || sm == "Default") out.Values.ShadingModel = MaterialShadingModel::DefaultLit;
					else if (sm == "SubsurfaceSkin" || sm == "Skin") out.Values.ShadingModel = MaterialShadingModel::SubsurfaceSkin;
					else if (sm == "Eye") out.Values.ShadingModel = MaterialShadingModel::Eye;
					else if (sm == "Hair") out.Values.ShadingModel = MaterialShadingModel::Hair;
					else if (sm == "Unlit") out.Values.ShadingModel = MaterialShadingModel::Unlit;
					else
					{
						if (!warning.empty()) warning.append("; ");
						warning.append("ShadingModel '").append(sm).append("' is unknown; using DefaultLit");
						out.Values.ShadingModel = MaterialShadingModel::DefaultLit;
					}
					out.Overridden.Set(MaterialField::ShadingModel);
				}
				if (root["BlendMode"])
				{
					const std::string mode = root["BlendMode"].as<std::string>();
					if (mode == "Opaque") out.Values.BlendMode = MaterialBlendMode::Opaque;
					else if (mode == "Transparent") out.Values.BlendMode = MaterialBlendMode::Transparent;
					else if (mode == "Masked" || mode == "Mask") out.Values.BlendMode = MaterialBlendMode::Masked;
					else if (mode == "Additive" || mode == "Add") out.Values.BlendMode = MaterialBlendMode::Additive;
					else
					{
						if (!warning.empty()) warning.append("; ");
						warning.append("BlendMode '").append(mode).append("' is unknown; using Opaque");
						out.Values.BlendMode = MaterialBlendMode::Opaque;
					}
					out.Overridden.Set(MaterialField::BlendMode);
				}
				if (root["DoubleSided"])
				{
					out.Values.DoubleSided = root["DoubleSided"].as<bool>();
					out.Overridden.Set(MaterialField::DoubleSided);
				}
			}
			catch (const YAML::Exception& exception)
			{
				result.Error = std::string("Field type error: ") + exception.what();
				if (error) *error = result.Error;
				return result;
			}

			ClampWarn(out.Values.Metallic, 0.0f, 1.0f, "Metallic", &warning);
			ClampWarn(out.Values.Roughness, 0.02f, 1.0f, "Roughness", &warning);
			ClampWarn(out.Values.OcclusionStrength, 0.0f, 1.0f, "OcclusionStrength", &warning);
			ClampWarn(out.Values.AlphaCutoff, 0.0f, 1.0f, "AlphaCutoff", &warning);
			ClampWarn(out.Values.HeightScale, 0.0f, 0.25f, "HeightScale", &warning);
			ClampWarn(out.Values.Subsurface, 0.0f, 1.0f, "Subsurface", &warning);
			ClampWarn(out.Values.Anisotropy, -0.95f, 0.95f, "Anisotropy", &warning);
			ClampWarn(out.Values.Sheen, 0.0f, 1.0f, "Sheen", &warning);
			ClampWarn(out.Values.ClearCoat, 0.0f, 1.0f, "ClearCoat", &warning);
			ClampWarn(out.Values.ClearCoatRoughness, 0.04f, 1.0f, "ClearCoatRoughness", &warning);
			ClampWarn(out.Values.SssScatterRadius, 0.02f, 1.0f, "SssScatterRadius", &warning);
			ClampWarn(out.Values.IrisRefractionDepth, 0.0f, 0.5f, "IrisRefractionDepth", &warning);
			ClampWarn(out.Values.IrisLimbusDarkening, 0.0f, 1.0f, "IrisLimbusDarkening", &warning);
			ClampWarn(out.Values.WrinkleStrength, 0.0f, 2.0f, "WrinkleStrength", &warning);
			for (int i = 0; i < 3; ++i)
			{
				if (out.Values.BaseColor[i] < 0.0f || out.Values.BaseColor[i] > 1.0f)
					out.Values.BaseColor[i] = std::clamp(out.Values.BaseColor[i], 0.0f, 1.0f);
				if (out.Values.Emissive[i] < 0.0f)
					out.Values.Emissive[i] = 0.0f;
				out.Values.SubsurfaceColor[i] = std::clamp(out.Values.SubsurfaceColor[i], 0.0f, 1.0f);
			}
			out.Values.BaseColor.w = std::clamp(out.Values.BaseColor.w, 0.0f, 1.0f);

			result.Success = true;
			result.Error = warning;
			if (error) *error = warning;
			return result;
		}

		MaterialLoadResult ParseDocument(const std::string& text, MaterialDocument& out, std::string* error)
		{
			return ParseLayer(text, out, error, false);
		}

		MaterialLoadResult ParsePatch(const std::string& text, MaterialDocument& out, std::string* error)
		{
			return ParseLayer(text, out, error, true);
		}

		MaterialDesc MergeDocument(const MaterialDocument& document, const MaterialDesc* parentDesc)
		{
			MaterialDesc merged = parentDesc ? *parentDesc : DefaultMaterialDesc();
			for (uint8_t index = 0; index < static_cast<uint8_t>(MaterialField::Count); ++index)
			{
				const MaterialField field = static_cast<MaterialField>(index);
				if (document.Overridden.Has(field))
					AssignField(merged, document.Values, field);
			}
			if (document.HasShader)
				merged.ShaderPath = document.Values.ShaderPath;
			return merged;
		}


		MaterialLoadResult Parse(const std::string& text, MaterialDesc& out, std::string* error)
		{
			MaterialDocument document;
			std::string parseError;
			const MaterialLoadResult parsed = ParseDocument(text, document, &parseError);
			if (!parsed.Success)
			{
				out = MaterialDesc {};
				if (error) *error = parsed.Error;
				return parsed;
			}

			out = MergeDocument(document, nullptr);

			MaterialLoadResult result = parsed;
			if (!document.ParentPath.empty())
			{
				if (!result.Error.empty()) result.Error.append("; ");
				result.Error.append("Parent '").append(document.ParentPath)
					.append("' was not parsed (plain-text parsing merges engine defaults only; use MaterialLibrary::Load for inheritance)");
			}
			if (error) *error = result.Error;
			return result;
		}

		std::string SerializeDocument(const MaterialDocument& document,
			const std::vector<MaterialParamDecl>* paramDecls)
		{
			WLD_CORE_ASSERT(document.Identity.IsValid(),
				"MaterialIO::SerializeDocument requires an assigned AssetId");
			std::ostringstream out;
			out << "# WorldEngine material asset. Colors are in sRGB space.\n";
			out << "FormatVersion: " << kMaterialFormatVersion << "\n";
			out << "AssetId: " << FormatAssetId(document.Identity) << "\n";
			if (!document.ParentPath.empty())
				out << "Parent: " << FormatLogicalPath(document.ParentPath) << "\n";
			if (document.HasShader)
				out << "Shader: " << FormatLogicalPath(document.Values.ShaderPath) << "\n";
			if (document.Overridden.Has(MaterialField::Name))
				out << "Name: " << Quote(document.Values.Name) << "\n";
			if (document.Overridden.Has(MaterialField::BaseColor))
				out << "BaseColor: " << FormatVec(document.Values.BaseColor) << "\n";
			if (document.Overridden.Has(MaterialField::Metallic))
				out << "Metallic: " << FormatFloat(document.Values.Metallic) << "\n";
			if (document.Overridden.Has(MaterialField::Roughness))
				out << "Roughness: " << FormatFloat(document.Values.Roughness) << "\n";
			if (document.Overridden.Has(MaterialField::Emissive))
				out << "Emissive: " << FormatVec(document.Values.Emissive) << "\n";
			if (document.Overridden.Has(MaterialField::AlbedoTexture))
				out << "AlbedoTexture: " << Quote(document.Values.AlbedoTexture) << "\n";
			if (document.Overridden.Has(MaterialField::NormalTexture))
				out << "NormalTexture: " << Quote(document.Values.NormalTexture) << "\n";
			if (document.Overridden.Has(MaterialField::MetallicRoughnessTexture))
				out << "MetallicRoughnessTexture: " << Quote(document.Values.MetallicRoughnessTexture) << "\n";
			if (document.Overridden.Has(MaterialField::OcclusionTexture))
				out << "OcclusionTexture: " << Quote(document.Values.OcclusionTexture) << "\n";
			if (document.Overridden.Has(MaterialField::EmissiveTexture))
				out << "EmissiveTexture: " << Quote(document.Values.EmissiveTexture) << "\n";
			if (document.Overridden.Has(MaterialField::HeightTexture))
				out << "HeightTexture: " << Quote(document.Values.HeightTexture) << "\n";
			if (document.Overridden.Has(MaterialField::OcclusionStrength))
				out << "OcclusionStrength: " << FormatFloat(document.Values.OcclusionStrength) << "\n";
			if (document.Overridden.Has(MaterialField::AlphaCutoff))
				out << "AlphaCutoff: " << FormatFloat(document.Values.AlphaCutoff) << "\n";
			if (document.Overridden.Has(MaterialField::HeightScale))
				out << "HeightScale: " << FormatFloat(document.Values.HeightScale) << "\n";
			if (document.Overridden.Has(MaterialField::Subsurface))
				out << "Subsurface: " << FormatFloat(document.Values.Subsurface) << "\n";
			if (document.Overridden.Has(MaterialField::SubsurfaceColor))
				out << "SubsurfaceColor: " << FormatVec(document.Values.SubsurfaceColor) << "\n";
			if (document.Overridden.Has(MaterialField::Anisotropy))
				out << "Anisotropy: " << FormatFloat(document.Values.Anisotropy) << "\n";
			if (document.Overridden.Has(MaterialField::Sheen))
				out << "Sheen: " << FormatFloat(document.Values.Sheen) << "\n";
			if (document.Overridden.Has(MaterialField::ClearCoat))
				out << "ClearCoat: " << FormatFloat(document.Values.ClearCoat) << "\n";
			if (document.Overridden.Has(MaterialField::ClearCoatRoughness))
				out << "ClearCoatRoughness: " << FormatFloat(document.Values.ClearCoatRoughness) << "\n";
			if (document.Overridden.Has(MaterialField::SssScatterRadius))
				out << "SssScatterRadius: " << FormatFloat(document.Values.SssScatterRadius) << "\n";
			if (document.Overridden.Has(MaterialField::IrisRefractionDepth))
				out << "IrisRefractionDepth: " << FormatFloat(document.Values.IrisRefractionDepth) << "\n";
			if (document.Overridden.Has(MaterialField::IrisLimbusDarkening))
				out << "IrisLimbusDarkening: " << FormatFloat(document.Values.IrisLimbusDarkening) << "\n";
			if (document.Overridden.Has(MaterialField::WrinkleNormalTexture))
				out << "WrinkleNormalTexture: " << Quote(document.Values.WrinkleNormalTexture) << "\n";
			if (document.Overridden.Has(MaterialField::WrinkleStrength))
				out << "WrinkleStrength: " << FormatFloat(document.Values.WrinkleStrength) << "\n";
			if (document.Overridden.Has(MaterialField::ShadingModel))
				out << "ShadingModel: " << ShadingModelName(document.Values.ShadingModel) << "\n";
			if (document.Overridden.Has(MaterialField::BlendMode))
				out << "BlendMode: " << BlendModeName(document.Values.BlendMode) << "\n";
			if (document.Overridden.Has(MaterialField::DoubleSided))
				out << "DoubleSided: " << (document.Values.DoubleSided ? "true" : "false") << "\n";
			if (!document.Params.empty())
			{
				out << "Params:\n";
				for (const MaterialParamOverride& entry : document.Params)
				{
					const auto binding = document.ParamBindings.find(entry.Name);
					const auto* decl = paramDecls ? FindParamDecl(*paramDecls, entry.Name) : nullptr;
					const bool changed = binding != document.ParamBindings.end() && decl
						&& (binding->second.Type != decl->Type || binding->second.ShaderPath != document.Values.ShaderPath);
					out << "  " << entry.Name << ": "
						<< (changed ? Quote(entry.Value) : FormatParamValueText(entry.Name, entry.Value, paramDecls)) << "\n";
				}
				bool header = false;
				for (const auto& entry : document.Params)
				{
					const auto found = document.ParamBindings.find(entry.Name);
					if (found == document.ParamBindings.end()) continue;
					if (!header) out << "ParamBindings:\n";
					header = true;
					out << "  " << entry.Name << ": { ShaderPath: " << Quote(found->second.ShaderPath)
						<< ", Type: " << ParamTypeName(found->second.Type) << " }\n";
				}
			}
			return out.str();
		}

		std::string Serialize(const MaterialDesc& desc, AssetId identity)
		{
			MaterialDocument document;
			document.Identity = identity;
			document.Values = desc;
			document.Overridden = MaterialFieldSet::Everything();
			document.HasShader = !desc.ShaderPath.empty();
			return SerializeDocument(document);
		}

		bool EquivalentForSave(const MaterialDesc& actual, const MaterialDesc& expected, float tolerance)
		{
			const float limit = tolerance > 0.0f ? tolerance : 0.0f;
			const auto closeEnough = [limit](float a, float b) { return std::fabs(a - b) <= limit; };
			const auto nearVec4 = [&closeEnough](const glm::vec4& a, const glm::vec4& b)
			{
				return closeEnough(a.x, b.x) && closeEnough(a.y, b.y)
					&& closeEnough(a.z, b.z) && closeEnough(a.w, b.w);
			};
			const auto nearVec3 = [&closeEnough](const glm::vec3& a, const glm::vec3& b)
			{
				return closeEnough(a.x, b.x) && closeEnough(a.y, b.y) && closeEnough(a.z, b.z);
			};
			return actual.Name == expected.Name
				&& nearVec4(actual.BaseColor, expected.BaseColor)
				&& closeEnough(actual.Metallic, expected.Metallic)
				&& closeEnough(actual.Roughness, expected.Roughness)
				&& nearVec3(actual.Emissive, expected.Emissive)
				&& actual.AlbedoTexture == expected.AlbedoTexture
				&& actual.NormalTexture == expected.NormalTexture
				&& actual.MetallicRoughnessTexture == expected.MetallicRoughnessTexture
				&& actual.OcclusionTexture == expected.OcclusionTexture
				&& actual.EmissiveTexture == expected.EmissiveTexture
				&& actual.HeightTexture == expected.HeightTexture
				&& closeEnough(actual.OcclusionStrength, expected.OcclusionStrength)
				&& closeEnough(actual.AlphaCutoff, expected.AlphaCutoff)
				&& closeEnough(actual.HeightScale, expected.HeightScale)
				&& closeEnough(actual.Subsurface, expected.Subsurface)
				&& nearVec3(actual.SubsurfaceColor, expected.SubsurfaceColor)
				&& closeEnough(actual.Anisotropy, expected.Anisotropy)
				&& closeEnough(actual.Sheen, expected.Sheen)
				&& closeEnough(actual.ClearCoat, expected.ClearCoat)
				&& closeEnough(actual.ClearCoatRoughness, expected.ClearCoatRoughness)
				&& closeEnough(actual.SssScatterRadius, expected.SssScatterRadius)
				&& closeEnough(actual.IrisRefractionDepth, expected.IrisRefractionDepth)
				&& closeEnough(actual.IrisLimbusDarkening, expected.IrisLimbusDarkening)
				&& actual.WrinkleNormalTexture == expected.WrinkleNormalTexture
				&& closeEnough(actual.WrinkleStrength, expected.WrinkleStrength)
				&& actual.ShadingModel == expected.ShadingModel
				&& actual.BlendMode == expected.BlendMode
				&& actual.DoubleSided == expected.DoubleSided;
		}

		namespace
		{
			std::filesystem::path ResolveOnDisk(const std::string& path, bool forWrite)
			{
				std::error_code ec;
				std::string norm = path;
				for (char& ch : norm)
				{
					if (ch == '\\')
						ch = '/';
				}
				std::string engineSubpath;
				if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
					engineSubpath = norm.substr(15);
				else if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
					engineSubpath = norm.substr(7);

				if (!engineSubpath.empty())
				{
					const std::filesystem::path engCand = World::Paths::EngineContentRoot() / engineSubpath;
					if (forWrite || std::filesystem::exists(engCand, ec))
						return engCand;
					return {};
				}
				if (forWrite)
					return World::Paths::AssetRoot() / path;

				const std::filesystem::path candidate = World::Paths::AssetRoot() / path;
				if (std::filesystem::exists(candidate, ec))
					return candidate;
				if (!World::Paths::EngineContentRoot().empty())
				{
					const std::filesystem::path engFallback = World::Paths::EngineContentRoot() / norm;
					if (std::filesystem::exists(engFallback, ec))
						return engFallback;
				}
				return {};
			}
		}

		bool ReadFileText(const std::string& path, std::string& out)
		{
			out.clear();
			if (path.empty())
				return false;

			if (Application::HasInstance())
			{
				std::error_code vfsError;
				std::vector<uint8_t> bytes;
				auto& vfs = Application::Get().GetContext().Vfs();
				if (vfs.Read(path, bytes, vfsError) && !bytes.empty())
				{
					out.assign(bytes.begin(), bytes.end());
					return true;
				}
				std::string norm = path;
				for (char& ch : norm)
				{
					if (ch == '\\')
						ch = '/';
				}
				const bool hasEnginePrefix = norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0
					|| norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0;
				if (!hasEnginePrefix)
				{
					bytes.clear();
					if (vfs.Read("engine/" + norm, bytes, vfsError) && !bytes.empty())
					{
						out.assign(bytes.begin(), bytes.end());
						return true;
					}
				}
			}

			const std::filesystem::path candidate = ResolveOnDisk(path, /*forWrite*/ false);
			std::ifstream file(candidate, std::ios::binary);
			if (!file)
				return false;
			std::ostringstream buffer;
			buffer << file.rdbuf();
			out = buffer.str();
			return !out.empty();
		}

		bool WriteFileText(const std::string& path, const std::string& text, std::string* error)
		{
			if (path.empty())
			{
				if (error) *error = "Path is empty";
				return false;
			}
			std::error_code ec;
			const std::filesystem::path target = ResolveOnDisk(path, /*forWrite*/ true);
			std::filesystem::create_directories(target.parent_path(), ec);
			const std::filesystem::path temporary = target.string() + ".tmp";
			{
				std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
				if (!file)
				{
					if (error) *error = "Cannot write " + temporary.string();
					return false;
				}
				file << text;
				file.close();
				if (!file)
				{
					if (error) *error = "Incomplete write " + temporary.string();
					std::filesystem::remove(temporary, ec);
					return false;
				}
			}
			std::filesystem::rename(temporary, target, ec);
			if (ec)
			{
				if (error) *error = "Cannot replace " + target.string() + ": " + ec.message();
				std::filesystem::remove(temporary, ec);
				return false;
			}
			return true;
		}
	}
}
