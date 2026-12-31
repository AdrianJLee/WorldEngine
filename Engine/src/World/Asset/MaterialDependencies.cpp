#include "wldpch.h"
#include "World/Asset/MaterialDependencies.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/Vfs/Vfs.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureCompiler.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		std::string Extension(const fs::path& file)
		{
			auto ext = file.extension().u8string();
			for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return ext;
		}

		bool TexturePath(const std::string& path)
		{
			const auto ext = Extension(fs::u8path(path));
			return ext == ".wtex" || ext == ".wtexc" || TextureCompiler::IsTextureSourceExtension(ext);
		}

		struct References
		{
			std::set<std::string> Paths;

			void Add(const std::string& value)
			{
				if (value.empty()) return;
				Vfs::Path logical;
				std::error_code ec;
				if (value.find_first_of(":\r\n\t") != std::string::npos || value.find('\0') != std::string::npos ||
					!Vfs::Normalize(value, logical, ec) || logical.empty())
					throw std::runtime_error("Invalid material dependency: " + value);
				Paths.insert(std::move(logical));
			}

			void Document(const MaterialDocument& doc)
			{
				Add(doc.ParentPath);
				const auto& d = doc.Values;
				Add(d.ShaderPath);
				Add(d.AlbedoTexture);
				Add(d.NormalTexture);
				Add(d.MetallicRoughnessTexture);
				Add(d.OcclusionTexture);
				Add(d.EmissiveTexture);
				Add(d.HeightTexture);
				Add(d.WrinkleNormalTexture);
				for (const auto& param : doc.Params)
				{
					const auto binding = doc.ParamBindings.find(param.Name);
					// Before v4, parameter values carry no type. Non-texture
					// parameters can only be numeric tuples, integers or booleans.
					if (binding != doc.ParamBindings.end() ? IsTextureParamType(binding->second.Type) : TexturePath(param.Value))
						Add(param.Value);
				}
			}

			void Slots(const YAML::Node& records)
			{
				if (!records || records.IsNull()) return;
				if (!records.IsSequence()) throw std::runtime_error("Expected material slot records");
				for (const auto& item : records)
				{
					if (item["Remove"].as<bool>(false)) continue;
					for (const auto key : { "ModelPath", "SlotPath", "MaterialPath" })
						Add(item[key].as<std::string>(""));
					if (const auto fields = item["Fields"])
						for (const auto field : { MaterialField::AlbedoTexture, MaterialField::NormalTexture,
							MaterialField::MetallicRoughnessTexture, MaterialField::OcclusionTexture,
							MaterialField::EmissiveTexture, MaterialField::HeightTexture, MaterialField::WrinkleNormalTexture })
							Add(fields[MaterialIO::FieldKey(field)].as<std::string>(""));
					if (const auto params = item["Params"])
						for (const auto& pair : params)
						{
							const auto& param = pair.second;
							const auto type = param["Type"].as<std::string>("");
							const auto value = param["Value"].as<std::string>("");
							ParamType parsed;
							if (type.empty() ? TexturePath(value) : ParseParamTypeName(type, &parsed) && IsTextureParamType(parsed))
								Add(value);
						}
				}
			}

			void Components(const YAML::Node& entity)
			{
				if (!entity.IsMap()) throw std::runtime_error("Expected entity component mapping");
				for (const auto& component : entity)
				{
					const auto key = component.first.as<std::string>();
					const auto& fields = component.second;
					if (!fields.IsMap()) continue;
					if (key == "World::MaterialSlotOverridesComponent")
					{
						Slots(fields["Records"]);
						continue;
					}
					if (key.compare(0, 7, "World::") != 0) continue;
					for (const auto& field : fields)
					{
						if (!field.second.IsScalar()) continue;
						const auto name = field.first.as<std::string>();
						const auto value = field.second.Scalar();
						const auto ext = Extension(fs::u8path(value));
						if ((ext == ".wmat" && (name == "Material" || name == "DecalMaterial" || name == "SplineMeshAsset"))
							|| (ext == ".wmodel" && (name == "Mesh" || name == "MeshSource" || name == "ProxyMesh"
								|| name == "CustomMeshOverride" || name == "SplineMeshAsset"))
							|| (name == "DecalMaterial" && TexturePath(value)))
							Add(value);
					}
				}
			}

			void Prefab(const YAML::Node& block)
			{
				if (!block || !block.IsMap()) return;
				Add(block["Path"].as<std::string>(""));
				if (const auto overrides = block["PropertyOverrides"])
					for (const auto& item : overrides) Components(item.second);
			}

			void EntityNode(const YAML::Node& node)
			{
				Components(node);
				Prefab(node["Prefab"]);
			}
		};
	}

	bool MaterialDependencies::Supports(const fs::path& file)
	{
		const auto ext = Extension(file);
		return ext == ".wlevel" || ext == ".entity" || ext == ".wprefab" ||
			ext == ".wmodel" || ext == ".wmat" || ext == ".slang";
	}

	bool MaterialDependencies::Parse(const fs::path& file, std::string_view bytes,
		std::vector<std::string>& paths, std::string& error)
	{
		paths.clear();
		error.clear();
		try
		{
			const auto ext = Extension(file);
			References refs;
			if (ext == ".wmodel")
			{
				Asset::WModelData model;
				if (!Asset::WModelIO::ParseMetadata(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), model, &error))
					return false;
				for (const auto& slot : model.MaterialSlots)
					if (Extension(fs::u8path(slot)) == ".wmat") refs.Add(slot);
			}
			else if (ext == ".wmat")
			{
				MaterialDocument doc;
				if (!MaterialIO::ParseDocument(std::string(bytes), doc, &error).Success) return false;
				refs.Document(doc);
			}
			else if (ext == ".slang")
			{
				std::vector<MaterialParamDecl> declarations;
				if (!ParseMaterialParams(std::string(bytes), &declarations, &error)) return false;
				for (const auto& decl : declarations)
					if (IsTextureParamType(decl.Type)) refs.Add(decl.Default);
			}
			else if (Supports(file))
			{
				const YAML::Node root = YAML::Load(std::string(bytes));
				if (!root.IsMap()) throw std::runtime_error("Expected a YAML mapping");
				if (const auto entity = root["Entity"]) refs.EntityNode(entity);
				if (const auto entities = root["Entities"])
					for (const auto& node : entities) refs.EntityNode(node);
				if (const auto instances = root["PrefabInstances"])
					for (const auto& block : instances) refs.Prefab(block);
			}
			else throw std::runtime_error("Unsupported material dependency format: " + ext);
			paths.assign(refs.Paths.begin(), refs.Paths.end());
			return true;
		}
		catch (const std::exception& e)
		{
			error = e.what();
			return false;
		}
	}

	bool ReadMaterialDependencies(const fs::path& file, std::vector<std::string>& paths, std::string& error)
	{
		std::ifstream input(file, std::ios::binary);
		std::string bytes(std::istreambuf_iterator<char>(input), {});
		if (!input || input.bad())
		{
			paths.clear();
			error = "Cannot read material dependencies: " + file.u8string();
			return false;
		}
		return MaterialDependencies::Parse(file, bytes, paths, error);
	}
}
