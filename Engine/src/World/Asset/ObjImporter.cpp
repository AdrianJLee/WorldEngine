#include "wldpch.h"
#include "World/Asset/ObjImporter.h"

#include "World/Asset/WModelIO.h"
#include "World/Core/AssetId.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace World::Asset
{
	namespace
	{
		uint64_t Fnv1a64Text(const std::string& text)
		{
			uint64_t h = 1469598103934665603ull;
			for (char c : text)
			{
				h ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
				h *= 1099511628211ull;
			}
			return h == 0ull ? 1ull : h;
		}

		std::string TrimStr(const std::string& s)
		{
			size_t b = 0;
			while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
			size_t e = s.size();
			while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
			return s.substr(b, e - b);
		}

		std::string SanitizeObjName(const std::string& raw, const std::string& fallback)
		{
			std::string out;
			for (char ch : raw)
			{
				const unsigned char uc = static_cast<unsigned char>(ch);
				out.push_back((std::isalnum(uc) || ch == '_' || ch == '-') ? ch : '_');
			}
			return out.empty() ? fallback : out;
		}

		struct ObjVertexKey
		{
			int32_t P = -1;
			int32_t T = -1;
			int32_t N = -1;
			bool operator==(const ObjVertexKey& o) const { return P == o.P && T == o.T && N == o.N; }
		};

		struct ObjVertexKeyHash
		{
			size_t operator()(const ObjVertexKey& k) const
			{
				size_t h = static_cast<size_t>(k.P) * 73856093u;
				h ^= static_cast<size_t>(k.T) * 19349663u;
				h ^= static_cast<size_t>(k.N) * 83492791u;
				return h;
			}
		};

		int32_t ResolveObjIndex(int32_t idx, size_t arraySize)
		{
			if (idx > 0) return idx - 1;
			if (idx < 0) return static_cast<int32_t>(arraySize) + idx;
			return -1;
		}

		void ParseMtlFile(const std::filesystem::path& mtlPath,
			std::unordered_map<std::string, MaterialDesc>& outMaterials)
		{
			std::ifstream file(mtlPath);
			if (!file.is_open()) return;
			std::string line;
			MaterialDesc* current = nullptr;
			while (std::getline(file, line))
			{
				line = TrimStr(line);
				if (line.empty() || line[0] == '#') continue;
				std::istringstream iss(line);
				std::string cmd;
				iss >> cmd;
				if (cmd == "newmtl")
				{
					std::string name;
					std::getline(iss, name);
					name = TrimStr(name);
					if (name.empty()) continue;
					auto& mat = outMaterials[name];
					mat = MaterialDesc{};
					mat.Name = name;
					current = &mat;
				}
				else if (!current)
				{
					continue;
				}
				else if (cmd == "Kd")
				{
					float r = 1.0f, g = 1.0f, b = 1.0f;
					if (iss >> r >> g >> b)
					{
						current->BaseColor.r = std::clamp(r, 0.0f, 1.0f);
						current->BaseColor.g = std::clamp(g, 0.0f, 1.0f);
						current->BaseColor.b = std::clamp(b, 0.0f, 1.0f);
					}
				}
				else if (cmd == "Ke")
				{
					float r = 0.0f, g = 0.0f, b = 0.0f;
					if (iss >> r >> g >> b)
						current->Emissive = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
				}
				else if (cmd == "Ns")
				{
					float ns = 32.0f;
					if (iss >> ns)
					{
						// Phong exponent -> approximate GGX perceptual roughness
						const float r = std::sqrt(2.0f / (std::max(ns, 1.0f) + 2.0f));
						current->Roughness = std::clamp(r, 0.04f, 1.0f);
					}
				}
				else if (cmd == "Pr")
				{
					float pr = 0.5f;
					if (iss >> pr) current->Roughness = std::clamp(pr, 0.04f, 1.0f);
				}
				else if (cmd == "Pm")
				{
					float pm = 0.0f;
					if (iss >> pm) current->Metallic = std::clamp(pm, 0.0f, 1.0f);
				}
				else if (cmd == "d")
				{
					float d = 1.0f;
					if (iss >> d)
					{
						current->BaseColor.a = std::clamp(d, 0.0f, 1.0f);
						if (d < 0.999f) current->BlendMode = MaterialBlendMode::Transparent;
					}
				}
				else if (cmd == "Tr")
				{
					float tr = 0.0f;
					if (iss >> tr)
					{
						const float a = std::clamp(1.0f - tr, 0.0f, 1.0f);
						current->BaseColor.a = a;
						if (a < 0.999f) current->BlendMode = MaterialBlendMode::Transparent;
					}
				}
				else if (cmd == "map_Kd" || cmd == "map_Bump" || cmd == "bump" || cmd == "norm" || cmd == "map_Ke")
				{
					std::string tex;
					std::getline(iss, tex);
					tex = TrimStr(tex);
					if (!tex.empty())
					{
						std::replace(tex.begin(), tex.end(), '\\', '/');
						if (cmd == "map_Kd") current->AlbedoTexture = tex;
						else if (cmd == "map_Ke") current->EmissiveTexture = tex;
						else current->NormalTexture = tex;
					}
				}
			}
		}
	}

	bool ObjImporter::ImportAsBytes(const std::string& sourcePath,
		const ModelImportSettings& settings, GltfImportMetadata& metadata,
		GltfImportBytesResult* result, std::string* error)
	{
		const auto fail = [&](const std::string& msg) -> bool
		{
			if (error) *error = msg;
			return false;
		};
		if (!result) return fail("ObjImporter: result pointer is null");
		*result = GltfImportBytesResult{};

		std::ifstream file(sourcePath);
		if (!file.is_open())
			return fail("OBJ import failed: cannot open '" + sourcePath + "'");

		std::vector<glm::vec3> positions;
		std::vector<glm::vec2> texCoords;
		std::vector<glm::vec3> normals;
		std::unordered_map<std::string, MaterialDesc> mtlDefs;

		struct RawSubmesh
		{
			std::string MaterialName;
			std::vector<ObjVertexKey> Corners;
		};
		std::vector<RawSubmesh> rawSubmeshes;
		std::unordered_map<std::string, size_t> matToSubmesh;
		size_t activeSubmesh = 0;

		auto selectMaterial = [&](const std::string& matName)
		{
			const auto it = matToSubmesh.find(matName);
			if (it != matToSubmesh.end())
			{
				activeSubmesh = it->second;
				return;
			}
			activeSubmesh = rawSubmeshes.size();
			matToSubmesh[matName] = activeSubmesh;
			rawSubmeshes.push_back({ matName, {} });
		};
		selectMaterial("");

		const std::filesystem::path srcFs(sourcePath);
		const std::filesystem::path srcDir = srcFs.parent_path();

		std::string line;
		uint64_t hash = 1469598103934665603ull;
		while (std::getline(file, line))
		{
			for (char c : line) { hash ^= static_cast<unsigned char>(c); hash *= 1099511628211ull; }
			line = TrimStr(line);
			if (line.empty() || line[0] == '#') continue;

			std::istringstream iss(line);
			std::string cmd;
			iss >> cmd;
			if (cmd == "v")
			{
				glm::vec3 p(0.0f);
				if (iss >> p.x >> p.y >> p.z) positions.push_back(p);
			}
			else if (cmd == "vt")
			{
				glm::vec2 uv(0.0f);
				if (iss >> uv.x >> uv.y) texCoords.push_back({ uv.x, 1.0f - uv.y });
			}
			else if (cmd == "vn")
			{
				glm::vec3 n(0.0f, 1.0f, 0.0f);
				if (iss >> n.x >> n.y >> n.z) normals.push_back(n);
			}
			else if (cmd == "mtllib")
			{
				std::string mtlRel;
				std::getline(iss, mtlRel);
				mtlRel = TrimStr(mtlRel);
				if (!mtlRel.empty())
					ParseMtlFile(srcDir / mtlRel, mtlDefs);
			}
			else if (cmd == "usemtl")
			{
				std::string mName;
				std::getline(iss, mName);
				selectMaterial(TrimStr(mName));
			}
			else if (cmd == "f")
			{
				std::vector<ObjVertexKey> poly;
				std::string tok;
				while (iss >> tok)
				{
					ObjVertexKey key;
					const size_t s1 = tok.find('/');
					if (s1 == std::string::npos)
					{
						key.P = ResolveObjIndex(std::atoi(tok.c_str()), positions.size());
					}
					else
					{
						key.P = ResolveObjIndex(std::atoi(tok.substr(0, s1).c_str()), positions.size());
						const size_t s2 = tok.find('/', s1 + 1);
						if (s2 == std::string::npos)
						{
							const std::string tStr = tok.substr(s1 + 1);
							if (!tStr.empty()) key.T = ResolveObjIndex(std::atoi(tStr.c_str()), texCoords.size());
						}
						else
						{
							const std::string tStr = tok.substr(s1 + 1, s2 - s1 - 1);
							const std::string nStr = tok.substr(s2 + 1);
							if (!tStr.empty()) key.T = ResolveObjIndex(std::atoi(tStr.c_str()), texCoords.size());
							if (!nStr.empty()) key.N = ResolveObjIndex(std::atoi(nStr.c_str()), normals.size());
						}
					}
					if (key.P >= 0 && static_cast<size_t>(key.P) < positions.size())
						poly.push_back(key);
				}
				if (poly.size() >= 3u)
				{
					auto& dst = rawSubmeshes[activeSubmesh].Corners;
					for (size_t i = 1u; i + 1u < poly.size(); ++i)
					{
						dst.push_back(poly[0]);
						dst.push_back(poly[i]);
						dst.push_back(poly[i + 1u]);
					}
				}
			}
		}

		if (positions.empty())
			return fail("OBJ import failed: no vertices in '" + sourcePath + "'");

		const std::string modelStem = SanitizeObjName(srcFs.stem().string(), "model");
		std::string modelDir = metadata.DestinationLogicalDir;
		std::replace(modelDir.begin(), modelDir.end(), '\\', '/');
		if (modelDir.empty()) modelDir = "models/";
		if (modelDir.back() != '/') modelDir.push_back('/');

		WModelData model;
		model.VertexLayoutId = WModelIO::kVertexLayoutStandard;
		model.Meta.Valid = true;
		model.Meta.SourceFingerprint = hash;
		model.Meta.ImporterVersion = metadata.ImporterVersion;
		model.Meta.SettingsHash = ModelImportSettings::Hash(settings);
		model.Meta.UpAxis = settings.UpAxis;
		model.Meta.Scale = settings.Scale;
		model.Meta.SourcePath = metadata.SourceLogicalPath;
		model.Meta.HasSettings = true;
		model.Meta.Settings = settings;
		const std::string logicalModelPath = metadata.LogicalModelPath.empty()
			? (modelDir + modelStem + ".wmodel") : metadata.LogicalModelPath;
		model.Meta.Identity = AssetId { Fnv1a64Text("asset:" + logicalModelPath) };

		glm::mat4 axisMat(1.0f);
		if (settings.UpAxis == 1u)
			axisMat = glm::rotate(axisMat, glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		const float scale = (std::isfinite(settings.Scale) && settings.Scale > 0.0f) ? settings.Scale : 1.0f;

		std::unordered_map<ObjVertexKey, uint32_t, ObjVertexKeyHash> dedup;
		bool anyMissingNormal = false;
		std::unordered_map<std::string, std::string> importedObjTextures;
		uint32_t objTextureCounter = 0;

		const auto importMtlTexture = [&](std::string& texPath, TextureUsage usage)
		{
			if (texPath.empty())
				return;
			if (!settings.ExportTextures)
			{
				texPath.clear();
				return;
			}
			std::string norm = texPath;
			std::replace(norm.begin(), norm.end(), '\\', '/');
			if (IsTextureAssetPath(norm))
			{
				texPath = norm;
				return;
			}
			std::string ext = std::filesystem::path(norm).extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (!TextureCompiler::IsTextureSourceExtension(ext))
				return;

			std::filesystem::path resolved(norm);
			if (resolved.is_relative())
				resolved = srcDir / resolved;
			std::error_code ec;
			if (!std::filesystem::is_regular_file(resolved, ec))
				return;

			const std::string cacheKey = resolved.lexically_normal().generic_string()
				+ "|" + std::to_string(static_cast<int>(usage));
			if (const auto found = importedObjTextures.find(cacheKey); found != importedObjTextures.end())
			{
				texPath = found->second;
				return;
			}

			std::ifstream imgFile(resolved, std::ios::binary | std::ios::ate);
			if (!imgFile.is_open())
				return;
			const std::streamoff size = imgFile.tellg();
			if (size <= 0)
				return;
			imgFile.seekg(0);
			std::vector<uint8_t> payload(static_cast<size_t>(size));
			if (!imgFile.read(reinterpret_cast<char*>(payload.data()), size))
				return;

			const std::string texStem = SanitizeObjName(resolved.stem().string(),
				"tex_" + std::to_string(objTextureCounter++));
			std::string targetLogical = modelDir + "textures/" + modelStem + "_" + texStem + ".wtex";
			for (const auto& kv : importedObjTextures)
			{
				if (kv.second == targetLogical)
				{
					targetLogical = modelDir + "textures/" + modelStem + "_" + texStem + "_"
						+ std::to_string(objTextureCounter++) + ".wtex";
					break;
				}
			}

			TextureImportSettings texSettings;
			texSettings.Usage = usage;
			texSettings.Identity = AssetId { Fnv1a64Text("asset:" + targetLogical) };
			std::vector<uint8_t> wtexBytes;
			std::string serErr;
			if (!SerializeTextureAssetBytes(texSettings, payload, wtexBytes, serErr, &texSettings.Identity))
				return;

			importedObjTextures.emplace(cacheKey, targetLogical);
			result->Outputs.push_back({ targetLogical, std::move(wtexBytes) });
			result->Summary.TexturePaths.push_back(targetLogical);
			texPath = targetLogical;
		};

		for (const RawSubmesh& rs : rawSubmeshes)
		{
			if (rs.Corners.empty()) continue;
			int32_t matSlot = -1;
			if (settings.ExportMaterials && !rs.MaterialName.empty())
			{
				const std::string matFile = modelDir + "materials/" + modelStem + "_"
					+ SanitizeObjName(rs.MaterialName, "mat") + ".wmat";
				matSlot = static_cast<int32_t>(model.MaterialSlots.size());
				model.MaterialSlots.push_back(matFile);

				MaterialDesc desc;
				if (const auto it = mtlDefs.find(rs.MaterialName); it != mtlDefs.end())
					desc = it->second;
				else
					desc.Name = rs.MaterialName;
				importMtlTexture(desc.AlbedoTexture, TextureUsage::Color);
				importMtlTexture(desc.EmissiveTexture, TextureUsage::Color);
				importMtlTexture(desc.NormalTexture, TextureUsage::Normal);
				const AssetId matId { Fnv1a64Text("asset:" + matFile) };
				const std::string yaml = MaterialIO::Serialize(desc, matId);
				result->Outputs.push_back({ matFile, std::vector<uint8_t>(yaml.begin(), yaml.end()) });
				result->Summary.MaterialPaths.push_back(matFile);
			}

			WModelSubmesh sub;
			sub.IndexOffset = static_cast<uint32_t>(model.Indices.size());
			sub.MaterialSlot = matSlot;
			glm::vec3 bMin(1e30f), bMax(-1e30f);

			for (const ObjVertexKey& key : rs.Corners)
			{
				auto it = dedup.find(key);
				uint32_t vi = 0;
				if (it != dedup.end())
				{
					vi = it->second;
				}
				else
				{
					WModelVertex v;
					v.Position = glm::vec3(axisMat * glm::vec4(positions[static_cast<size_t>(key.P)] * scale, 1.0f));
					if (key.N >= 0 && static_cast<size_t>(key.N) < normals.size())
					{
						const glm::vec3 rn = glm::vec3(axisMat * glm::vec4(normals[static_cast<size_t>(key.N)], 0.0f));
						v.Normal = glm::length(rn) > 1e-6f ? glm::normalize(rn) : glm::vec3(0.0f, 1.0f, 0.0f);
					}
					else
					{
						v.Normal = glm::vec3(0.0f);
						anyMissingNormal = true;
					}
					v.TexCoord = (key.T >= 0 && static_cast<size_t>(key.T) < texCoords.size())
						? texCoords[static_cast<size_t>(key.T)] : glm::vec2(0.0f);
					vi = static_cast<uint32_t>(model.Vertices.size());
					model.Vertices.push_back(v);
					dedup[key] = vi;
				}
				model.Indices.push_back(vi);
				bMin = glm::min(bMin, model.Vertices[vi].Position);
				bMax = glm::max(bMax, model.Vertices[vi].Position);
			}
			sub.IndexCount = static_cast<uint32_t>(model.Indices.size()) - sub.IndexOffset;
			sub.Bounds = { bMin, bMax };
			model.Submeshes.push_back(sub);
		}

		if (model.Vertices.empty() || model.Indices.empty())
			return fail("OBJ import failed: no triangulated faces in '" + sourcePath + "'");

		if (anyMissingNormal)
		{
			for (size_t i = 0; i + 2u < model.Indices.size(); i += 3u)
			{
				const uint32_t i0 = model.Indices[i], i1 = model.Indices[i + 1], i2 = model.Indices[i + 2];
				const glm::vec3 fn = glm::cross(
					model.Vertices[i1].Position - model.Vertices[i0].Position,
					model.Vertices[i2].Position - model.Vertices[i0].Position);
				if (glm::length(model.Vertices[i0].Normal) < 1e-5f) model.Vertices[i0].Normal += fn;
				if (glm::length(model.Vertices[i1].Normal) < 1e-5f) model.Vertices[i1].Normal += fn;
				if (glm::length(model.Vertices[i2].Normal) < 1e-5f) model.Vertices[i2].Normal += fn;
			}
			for (auto& v : model.Vertices)
			{
				const float l = glm::length(v.Normal);
				v.Normal = l > 1e-6f ? (v.Normal / l) : glm::vec3(0.0f, 1.0f, 0.0f);
			}
		}

		glm::vec3 minB(1e30f), maxB(-1e30f);
		for (const auto& v : model.Vertices) { minB = glm::min(minB, v.Position); maxB = glm::max(maxB, v.Position); }
		model.Bounds = { minB, maxB };
		model.Meshes.push_back({ 0u, static_cast<uint32_t>(model.Submeshes.size()), -1 });
		model.Nodes.push_back({ -1, 0, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), modelStem });

		WModelIO::ComputeTangents(model);
		std::vector<uint8_t> modelBytes = WModelIO::Serialize(model);

		result->Outputs.push_back({ logicalModelPath, std::move(modelBytes) });
		result->Summary.WModelPath = logicalModelPath;
		result->Summary.VertexCount = static_cast<uint32_t>(model.Vertices.size());
		result->Summary.IndexCount = static_cast<uint32_t>(model.Indices.size());
		result->Summary.MeshCount = 1u;
		result->Summary.SubmeshCount = static_cast<uint32_t>(model.Submeshes.size());
		result->Summary.NodeCount = 1u;
		result->Summary.MaterialSlotCount = static_cast<uint32_t>(model.MaterialSlots.size());
		result->Summary.SourceFingerprint = hash;
		result->Summary.UpAxis = settings.UpAxis;
		result->Metadata = metadata;
		if (error) error->clear();
		return true;
	}

	bool ObjImporter::ImportFile(const std::string& sourcePath, const std::string& outputRoot,
		const ModelImportSettings& settings, GltfImportResult* result, std::string* error,
		const std::string& destinationLogicalDir)
	{
		GltfImportMetadata meta;
		meta.ImporterVersion = 1u;
		meta.SettingsHash = ModelImportSettings::Hash(settings);
		meta.UpAxis = settings.UpAxis;
		meta.Scale = settings.Scale;
		meta.DestinationLogicalDir = destinationLogicalDir;
		meta.SourceLogicalPath = std::filesystem::path(sourcePath).filename().string();
		meta.ContentRootAbsolute = outputRoot;
		meta.Settings = settings;

		GltfImportBytesResult bytes;
		if (!ImportAsBytes(sourcePath, settings, meta, &bytes, error))
			return false;

		const std::filesystem::path root(outputRoot);
		for (const auto& out : bytes.Outputs)
		{
			const std::filesystem::path dst = root / out.LogicalPath;
			std::error_code ec;
			std::filesystem::create_directories(dst.parent_path(), ec);
			std::ofstream f(dst, std::ios::binary | std::ios::trunc);
			if (!f.is_open())
			{
				if (error) *error = "cannot write '" + dst.string() + "'";
				return false;
			}
			if (!out.Data.empty())
				f.write(reinterpret_cast<const char*>(out.Data.data()), static_cast<std::streamsize>(out.Data.size()));
		}
		if (result) *result = std::move(bytes.Summary);
		return true;
	}
}