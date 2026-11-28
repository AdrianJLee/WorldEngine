#include "wldpch.h"

#include "World/Asset/ModelExporter.h"

#include "World/Core/Application.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureExporter.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace World::Asset
{
	namespace
	{
		std::string ToLowerAscii(std::string text)
		{
			for (char& ch : text)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return text;
		}

		std::string NormalizeSlashes(std::string text)
		{
			std::replace(text.begin(), text.end(), '\\', '/');
			return text;
		}

		std::string SanitizeFilenameStem(const std::string& raw, const std::string& fallback)
		{
			std::string out;
			out.reserve(raw.size());
			for (char ch : raw)
			{
				const unsigned char uc = static_cast<unsigned char>(ch);
				out.push_back((std::isalnum(uc) || ch == '_' || ch == '-') ? ch : '_');
			}
			return out.empty() ? fallback : out;
		}

		bool TryStripEnginePrefix(const std::string& path, std::string& outSubpath)
		{
			const std::string norm = NormalizeSlashes(path);
			if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
			{
				outSubpath = norm.substr(15);
				return !outSubpath.empty();
			}
			if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
			{
				outSubpath = norm.substr(7);
				return !outSubpath.empty();
			}
			return false;
		}

		bool WriteAtomicFileBytes(const std::filesystem::path& targetPath, const uint8_t* bytes,
			size_t byteCount, std::string* error)
		{
			if (targetPath.empty())
			{
				if (error) *error = "output path is empty";
				return false;
			}
			std::error_code dirEc;
			if (!targetPath.parent_path().empty())
				std::filesystem::create_directories(targetPath.parent_path(), dirEc);

			const std::filesystem::path tempPath = targetPath.string() + ".tmp";
			{
				std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
				if (!output)
				{
					if (error) *error = "cannot write " + tempPath.generic_string();
					return false;
				}
				if (byteCount > 0 && bytes != nullptr)
					output.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(byteCount));
				if (!output)
				{
					if (error) *error = "write failed for " + tempPath.generic_string();
					return false;
				}
			}

			std::error_code renameEc;
			std::filesystem::rename(tempPath, targetPath, renameEc);
			if (renameEc)
			{
				std::error_code removeEc;
				std::filesystem::remove(targetPath, removeEc);
				renameEc.clear();
				std::filesystem::rename(tempPath, targetPath, renameEc);
			}
			if (renameEc)
			{
				std::error_code cleanupEc;
				std::filesystem::remove(tempPath, cleanupEc);
				if (error) *error = "cannot replace " + targetPath.generic_string() + ": " + renameEc.message();
				return false;
			}
			return true;
		}

		bool WriteAtomicFileText(const std::filesystem::path& targetPath, const std::string& text,
			std::string* error)
		{
			return WriteAtomicFileBytes(targetPath, reinterpret_cast<const uint8_t*>(text.data()),
				text.size(), error);
		}

		void CollectInferredContentRoots(const std::string& sourcePathOrLogical,
			const std::vector<std::filesystem::path>& extraRoots,
			std::vector<std::filesystem::path>& outRoots)
		{
			auto addRoot = [&outRoots](const std::filesystem::path& cand)
			{
				if (cand.empty())
					return;
				const std::filesystem::path norm = cand.lexically_normal();
				if (std::find(outRoots.begin(), outRoots.end(), norm) == outRoots.end())
					outRoots.push_back(norm);
			};

			for (const std::filesystem::path& root : extraRoots)
				addRoot(root);

			std::error_code ec;
			const std::filesystem::path direct(sourcePathOrLogical);
			if (std::filesystem::exists(direct, ec))
			{
				std::filesystem::path absDir = std::filesystem::weakly_canonical(direct, ec).parent_path();
				for (int level = 0; level < 4 && !absDir.empty(); ++level)
				{
					addRoot(absDir);
					absDir = absDir.parent_path();
				}
			}
			if (!Paths::AssetRoot().empty())
				addRoot(Paths::AssetRoot());
			if (!Paths::EngineContentRoot().empty())
				addRoot(Paths::EngineContentRoot());
		}

		bool ReadTextAssetFromSearchRoots(const std::string& logicalOrPath,
			const std::vector<std::filesystem::path>& searchRoots, std::string& outText)
		{
			outText.clear();
			if (logicalOrPath.empty())
				return false;

			const std::string norm = NormalizeSlashes(logicalOrPath);
			std::string engineSubpath;
			const bool hasEnginePrefix = TryStripEnginePrefix(norm, engineSubpath);

			if (Application::HasInstance())
			{
				std::error_code vfsEc;
				std::vector<uint8_t> bytes;
				auto& vfs = Application::Get().GetContext().Vfs();
				if (vfs.Read(norm, bytes, vfsEc) && !bytes.empty())
				{
					outText.assign(bytes.begin(), bytes.end());
					return true;
				}
				if (!hasEnginePrefix)
				{
					bytes.clear();
					if (vfs.Read("engine/" + norm, bytes, vfsEc) && !bytes.empty())
					{
						outText.assign(bytes.begin(), bytes.end());
						return true;
					}
				}
			}

			auto tryReadFile = [&outText](const std::filesystem::path& filePath) -> bool
			{
				std::error_code existsEc;
				if (filePath.empty() || !std::filesystem::is_regular_file(filePath, existsEc))
					return false;
				std::ifstream stream(filePath, std::ios::binary);
				if (!stream)
					return false;
				std::ostringstream buffer;
				buffer << stream.rdbuf();
				outText = buffer.str();
				return !outText.empty();
			};

			if (hasEnginePrefix && !Paths::EngineContentRoot().empty())
			{
				if (tryReadFile(Paths::EngineContentRoot() / engineSubpath))
					return true;
			}

			if (tryReadFile(std::filesystem::path(norm)))
				return true;

			for (const std::filesystem::path& root : searchRoots)
			{
				if (tryReadFile(root / norm))
					return true;
			}

			if (!hasEnginePrefix && !Paths::EngineContentRoot().empty())
			{
				if (tryReadFile(Paths::EngineContentRoot() / norm))
					return true;
			}
			return false;
		}

		bool LoadMaterialDescRecursive(const std::string& slotPath,
			const std::vector<std::filesystem::path>& searchRoots,
			int depth, MaterialDesc& outDesc, std::string& outError)
		{
			if (depth > 8)
			{
				outError = "material inheritance depth exceeded for '" + slotPath + "'";
				return false;
			}
			std::string text;
			if (!ReadTextAssetFromSearchRoots(slotPath, searchRoots, text))
			{
				outError = "cannot read material '" + slotPath + "'";
				return false;
			}
			MaterialDocument document;
			std::string parseError;
			const MaterialLoadResult res = MaterialIO::ParseDocument(text, document, &parseError);
			if (!res.Success)
			{
				outError = parseError.empty() ? res.Error : parseError;
				return false;
			}
			if (!document.ParentPath.empty())
			{
				MaterialDesc parentDesc;
				std::string parentErr;
				if (LoadMaterialDescRecursive(document.ParentPath, searchRoots, depth + 1,
					parentDesc, parentErr))
				{
					outDesc = MaterialIO::MergeDocument(document, &parentDesc);
					return true;
				}
			}
			outDesc = MaterialIO::MergeDocument(document, nullptr);
			return true;
		}

		float SrgbToLinearScalar(float value)
		{
			if (!(value > 0.0f))
				return 0.0f;
			return std::pow(value, 2.2f);
		}

		class GltfJsonWriter
		{
		public:
			struct Node
			{
				enum class Kind : uint8_t
				{
					Null,
					Bool,
					Int,
					Uint,
					Float,
					Str,
					Arr,
					Obj,
				};

				Kind Type = Kind::Null;
				bool BoolVal = false;
				int64_t IntVal = 0;
				uint64_t UintVal = 0;
				double FloatVal = 0.0;
				std::string StrVal;
				std::vector<Node> ArrVal;
				std::vector<std::pair<std::string, Node>> ObjVal;

				static Node MakeBool(bool value)
				{
					Node node;
					node.Type = Kind::Bool;
					node.BoolVal = value;
					return node;
				}

				static Node MakeInt(int64_t value)
				{
					Node node;
					node.Type = Kind::Int;
					node.IntVal = value;
					return node;
				}

				static Node MakeUint(uint64_t value)
				{
					Node node;
					node.Type = Kind::Uint;
					node.UintVal = value;
					return node;
				}

				static Node MakeFloat(double value)
				{
					Node node;
					node.Type = Kind::Float;
					node.FloatVal = std::isfinite(value) ? value : 0.0;
					return node;
				}

				static Node MakeString(std::string value)
				{
					Node node;
					node.Type = Kind::Str;
					node.StrVal = std::move(value);
					return node;
				}

				static Node MakeArray()
				{
					Node node;
					node.Type = Kind::Arr;
					return node;
				}

				static Node MakeObject()
				{
					Node node;
					node.Type = Kind::Obj;
					return node;
				}

				void Set(std::string key, Node val)
				{
					ObjVal.emplace_back(std::move(key), std::move(val));
				}

				void Push(Node val)
				{
					ArrVal.push_back(std::move(val));
				}
			};

			static void AppendEscaped(std::string& out, const std::string& text)
			{
				for (unsigned char ch : text)
				{
					switch (ch)
					{
						case '"': out += "\\\""; break;
						case '\\': out += "\\\\"; break;
						case '\n': out += "\\n"; break;
						case '\r': out += "\\r"; break;
						case '\t': out += "\\t"; break;
						default:
							if (ch < 0x20)
							{
								char buf[8];
								std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
								out += buf;
							}
							else
							{
								out.push_back(static_cast<char>(ch));
							}
					}
				}
			}

			static void DumpNode(const Node& node, std::string& out)
			{
				switch (node.Type)
				{
					case Node::Kind::Null:
						out += "null";
						break;
					case Node::Kind::Bool:
						out += node.BoolVal ? "true" : "false";
						break;
					case Node::Kind::Int:
						out += std::to_string(node.IntVal);
						break;
					case Node::Kind::Uint:
						out += std::to_string(node.UintVal);
						break;
					case Node::Kind::Float:
					{
						char buf[48];
						const double cleanVal = (std::fabs(node.FloatVal) < 1e-12) ? 0.0 : node.FloatVal;
						std::snprintf(buf, sizeof(buf), "%.9g", cleanVal);
						out += buf;
						break;
					}
					case Node::Kind::Str:
						out.push_back('"');
						AppendEscaped(out, node.StrVal);
						out.push_back('"');
						break;
					case Node::Kind::Arr:
						out.push_back('[');
						for (size_t idx = 0; idx < node.ArrVal.size(); ++idx)
						{
							if (idx > 0) out.push_back(',');
							DumpNode(node.ArrVal[idx], out);
						}
						out.push_back(']');
						break;
					case Node::Kind::Obj:
						out.push_back('{');
						for (size_t idx = 0; idx < node.ObjVal.size(); ++idx)
						{
							if (idx > 0) out.push_back(',');
							out.push_back('"');
							AppendEscaped(out, node.ObjVal[idx].first);
							out += "\":";
							DumpNode(node.ObjVal[idx].second, out);
						}
						out.push_back('}');
						break;
				}
			}
		};

		using JNode = GltfJsonWriter::Node;

		constexpr uint32_t kGltfComponentUShort = 5123u;
		constexpr uint32_t kGltfComponentUInt = 5125u;
		constexpr uint32_t kGltfComponentFloat = 5126u;
		constexpr uint32_t kGltfTargetArrayBuffer = 34962u;
		constexpr uint32_t kGltfTargetElementArrayBuffer = 34963u;

		struct BinaryBufferBuilder
		{
			std::vector<uint8_t> Data;
			std::vector<JNode> BufferViews;
			std::vector<JNode> Accessors;

			void PadTo4()
			{
				while ((Data.size() & 3u) != 0u)
					Data.push_back(0u);
			}

			uint32_t AddBufferView(const void* src, size_t byteSize, uint32_t target)
			{
				PadTo4();
				const uint64_t offset = Data.size();
				if (byteSize > 0 && src != nullptr)
				{
					const auto* begin = static_cast<const uint8_t*>(src);
					Data.insert(Data.end(), begin, begin + byteSize);
				}
				JNode view = JNode::MakeObject();
				view.Set("buffer", JNode::MakeUint(0));
				view.Set("byteOffset", JNode::MakeUint(offset));
				view.Set("byteLength", JNode::MakeUint(byteSize));
				if (target != 0u)
					view.Set("target", JNode::MakeUint(target));
				const uint32_t viewIdx = static_cast<uint32_t>(BufferViews.size());
				BufferViews.push_back(std::move(view));
				return viewIdx;
			}

			uint32_t AddAccessor(uint32_t bufferView, uint32_t componentType,
				uint32_t count, const std::string& typeStr,
				const std::vector<double>* minVals = nullptr,
				const std::vector<double>* maxVals = nullptr)
			{
				JNode acc = JNode::MakeObject();
				acc.Set("bufferView", JNode::MakeUint(bufferView));
				acc.Set("componentType", JNode::MakeUint(componentType));
				acc.Set("count", JNode::MakeUint(count));
				acc.Set("type", JNode::MakeString(typeStr));
				if (minVals && !minVals->empty())
				{
					JNode arr = JNode::MakeArray();
					for (double val : *minVals) arr.Push(JNode::MakeFloat(val));
					acc.Set("min", std::move(arr));
				}
				if (maxVals && !maxVals->empty())
				{
					JNode arr = JNode::MakeArray();
					for (double val : *maxVals) arr.Push(JNode::MakeFloat(val));
					acc.Set("max", std::move(arr));
				}
				const uint32_t accIdx = static_cast<uint32_t>(Accessors.size());
				Accessors.push_back(std::move(acc));
				return accIdx;
			}

			uint32_t AddVec3Accessor(const std::vector<glm::vec3>& vecs, bool withBounds)
			{
				const uint32_t view = AddBufferView(vecs.data(), vecs.size() * sizeof(glm::vec3),
					kGltfTargetArrayBuffer);
				if (!withBounds || vecs.empty())
					return AddAccessor(view, kGltfComponentFloat, static_cast<uint32_t>(vecs.size()), "VEC3");
				glm::vec3 minV(std::numeric_limits<float>::max());
				glm::vec3 maxV(std::numeric_limits<float>::lowest());
				for (const glm::vec3& vec : vecs)
				{
					minV = glm::min(minV, vec);
					maxV = glm::max(maxV, vec);
				}
				const std::vector<double> minArr { minV.x, minV.y, minV.z };
				const std::vector<double> maxArr { maxV.x, maxV.y, maxV.z };
				return AddAccessor(view, kGltfComponentFloat, static_cast<uint32_t>(vecs.size()),
					"VEC3", &minArr, &maxArr);
			}

			uint32_t AddVec2Accessor(const std::vector<glm::vec2>& vecs)
			{
				const uint32_t view = AddBufferView(vecs.data(), vecs.size() * sizeof(glm::vec2),
					kGltfTargetArrayBuffer);
				return AddAccessor(view, kGltfComponentFloat, static_cast<uint32_t>(vecs.size()), "VEC2");
			}

			uint32_t AddVec4Accessor(const std::vector<glm::vec4>& vecs, uint32_t target = kGltfTargetArrayBuffer)
			{
				const uint32_t view = AddBufferView(vecs.data(), vecs.size() * sizeof(glm::vec4), target);
				return AddAccessor(view, kGltfComponentFloat, static_cast<uint32_t>(vecs.size()), "VEC4");
			}
		};

		std::vector<WModelMeshRange> CollectMeshRanges(const WModelData& model)
		{
			if (!model.Meshes.empty())
				return model.Meshes;
			if (model.Submeshes.empty())
				return {};
			WModelMeshRange synthetic;
			synthetic.FirstSubmesh = 0;
			synthetic.SubmeshCount = static_cast<uint32_t>(model.Submeshes.size());
			synthetic.SkinIndex = model.Skins.empty() ? -1 : 0;
			return { synthetic };
		}

		void AppendU32LE(std::vector<uint8_t>& out, uint32_t value)
		{
			out.push_back(static_cast<uint8_t>(value & 0xFFu));
			out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
			out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
			out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
		}

		bool ExportGltfInternal(const WModelData& model, const std::filesystem::path& outputPath,
			bool binaryGlb, const ModelExportOptions& options,
			const std::vector<std::filesystem::path>& searchRoots,
			ModelExportResult* result, std::string* error)
		{
			if (model.Vertices.empty() || model.Indices.empty())
			{
				if (error) *error = "model contains no vertices or triangle indices";
				return false;
			}
			const std::vector<WModelMeshRange> meshRanges = CollectMeshRanges(model);
			if (meshRanges.empty())
			{
				if (error) *error = "model contains no meshes or submeshes";
				return false;
			}

			std::vector<std::string> warnings;
			std::vector<std::filesystem::path> writtenFiles;
			BinaryBufferBuilder bin;

			JNode root = JNode::MakeObject();
			JNode asset = JNode::MakeObject();
			asset.Set("version", JNode::MakeString("2.0"));
			asset.Set("generator", JNode::MakeString("WorldEngine ModelExporter"));
			root.Set("asset", std::move(asset));

			std::unordered_set<std::string> extensionsUsed;

			JNode imagesArr = JNode::MakeArray();
			JNode samplersArr = JNode::MakeArray();
			JNode texturesArr = JNode::MakeArray();
			JNode materialsArr = JNode::MakeArray();
			std::unordered_map<std::string, uint32_t> textureCache;
			std::unordered_set<std::string> usedTextureFilenames;

			const std::filesystem::path outDir = outputPath.parent_path();
			const std::string texSubdirName = options.TextureSubdir.empty() ? "textures" : options.TextureSubdir;
			const std::filesystem::path texDir = outDir / texSubdirName;

			auto resolveOrExportTexture = [&](const std::string& texPath, int32_t& outTexIndex)
			{
				outTexIndex = -1;
				if (!options.IncludeTextures || texPath.empty())
					return;
				const std::string normTex = NormalizeSlashes(texPath);
				const auto cached = textureCache.find(normTex);
				if (cached != textureCache.end())
				{
					outTexIndex = static_cast<int32_t>(cached->second);
					return;
				}

				std::vector<uint8_t> imageBytes;
				TextureExportFormat outFmt = TextureExportFormat::Png;
				std::string texError;
				if (!ReadTextureExportBytes(normTex, TextureExportFormat::Auto, 92,
					imageBytes, &outFmt, nullptr, nullptr, &texError, searchRoots))
				{
					warnings.push_back("skipped texture '" + normTex + "': " + texError);
					return;
				}

				if (outFmt != TextureExportFormat::Png && outFmt != TextureExportFormat::Jpg)
				{
					imageBytes.clear();
					outFmt = TextureExportFormat::Png;
					if (!ReadTextureExportBytes(normTex, TextureExportFormat::Png, 92,
						imageBytes, &outFmt, nullptr, nullptr, &texError, searchRoots))
					{
						warnings.push_back("skipped texture '" + normTex + "': " + texError);
						return;
					}
				}

				if (samplersArr.ArrVal.empty())
				{
					JNode sampler = JNode::MakeObject();
					sampler.Set("magFilter", JNode::MakeUint(9729));
					sampler.Set("minFilter", JNode::MakeUint(9987));
					sampler.Set("wrapS", JNode::MakeUint(10497));
					sampler.Set("wrapT", JNode::MakeUint(10497));
					samplersArr.Push(std::move(sampler));
				}

				const char* mime = (outFmt == TextureExportFormat::Jpg) ? "image/jpeg" : "image/png";
				const char* ext = (outFmt == TextureExportFormat::Jpg) ? ".jpg" : ".png";
				const std::string baseStem = SanitizeFilenameStem(
					std::filesystem::path(normTex).stem().string(), "texture");

				JNode imageNode = JNode::MakeObject();
				imageNode.Set("name", JNode::MakeString(baseStem));
				if (binaryGlb)
				{
					const uint32_t imgView = bin.AddBufferView(imageBytes.data(), imageBytes.size(), 0u);
					imageNode.Set("bufferView", JNode::MakeUint(imgView));
					imageNode.Set("mimeType", JNode::MakeString(mime));
				}
				else
				{
					std::string fileName = baseStem + ext;
					uint32_t suffix = 1u;
					while (usedTextureFilenames.count(fileName) != 0u)
					{
						fileName = baseStem + "_" + std::to_string(suffix++) + ext;
					}
					usedTextureFilenames.insert(fileName);
					const std::filesystem::path diskTex = texDir / fileName;
					std::string writeErr;
					if (!WriteAtomicFileBytes(diskTex, imageBytes.data(), imageBytes.size(), &writeErr))
					{
						warnings.push_back("cannot write texture '" + diskTex.generic_string() + "': " + writeErr);
						return;
					}
					writtenFiles.push_back(diskTex);
					imageNode.Set("uri", JNode::MakeString(texSubdirName + "/" + fileName));
				}

				const uint32_t imageIndex = static_cast<uint32_t>(imagesArr.ArrVal.size());
				imagesArr.Push(std::move(imageNode));

				JNode texNode = JNode::MakeObject();
				texNode.Set("sampler", JNode::MakeUint(0));
				texNode.Set("source", JNode::MakeUint(imageIndex));
				const uint32_t texIndex = static_cast<uint32_t>(texturesArr.ArrVal.size());
				texturesArr.Push(std::move(texNode));

				textureCache.emplace(normTex, texIndex);
				outTexIndex = static_cast<int32_t>(texIndex);
			};

			if (options.IncludeMaterials)
			{
				for (size_t slotIndex = 0; slotIndex < model.MaterialSlots.size(); ++slotIndex)
				{
					const std::string& slotPath = model.MaterialSlots[slotIndex];
					MaterialDesc desc;
					desc.Name = slotPath.empty()
						? ("Material_" + std::to_string(slotIndex))
						: std::filesystem::path(slotPath).stem().string();
					if (!slotPath.empty())
					{
						std::string matError;
						if (!LoadMaterialDescRecursive(slotPath, searchRoots, 0, desc, matError))
							warnings.push_back("material slot #" + std::to_string(slotIndex) + ": " + matError);
					}

					JNode matNode = JNode::MakeObject();
					matNode.Set("name", JNode::MakeString(desc.Name));

					JNode pbr = JNode::MakeObject();
					JNode baseFactor = JNode::MakeArray();
					baseFactor.Push(JNode::MakeFloat(SrgbToLinearScalar(std::max(0.0f, desc.BaseColor.r))));
					baseFactor.Push(JNode::MakeFloat(SrgbToLinearScalar(std::max(0.0f, desc.BaseColor.g))));
					baseFactor.Push(JNode::MakeFloat(SrgbToLinearScalar(std::max(0.0f, desc.BaseColor.b))));
					baseFactor.Push(JNode::MakeFloat(std::clamp(desc.BaseColor.a, 0.0f, 1.0f)));
					pbr.Set("baseColorFactor", std::move(baseFactor));
					pbr.Set("metallicFactor", JNode::MakeFloat(std::clamp(desc.Metallic, 0.0f, 1.0f)));
					pbr.Set("roughnessFactor", JNode::MakeFloat(std::clamp(desc.Roughness, 0.0f, 1.0f)));

					int32_t albedoTexIdx = -1;
					resolveOrExportTexture(desc.AlbedoTexture, albedoTexIdx);
					if (albedoTexIdx >= 0)
					{
						JNode texInfo = JNode::MakeObject();
						texInfo.Set("index", JNode::MakeInt(albedoTexIdx));
						pbr.Set("baseColorTexture", std::move(texInfo));
					}

					int32_t mrTexIdx = -1;
					resolveOrExportTexture(desc.MetallicRoughnessTexture, mrTexIdx);
					if (mrTexIdx >= 0)
					{
						JNode texInfo = JNode::MakeObject();
						texInfo.Set("index", JNode::MakeInt(mrTexIdx));
						pbr.Set("metallicRoughnessTexture", std::move(texInfo));
					}
					matNode.Set("pbrMetallicRoughness", std::move(pbr));

					int32_t normalTexIdx = -1;
					resolveOrExportTexture(desc.NormalTexture, normalTexIdx);
					if (normalTexIdx >= 0)
					{
						JNode texInfo = JNode::MakeObject();
						texInfo.Set("index", JNode::MakeInt(normalTexIdx));
						matNode.Set("normalTexture", std::move(texInfo));
					}

					int32_t occTexIdx = -1;
					resolveOrExportTexture(desc.OcclusionTexture, occTexIdx);
					if (occTexIdx >= 0)
					{
						JNode texInfo = JNode::MakeObject();
						texInfo.Set("index", JNode::MakeInt(occTexIdx));
						if (std::fabs(desc.OcclusionStrength - 1.0f) > 1e-4f)
							texInfo.Set("strength", JNode::MakeFloat(std::clamp(desc.OcclusionStrength, 0.0f, 1.0f)));
						matNode.Set("occlusionTexture", std::move(texInfo));
					}

					int32_t emissiveTexIdx = -1;
					resolveOrExportTexture(desc.EmissiveTexture, emissiveTexIdx);
					if (emissiveTexIdx >= 0)
					{
						JNode texInfo = JNode::MakeObject();
						texInfo.Set("index", JNode::MakeInt(emissiveTexIdx));
						matNode.Set("emissiveTexture", std::move(texInfo));
					}

					const float er = SrgbToLinearScalar(std::max(0.0f, desc.Emissive.r));
					const float eg = SrgbToLinearScalar(std::max(0.0f, desc.Emissive.g));
					const float eb = SrgbToLinearScalar(std::max(0.0f, desc.Emissive.b));
					const float maxEmissive = std::max({ er, eg, eb });
					const float emissiveScale = maxEmissive > 1.0f ? maxEmissive : 1.0f;
					if (maxEmissive > 1e-6f)
					{
						JNode emFactor = JNode::MakeArray();
						emFactor.Push(JNode::MakeFloat(std::clamp(er / emissiveScale, 0.0f, 1.0f)));
						emFactor.Push(JNode::MakeFloat(std::clamp(eg / emissiveScale, 0.0f, 1.0f)));
						emFactor.Push(JNode::MakeFloat(std::clamp(eb / emissiveScale, 0.0f, 1.0f)));
						matNode.Set("emissiveFactor", std::move(emFactor));
					}

					if (desc.BlendMode == MaterialBlendMode::Transparent)
						matNode.Set("alphaMode", JNode::MakeString("BLEND"));
					else if (desc.BlendMode == MaterialBlendMode::Masked)
					{
						matNode.Set("alphaMode", JNode::MakeString("MASK"));
						matNode.Set("alphaCutoff", JNode::MakeFloat(std::clamp(desc.AlphaCutoff, 0.0f, 1.0f)));
					}
					if (desc.DoubleSided)
						matNode.Set("doubleSided", JNode::MakeBool(true));

					JNode matExtensions = JNode::MakeObject();
					if (maxEmissive > 1.0f)
					{
						JNode ext = JNode::MakeObject();
						ext.Set("emissiveStrength", JNode::MakeFloat(maxEmissive));
						matExtensions.Set("KHR_materials_emissive_strength", std::move(ext));
						extensionsUsed.insert("KHR_materials_emissive_strength");
					}
					if (desc.ClearCoat > 1e-4f)
					{
						JNode ext = JNode::MakeObject();
						ext.Set("clearcoatFactor", JNode::MakeFloat(std::clamp(desc.ClearCoat, 0.0f, 1.0f)));
						ext.Set("clearcoatRoughnessFactor", JNode::MakeFloat(std::clamp(desc.ClearCoatRoughness, 0.0f, 1.0f)));
						matExtensions.Set("KHR_materials_clearcoat", std::move(ext));
						extensionsUsed.insert("KHR_materials_clearcoat");
					}
					if (desc.Sheen > 1e-4f)
					{
						JNode ext = JNode::MakeObject();
						JNode col = JNode::MakeArray();
						const float sheenVal = std::clamp(desc.Sheen, 0.0f, 1.0f);
						col.Push(JNode::MakeFloat(sheenVal));
						col.Push(JNode::MakeFloat(sheenVal));
						col.Push(JNode::MakeFloat(sheenVal));
						ext.Set("sheenColorFactor", std::move(col));
						matExtensions.Set("KHR_materials_sheen", std::move(ext));
						extensionsUsed.insert("KHR_materials_sheen");
					}
					if (std::fabs(desc.Anisotropy) > 1e-4f)
					{
						JNode ext = JNode::MakeObject();
						ext.Set("anisotropyStrength", JNode::MakeFloat(std::clamp(desc.Anisotropy, -1.0f, 1.0f)));
						matExtensions.Set("KHR_materials_anisotropy", std::move(ext));
						extensionsUsed.insert("KHR_materials_anisotropy");
					}
					if (!matExtensions.ObjVal.empty())
						matNode.Set("extensions", std::move(matExtensions));

					materialsArr.Push(std::move(matNode));
				}
			}

			const bool exportSkins = options.IncludeSkins && !model.Skins.empty()
				&& model.SkinVertices.size() == model.Vertices.size();
			const bool hasTangents = model.Tangents.size() == model.Vertices.size();
			const bool hasUv1 = model.HasUv1 && model.TexCoords1.size() == model.Vertices.size();
			const bool hasColors = model.HasColors && model.Colors.size() == model.Vertices.size();
			const bool hasSkin8 = exportSkins && model.HasSkin8 && model.SkinVertices1.size() == model.Vertices.size();
			bool exportMorphs = options.IncludeMorphTargets && !model.MorphTargets.empty();
			if (exportMorphs)
			{
				bool anyValidTarget = false;
				for (const WModelMorphTarget& mt : model.MorphTargets)
				{
					if (mt.PositionDeltas.size() == model.Vertices.size())
					{
						anyValidTarget = true;
						break;
					}
				}
				if (!anyValidTarget)
					exportMorphs = false;
			}

			JNode meshesArr = JNode::MakeArray();
			uint32_t exportedSubmeshCount = 0;
			uint32_t exportedVertexCount = 0;
			uint32_t exportedTriangleCount = 0;

			for (size_t meshIdx = 0; meshIdx < meshRanges.size(); ++meshIdx)
			{
				const WModelMeshRange& range = meshRanges[meshIdx];
				JNode meshNode = JNode::MakeObject();
				meshNode.Set("name", JNode::MakeString("Mesh_" + std::to_string(meshIdx)));
				JNode primitivesArr = JNode::MakeArray();

				const uint32_t endSubmesh = std::min<uint32_t>(
					range.FirstSubmesh + range.SubmeshCount,
					static_cast<uint32_t>(model.Submeshes.size()));
				for (uint32_t subIdx = range.FirstSubmesh; subIdx < endSubmesh; ++subIdx)
				{
					const WModelSubmesh& submesh = model.Submeshes[subIdx];
					if (submesh.IndexCount < 3u
						|| static_cast<uint64_t>(submesh.IndexOffset) + submesh.IndexCount > model.Indices.size())
					{
						continue;
					}

					std::unordered_map<uint32_t, uint32_t> remap;
					std::vector<uint32_t> globalIndicesList;
					std::vector<uint32_t> localIndices;
					localIndices.reserve(submesh.IndexCount);

					for (uint32_t idxPos = 0; idxPos < submesh.IndexCount; ++idxPos)
					{
						const uint32_t globalVertex = model.Indices[submesh.IndexOffset + idxPos];
						if (globalVertex >= model.Vertices.size())
						{
							if (error)
								*error = "submesh index out of range (" + std::to_string(globalVertex) + ")";
							return false;
						}
						auto found = remap.find(globalVertex);
						if (found == remap.end())
						{
							const uint32_t localIdx = static_cast<uint32_t>(globalIndicesList.size());
							remap.emplace(globalVertex, localIdx);
							globalIndicesList.push_back(globalVertex);
							localIndices.push_back(localIdx);
						}
						else
						{
							localIndices.push_back(found->second);
						}
					}

					const size_t localCount = globalIndicesList.size();
					if (localCount == 0 || localIndices.empty())
						continue;

					std::vector<glm::vec3> positions(localCount);
					std::vector<glm::vec3> normals(localCount);
					std::vector<glm::vec2> uvs(localCount);
					std::vector<glm::vec4> tangents;
					std::vector<glm::vec2> uvs1;
					std::vector<glm::vec4> colors;
					std::vector<uint16_t> joints0;
					std::vector<glm::vec4> weights0;
					std::vector<uint16_t> joints1;
					std::vector<glm::vec4> weights1;

					if (hasTangents) tangents.resize(localCount);
					if (hasUv1) uvs1.resize(localCount);
					if (hasColors) colors.resize(localCount);
					const bool primSkinned = exportSkins && range.SkinIndex >= 0;
					if (primSkinned)
					{
						joints0.resize(localCount * 4u, 0u);
						weights0.resize(localCount);
						if (hasSkin8)
						{
							joints1.resize(localCount * 4u, 0u);
							weights1.resize(localCount);
						}
					}

					for (size_t localIdx = 0; localIdx < localCount; ++localIdx)
					{
						const uint32_t gv = globalIndicesList[localIdx];
						const WModelVertex& vert = model.Vertices[gv];
						positions[localIdx] = vert.Position;
						const float nLen = glm::length(vert.Normal);
						normals[localIdx] = (std::isfinite(nLen) && nLen > 1e-6f)
							? (vert.Normal / nLen)
							: glm::vec3(0.0f, 1.0f, 0.0f);
						uvs[localIdx] = vert.TexCoord;

						if (hasTangents)
						{
							glm::vec3 tVec(model.Tangents[gv]);
							const float tLen = glm::length(tVec);
							tVec = (std::isfinite(tLen) && tLen > 1e-6f) ? (tVec / tLen) : glm::vec3(1.0f, 0.0f, 0.0f);
							const float handed = model.Tangents[gv].w < 0.0f ? -1.0f : 1.0f;
							tangents[localIdx] = glm::vec4(tVec, handed);
						}
						if (hasUv1) uvs1[localIdx] = model.TexCoords1[gv];
						if (hasColors) colors[localIdx] = model.Colors[gv];
						if (primSkinned)
						{
							const WModelSkinVertex& sv0 = model.SkinVertices[gv];
							for (int comp = 0; comp < 4; ++comp)
							{
								const float jVal = std::clamp(std::round(sv0.Joints[comp]), 0.0f, 65535.0f);
								joints0[localIdx * 4u + static_cast<size_t>(comp)] = static_cast<uint16_t>(jVal);
							}
							weights0[localIdx] = sv0.Weights;
							if (hasSkin8)
							{
								const WModelSkinVertex& sv1 = model.SkinVertices1[gv];
								for (int comp = 0; comp < 4; ++comp)
								{
									const float jVal = std::clamp(std::round(sv1.Joints[comp]), 0.0f, 65535.0f);
									joints1[localIdx * 4u + static_cast<size_t>(comp)] = static_cast<uint16_t>(jVal);
								}
								weights1[localIdx] = sv1.Weights;
							}
						}
					}

					JNode attrs = JNode::MakeObject();
					attrs.Set("POSITION", JNode::MakeUint(bin.AddVec3Accessor(positions, true)));
					attrs.Set("NORMAL", JNode::MakeUint(bin.AddVec3Accessor(normals, false)));
					attrs.Set("TEXCOORD_0", JNode::MakeUint(bin.AddVec2Accessor(uvs)));
					if (hasTangents)
						attrs.Set("TANGENT", JNode::MakeUint(bin.AddVec4Accessor(tangents)));
					if (hasUv1)
						attrs.Set("TEXCOORD_1", JNode::MakeUint(bin.AddVec2Accessor(uvs1)));
					if (hasColors)
						attrs.Set("COLOR_0", JNode::MakeUint(bin.AddVec4Accessor(colors)));
					if (primSkinned)
					{
						const uint32_t j0View = bin.AddBufferView(joints0.data(),
							joints0.size() * sizeof(uint16_t), kGltfTargetArrayBuffer);
						attrs.Set("JOINTS_0", JNode::MakeUint(bin.AddAccessor(
							j0View, kGltfComponentUShort, static_cast<uint32_t>(localCount), "VEC4")));
						attrs.Set("WEIGHTS_0", JNode::MakeUint(bin.AddVec4Accessor(weights0)));
						if (hasSkin8)
						{
							const uint32_t j1View = bin.AddBufferView(joints1.data(),
								joints1.size() * sizeof(uint16_t), kGltfTargetArrayBuffer);
							attrs.Set("JOINTS_1", JNode::MakeUint(bin.AddAccessor(
								j1View, kGltfComponentUShort, static_cast<uint32_t>(localCount), "VEC4")));
							attrs.Set("WEIGHTS_1", JNode::MakeUint(bin.AddVec4Accessor(weights1)));
						}
					}

					uint32_t indicesAccessor = 0;
					if (localCount <= 65535u)
					{
						std::vector<uint16_t> idx16(localIndices.size());
						for (size_t pos = 0; pos < localIndices.size(); ++pos)
							idx16[pos] = static_cast<uint16_t>(localIndices[pos]);
						const uint32_t idxView = bin.AddBufferView(idx16.data(),
							idx16.size() * sizeof(uint16_t), kGltfTargetElementArrayBuffer);
						indicesAccessor = bin.AddAccessor(idxView, kGltfComponentUShort,
							static_cast<uint32_t>(idx16.size()), "SCALAR");
					}
					else
					{
						const uint32_t idxView = bin.AddBufferView(localIndices.data(),
							localIndices.size() * sizeof(uint32_t), kGltfTargetElementArrayBuffer);
						indicesAccessor = bin.AddAccessor(idxView, kGltfComponentUInt,
							static_cast<uint32_t>(localIndices.size()), "SCALAR");
					}

					JNode prim = JNode::MakeObject();
					prim.Set("attributes", std::move(attrs));
					prim.Set("indices", JNode::MakeUint(indicesAccessor));
					prim.Set("mode", JNode::MakeUint(4));
					if (options.IncludeMaterials && submesh.MaterialSlot >= 0
						&& static_cast<size_t>(submesh.MaterialSlot) < materialsArr.ArrVal.size())
					{
						prim.Set("material", JNode::MakeInt(submesh.MaterialSlot));
					}

					if (exportMorphs)
					{
						JNode targetsArr = JNode::MakeArray();
						for (const WModelMorphTarget& mt : model.MorphTargets)
						{
							if (mt.PositionDeltas.size() != model.Vertices.size())
								continue;
							JNode targetObj = JNode::MakeObject();
							std::vector<glm::vec3> posD(localCount);
							for (size_t localIdx = 0; localIdx < localCount; ++localIdx)
								posD[localIdx] = mt.PositionDeltas[globalIndicesList[localIdx]];
							targetObj.Set("POSITION", JNode::MakeUint(bin.AddVec3Accessor(posD, true)));
							if (mt.NormalDeltas.size() == model.Vertices.size())
							{
								std::vector<glm::vec3> normD(localCount);
								for (size_t localIdx = 0; localIdx < localCount; ++localIdx)
									normD[localIdx] = mt.NormalDeltas[globalIndicesList[localIdx]];
								targetObj.Set("NORMAL", JNode::MakeUint(bin.AddVec3Accessor(normD, false)));
							}
							if (mt.TangentDeltas.size() == model.Vertices.size())
							{
								std::vector<glm::vec3> tanD(localCount);
								for (size_t localIdx = 0; localIdx < localCount; ++localIdx)
									tanD[localIdx] = mt.TangentDeltas[globalIndicesList[localIdx]];
								targetObj.Set("TANGENT", JNode::MakeUint(bin.AddVec3Accessor(tanD, false)));
							}
							targetsArr.Push(std::move(targetObj));
						}
						if (!targetsArr.ArrVal.empty())
							prim.Set("targets", std::move(targetsArr));
					}

					primitivesArr.Push(std::move(prim));
					++exportedSubmeshCount;
					exportedVertexCount += static_cast<uint32_t>(localCount);
					exportedTriangleCount += static_cast<uint32_t>(localIndices.size() / 3u);
				}

				if (exportMorphs)
				{
					JNode weightsArr = JNode::MakeArray();
					JNode targetNames = JNode::MakeArray();
					for (size_t targetIdx = 0; targetIdx < model.MorphTargets.size(); ++targetIdx)
					{
						const WModelMorphTarget& mt = model.MorphTargets[targetIdx];
						if (mt.PositionDeltas.size() != model.Vertices.size())
							continue;
						targetNames.Push(JNode::MakeString(mt.Name));
						if (!model.DefaultMorphWeights.empty())
						{
							const float weightVal = targetIdx < model.DefaultMorphWeights.size()
								? model.DefaultMorphWeights[targetIdx] : 0.0f;
							weightsArr.Push(JNode::MakeFloat(weightVal));
						}
					}
					if (!weightsArr.ArrVal.empty())
						meshNode.Set("weights", std::move(weightsArr));
					if (!targetNames.ArrVal.empty())
					{
						JNode extras = JNode::MakeObject();
						extras.Set("targetNames", std::move(targetNames));
						meshNode.Set("extras", std::move(extras));
					}
				}
				meshNode.Set("primitives", std::move(primitivesArr));
				meshesArr.Push(std::move(meshNode));
			}

			if (exportedSubmeshCount == 0u)
			{
				if (error) *error = "model contains no valid triangle submeshes";
				return false;
			}

			JNode nodesArr = JNode::MakeArray();
			JNode sceneRootsArr = JNode::MakeArray();
			const bool hasExplicitNodes = !model.Nodes.empty();

			if (hasExplicitNodes)
			{
				std::vector<std::vector<uint32_t>> children(model.Nodes.size());
				for (size_t nodeIdx = 0; nodeIdx < model.Nodes.size(); ++nodeIdx)
				{
					const int32_t parentIdx = model.Nodes[nodeIdx].Parent;
					if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < model.Nodes.size()
						&& static_cast<size_t>(parentIdx) != nodeIdx)
					{
						children[static_cast<size_t>(parentIdx)].push_back(static_cast<uint32_t>(nodeIdx));
					}
					else
					{
						sceneRootsArr.Push(JNode::MakeUint(nodeIdx));
					}
				}
				for (size_t nodeIdx = 0; nodeIdx < model.Nodes.size(); ++nodeIdx)
				{
					const WModelNode& srcNode = model.Nodes[nodeIdx];
					JNode nodeObj = JNode::MakeObject();
					if (!srcNode.Name.empty())
						nodeObj.Set("name", JNode::MakeString(srcNode.Name));
					if (!children[nodeIdx].empty())
					{
						JNode chArr = JNode::MakeArray();
						for (uint32_t childIdx : children[nodeIdx])
							chArr.Push(JNode::MakeUint(childIdx));
						nodeObj.Set("children", std::move(chArr));
					}
					if (srcNode.MeshIndex >= 0 && static_cast<size_t>(srcNode.MeshIndex) < meshesArr.ArrVal.size())
					{
						nodeObj.Set("mesh", JNode::MakeInt(srcNode.MeshIndex));
						const int32_t skinIndex = meshRanges[static_cast<size_t>(srcNode.MeshIndex)].SkinIndex;
						if (exportSkins && skinIndex >= 0
							&& static_cast<size_t>(skinIndex) < model.Skins.size())
						{
							nodeObj.Set("skin", JNode::MakeInt(skinIndex));
						}
					}
					if (srcNode.Translation != glm::vec3(0.0f))
					{
						JNode trans = JNode::MakeArray();
						trans.Push(JNode::MakeFloat(srcNode.Translation.x));
						trans.Push(JNode::MakeFloat(srcNode.Translation.y));
						trans.Push(JNode::MakeFloat(srcNode.Translation.z));
						nodeObj.Set("translation", std::move(trans));
					}
					const glm::quat rot = glm::length(srcNode.Rotation) > 1e-6f
						? glm::normalize(srcNode.Rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					if (std::fabs(rot.x) > 1e-6f || std::fabs(rot.y) > 1e-6f
						|| std::fabs(rot.z) > 1e-6f || std::fabs(rot.w - 1.0f) > 1e-6f)
					{
						JNode rotArr = JNode::MakeArray();
						rotArr.Push(JNode::MakeFloat(rot.x));
						rotArr.Push(JNode::MakeFloat(rot.y));
						rotArr.Push(JNode::MakeFloat(rot.z));
						rotArr.Push(JNode::MakeFloat(rot.w));
						nodeObj.Set("rotation", std::move(rotArr));
					}
					if (srcNode.Scale != glm::vec3(1.0f))
					{
						JNode scArr = JNode::MakeArray();
						scArr.Push(JNode::MakeFloat(srcNode.Scale.x));
						scArr.Push(JNode::MakeFloat(srcNode.Scale.y));
						scArr.Push(JNode::MakeFloat(srcNode.Scale.z));
						nodeObj.Set("scale", std::move(scArr));
					}
					nodesArr.Push(std::move(nodeObj));
				}
			}
			else
			{
				for (size_t meshIdx = 0; meshIdx < meshesArr.ArrVal.size(); ++meshIdx)
				{
					JNode nodeObj = JNode::MakeObject();
					nodeObj.Set("name", JNode::MakeString("Node_" + std::to_string(meshIdx)));
					nodeObj.Set("mesh", JNode::MakeUint(meshIdx));
					if (exportSkins && meshRanges[meshIdx].SkinIndex >= 0
						&& static_cast<size_t>(meshRanges[meshIdx].SkinIndex) < model.Skins.size())
					{
						nodeObj.Set("skin", JNode::MakeInt(meshRanges[meshIdx].SkinIndex));
					}
					sceneRootsArr.Push(JNode::MakeUint(meshIdx));
					nodesArr.Push(std::move(nodeObj));
				}
			}

			JNode skinsArr = JNode::MakeArray();
			if (exportSkins)
			{
				for (size_t skinIdx = 0; skinIdx < model.Skins.size(); ++skinIdx)
				{
					const WModelSkin& srcSkin = model.Skins[skinIdx];
					if (srcSkin.JointNodes.empty())
						continue;
					std::vector<uint32_t> validJoints;
					std::vector<float> ibmFloats;
					validJoints.reserve(srcSkin.JointNodes.size());
					ibmFloats.reserve(srcSkin.JointNodes.size() * 16u);
					for (size_t jointIdx = 0; jointIdx < srcSkin.JointNodes.size(); ++jointIdx)
					{
						const uint32_t jointNode = srcSkin.JointNodes[jointIdx];
						if (jointNode >= nodesArr.ArrVal.size())
							continue;
						validJoints.push_back(jointNode);
						const glm::mat4 mat = jointIdx < srcSkin.InverseBindMatrices.size()
							? srcSkin.InverseBindMatrices[jointIdx] : glm::mat4(1.0f);
						const float* ptr = glm::value_ptr(mat);
						ibmFloats.insert(ibmFloats.end(), ptr, ptr + 16);
					}
					if (validJoints.empty())
						continue;

					const uint32_t ibmView = bin.AddBufferView(ibmFloats.data(),
						ibmFloats.size() * sizeof(float), 0u);
					const uint32_t ibmAcc = bin.AddAccessor(ibmView, kGltfComponentFloat,
						static_cast<uint32_t>(validJoints.size()), "MAT4");

					JNode skinObj = JNode::MakeObject();
					if (!srcSkin.Name.empty())
						skinObj.Set("name", JNode::MakeString(srcSkin.Name));
					skinObj.Set("inverseBindMatrices", JNode::MakeUint(ibmAcc));
					JNode jointsJson = JNode::MakeArray();
					for (uint32_t jNode : validJoints)
						jointsJson.Push(JNode::MakeUint(jNode));
					skinObj.Set("joints", std::move(jointsJson));
					skinsArr.Push(std::move(skinObj));
				}
			}

			size_t exportedMorphTargetCount = 0;
			if (exportMorphs)
			{
				for (const WModelMorphTarget& mt : model.MorphTargets)
					if (mt.PositionDeltas.size() == model.Vertices.size())
						++exportedMorphTargetCount;
			}

			JNode animsArr = JNode::MakeArray();
			if (options.IncludeAnimations && !model.Animations.empty() && hasExplicitNodes)
			{
				for (size_t animIdx = 0; animIdx < model.Animations.size(); ++animIdx)
				{
					const WModelAnimation& srcAnim = model.Animations[animIdx];
					JNode samplersArrJson = JNode::MakeArray();
					JNode channelsArrJson = JNode::MakeArray();

					for (const WModelAnimationChannel& channel : srcAnim.Channels)
					{
						if (channel.TargetNode >= nodesArr.ArrVal.size() || channel.Keys.empty())
							continue;
						std::vector<float> times;
						times.reserve(channel.Keys.size());
						float prevTime = 0.0f;
						for (size_t keyIdx = 0; keyIdx < channel.Keys.size(); ++keyIdx)
						{
							float sampleTime = std::max(0.0f, channel.Keys[keyIdx].Time);
							if (keyIdx > 0 && sampleTime < prevTime)
								sampleTime = prevTime;
							times.push_back(sampleTime);
							prevTime = sampleTime;
						}

						const uint32_t timeView = bin.AddBufferView(times.data(),
							times.size() * sizeof(float), 0u);
						const std::vector<double> minT { times.front() };
						const std::vector<double> maxT { times.back() };
						const uint32_t timeAcc = bin.AddAccessor(timeView, kGltfComponentFloat,
							static_cast<uint32_t>(times.size()), "SCALAR", &minT, &maxT);

						uint32_t outAcc = 0;
						const char* pathStr = "translation";
						if (channel.Path == WModelIO::WModelAnimationPath::Rotation)
						{
							pathStr = "rotation";
							std::vector<glm::vec4> vals;
							vals.reserve(channel.Keys.size());
							for (const WModelAnimationKey& key : channel.Keys)
							{
								const float len = glm::length(key.Value);
								vals.push_back((std::isfinite(len) && len > 1e-6f)
									? (key.Value / len) : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
							}
							outAcc = bin.AddVec4Accessor(vals, 0u);
						}
						else
						{
							pathStr = (channel.Path == WModelIO::WModelAnimationPath::Scale) ? "scale" : "translation";
							std::vector<glm::vec3> vals;
							vals.reserve(channel.Keys.size());
							for (const WModelAnimationKey& key : channel.Keys)
								vals.emplace_back(key.Value.x, key.Value.y, key.Value.z);
							const uint32_t valView = bin.AddBufferView(vals.data(),
								vals.size() * sizeof(glm::vec3), 0u);
							outAcc = bin.AddAccessor(valView, kGltfComponentFloat,
								static_cast<uint32_t>(vals.size()), "VEC3");
						}

						const uint32_t samplerIdx = static_cast<uint32_t>(samplersArrJson.ArrVal.size());
						JNode samplerObj = JNode::MakeObject();
						samplerObj.Set("input", JNode::MakeUint(timeAcc));
						samplerObj.Set("interpolation", JNode::MakeString("LINEAR"));
						samplerObj.Set("output", JNode::MakeUint(outAcc));
						samplersArrJson.Push(std::move(samplerObj));

						JNode targetObj = JNode::MakeObject();
						targetObj.Set("node", JNode::MakeUint(channel.TargetNode));
						targetObj.Set("path", JNode::MakeString(pathStr));

						JNode channelObj = JNode::MakeObject();
						channelObj.Set("sampler", JNode::MakeUint(samplerIdx));
						channelObj.Set("target", std::move(targetObj));
						channelsArrJson.Push(std::move(channelObj));
					}

					if (exportMorphs && exportedMorphTargetCount > 0u)
					{
						for (const WModelMorphAnimationChannel& morphCh : srcAnim.MorphChannels)
						{
							if (morphCh.TargetNode >= nodesArr.ArrVal.size() || morphCh.Times.empty()
								|| model.Nodes[morphCh.TargetNode].MeshIndex < 0
								|| morphCh.TargetCount == 0u)
							{
								continue;
							}
							std::vector<float> times = morphCh.Times;
							float prevTime = 0.0f;
							for (size_t keyIdx = 0; keyIdx < times.size(); ++keyIdx)
							{
								times[keyIdx] = std::max(0.0f, times[keyIdx]);
								if (keyIdx > 0 && times[keyIdx] < prevTime)
									times[keyIdx] = prevTime;
								prevTime = times[keyIdx];
							}
							const uint32_t timeView = bin.AddBufferView(times.data(),
								times.size() * sizeof(float), 0u);
							const std::vector<double> minT { times.front() };
							const std::vector<double> maxT { times.back() };
							const uint32_t timeAcc = bin.AddAccessor(timeView, kGltfComponentFloat,
								static_cast<uint32_t>(times.size()), "SCALAR", &minT, &maxT);

							std::vector<float> packedWeights(times.size() * exportedMorphTargetCount, 0.0f);
							const size_t copyTargets = std::min<size_t>(morphCh.TargetCount, exportedMorphTargetCount);
							for (size_t keyIdx = 0; keyIdx < times.size(); ++keyIdx)
							{
								for (size_t targetIdx = 0; targetIdx < copyTargets; ++targetIdx)
								{
									const size_t srcOffset = keyIdx * morphCh.TargetCount + targetIdx;
									if (srcOffset < morphCh.Weights.size())
										packedWeights[keyIdx * exportedMorphTargetCount + targetIdx] = morphCh.Weights[srcOffset];
								}
							}
							const uint32_t outView = bin.AddBufferView(packedWeights.data(),
								packedWeights.size() * sizeof(float), 0u);
							const uint32_t outAcc = bin.AddAccessor(outView, kGltfComponentFloat,
								static_cast<uint32_t>(packedWeights.size()), "SCALAR");

							const uint32_t samplerIdx = static_cast<uint32_t>(samplersArrJson.ArrVal.size());
							JNode samplerObj = JNode::MakeObject();
							samplerObj.Set("input", JNode::MakeUint(timeAcc));
							samplerObj.Set("interpolation", JNode::MakeString("LINEAR"));
							samplerObj.Set("output", JNode::MakeUint(outAcc));
							samplersArrJson.Push(std::move(samplerObj));

							JNode targetObj = JNode::MakeObject();
							targetObj.Set("node", JNode::MakeUint(morphCh.TargetNode));
							targetObj.Set("path", JNode::MakeString("weights"));

							JNode channelObj = JNode::MakeObject();
							channelObj.Set("sampler", JNode::MakeUint(samplerIdx));
							channelObj.Set("target", std::move(targetObj));
							channelsArrJson.Push(std::move(channelObj));
						}
					}

					if (!channelsArrJson.ArrVal.empty())
					{
						JNode animObj = JNode::MakeObject();
						animObj.Set("name", JNode::MakeString(
							srcAnim.Name.empty() ? ("Animation_" + std::to_string(animIdx)) : srcAnim.Name));
						animObj.Set("samplers", std::move(samplersArrJson));
						animObj.Set("channels", std::move(channelsArrJson));
						animsArr.Push(std::move(animObj));
					}
				}
			}

			if (!extensionsUsed.empty())
			{
				JNode extArr = JNode::MakeArray();
				for (const std::string& ext : extensionsUsed)
					extArr.Push(JNode::MakeString(ext));
				root.Set("extensionsUsed", std::move(extArr));
			}

			root.Set("scene", JNode::MakeUint(0));
			JNode sceneObj = JNode::MakeObject();
			sceneObj.Set("nodes", std::move(sceneRootsArr));
			JNode scenesArr = JNode::MakeArray();
			scenesArr.Push(std::move(sceneObj));
			root.Set("scenes", std::move(scenesArr));
			root.Set("nodes", std::move(nodesArr));
			root.Set("meshes", std::move(meshesArr));
			const uint32_t exportedMaterialCount = static_cast<uint32_t>(materialsArr.ArrVal.size());
			const uint32_t exportedTextureCount = static_cast<uint32_t>(imagesArr.ArrVal.size());
			const uint32_t exportedSkinCount = static_cast<uint32_t>(skinsArr.ArrVal.size());
			const uint32_t exportedAnimationCount = static_cast<uint32_t>(animsArr.ArrVal.size());

			if (!materialsArr.ArrVal.empty()) root.Set("materials", std::move(materialsArr));
			if (!texturesArr.ArrVal.empty()) root.Set("textures", std::move(texturesArr));
			if (!imagesArr.ArrVal.empty()) root.Set("images", std::move(imagesArr));
			if (!samplersArr.ArrVal.empty()) root.Set("samplers", std::move(samplersArr));
			if (!skinsArr.ArrVal.empty()) root.Set("skins", std::move(skinsArr));
			if (!animsArr.ArrVal.empty()) root.Set("animations", std::move(animsArr));

			bin.PadTo4();
			const std::string binFileName = outputPath.stem().string() + ".bin";
			JNode buffersArr = JNode::MakeArray();
			JNode bufObj = JNode::MakeObject();
			bufObj.Set("byteLength", JNode::MakeUint(bin.Data.size()));
			if (!binaryGlb)
				bufObj.Set("uri", JNode::MakeString(binFileName));
			buffersArr.Push(std::move(bufObj));
			root.Set("buffers", std::move(buffersArr));
			JNode bvArr = JNode::MakeArray();
			bvArr.ArrVal = std::move(bin.BufferViews);
			root.Set("bufferViews", std::move(bvArr));
			JNode accArr = JNode::MakeArray();
			accArr.ArrVal = std::move(bin.Accessors);
			root.Set("accessors", std::move(accArr));

			std::string jsonText;
			GltfJsonWriter::DumpNode(root, jsonText);

			if (binaryGlb)
			{
				while ((jsonText.size() & 3u) != 0u)
					jsonText.push_back(' ');
				const uint32_t jsonChunkLen = static_cast<uint32_t>(jsonText.size());
				const uint32_t binChunkLen = static_cast<uint32_t>(bin.Data.size());
				const uint32_t totalLen = 12u + 8u + jsonChunkLen + (binChunkLen > 0u ? (8u + binChunkLen) : 0u);

				std::vector<uint8_t> glb;
				glb.reserve(totalLen);
				AppendU32LE(glb, 0x46546C67u);
				AppendU32LE(glb, 2u);
				AppendU32LE(glb, totalLen);
				AppendU32LE(glb, jsonChunkLen);
				AppendU32LE(glb, 0x4E4F534Au);
				glb.insert(glb.end(), jsonText.begin(), jsonText.end());
				if (binChunkLen > 0u)
				{
					AppendU32LE(glb, binChunkLen);
					AppendU32LE(glb, 0x004E4942u);
					glb.insert(glb.end(), bin.Data.begin(), bin.Data.end());
				}
				if (!WriteAtomicFileBytes(outputPath, glb.data(), glb.size(), error))
					return false;
				writtenFiles.push_back(outputPath);
			}
			else
			{
				const std::filesystem::path binPath = outDir / binFileName;
				if (!WriteAtomicFileBytes(binPath, bin.Data.data(), bin.Data.size(), error))
					return false;
				writtenFiles.push_back(binPath);
				if (!WriteAtomicFileText(outputPath, jsonText, error))
					return false;
				writtenFiles.push_back(outputPath);
			}

			if (result)
			{
				result->OutputPath = outputPath;
				result->Format = binaryGlb ? ModelExportFormat::Glb : ModelExportFormat::Gltf;
				result->MeshCount = static_cast<uint32_t>(meshRanges.size());
				result->SubmeshCount = exportedSubmeshCount;
				result->VertexCount = exportedVertexCount;
				result->TriangleCount = exportedTriangleCount;
				result->MaterialCount = exportedMaterialCount;
				result->TextureCount = exportedTextureCount;
				result->SkinCount = exportedSkinCount;
				result->AnimationCount = exportedAnimationCount;
				result->WrittenFiles = std::move(writtenFiles);
				result->Warnings = std::move(warnings);
			}
			return true;
		}

		glm::mat4 ComputeNodeLocalMatrix(const WModelNode& node)
		{
			const glm::mat4 tr = glm::translate(glm::mat4(1.0f), node.Translation);
			const glm::quat rot = glm::length(node.Rotation) > 1e-6f
				? glm::normalize(node.Rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			const glm::mat4 ro = glm::mat4_cast(rot);
			const glm::mat4 sc = glm::scale(glm::mat4(1.0f), node.Scale);
			return tr * ro * sc;
		}

		std::vector<glm::mat4> ComputeNodeWorldMatrices(const std::vector<WModelNode>& nodes)
		{
			std::vector<glm::mat4> world(nodes.size(), glm::mat4(1.0f));
			std::vector<uint8_t> state(nodes.size(), 0u);
			auto eval = [&](auto& self, size_t idx) -> glm::mat4
			{
				if (idx >= nodes.size())
					return glm::mat4(1.0f);
				if (state[idx] == 2u)
					return world[idx];
				if (state[idx] == 1u)
					return glm::mat4(1.0f);
				state[idx] = 1u;
				const glm::mat4 local = ComputeNodeLocalMatrix(nodes[idx]);
				const int32_t parent = nodes[idx].Parent;
				if (parent >= 0 && static_cast<size_t>(parent) < nodes.size())
					world[idx] = self(self, static_cast<size_t>(parent)) * local;
				else
					world[idx] = local;
				state[idx] = 2u;
				return world[idx];
			};
			for (size_t idx = 0; idx < nodes.size(); ++idx)
				eval(eval, idx);
			return world;
		}

		bool ExportObjInternal(const WModelData& model, const std::filesystem::path& outputPath,
			const ModelExportOptions& options,
			const std::vector<std::filesystem::path>& searchRoots,
			ModelExportResult* result, std::string* error)
		{
			if (model.Vertices.empty() || model.Indices.empty())
			{
				if (error) *error = "model contains no vertices or triangle indices";
				return false;
			}
			const std::vector<WModelMeshRange> meshRanges = CollectMeshRanges(model);
			if (meshRanges.empty())
			{
				if (error) *error = "model contains no meshes or submeshes";
				return false;
			}

			std::vector<std::string> warnings;
			if (options.IncludeAnimations && !model.Animations.empty())
				warnings.push_back("OBJ format does not support animations; exported static pose");
			if (options.IncludeSkins && !model.Skins.empty())
				warnings.push_back("OBJ format does not support skeletal skinning; exported bind-pose geometry");

			const std::filesystem::path outDir = outputPath.parent_path();
			const std::string stem = SanitizeFilenameStem(outputPath.stem().string(), "model");
			const std::string mtlFileName = stem + ".mtl";
			const std::filesystem::path mtlPath = outDir / mtlFileName;
			const std::string texSubdirName = options.TextureSubdir.empty() ? "textures" : options.TextureSubdir;
			const std::filesystem::path texDir = outDir / texSubdirName;

			std::vector<std::filesystem::path> writtenFiles;
			std::vector<std::string> matNames(model.MaterialSlots.size());
			std::unordered_set<std::string> usedMatNames;
			std::unordered_map<std::string, std::string> exportedTexRel;
			std::unordered_set<std::string> usedTexFiles;
			uint32_t exportedTextureCount = 0;

			auto exportObjTexture = [&](const std::string& texPath) -> std::string
			{
				if (!options.IncludeTextures || texPath.empty())
					return {};
				const std::string normTex = NormalizeSlashes(texPath);
				const auto it = exportedTexRel.find(normTex);
				if (it != exportedTexRel.end())
					return it->second;

				std::vector<uint8_t> imageBytes;
				TextureExportFormat outFmt = TextureExportFormat::Png;
				std::string texError;
				if (!ReadTextureExportBytes(normTex, TextureExportFormat::Auto, 92,
					imageBytes, &outFmt, nullptr, nullptr, &texError, searchRoots))
				{
					warnings.push_back("skipped texture '" + normTex + "': " + texError);
					return {};
				}
				const char* ext = TextureExportFormatExtension(outFmt);
				const std::string base = SanitizeFilenameStem(
					std::filesystem::path(normTex).stem().string(), "texture");
				std::string fileName = base + ext;
				uint32_t suffix = 1u;
				while (usedTexFiles.count(fileName) != 0u)
					fileName = base + "_" + std::to_string(suffix++) + ext;
				usedTexFiles.insert(fileName);
				const std::filesystem::path diskPath = texDir / fileName;
				std::string writeErr;
				if (!WriteAtomicFileBytes(diskPath, imageBytes.data(), imageBytes.size(), &writeErr))
				{
					warnings.push_back("cannot write texture '" + diskPath.generic_string() + "': " + writeErr);
					return {};
				}
				writtenFiles.push_back(diskPath);
				++exportedTextureCount;
				const std::string rel = texSubdirName + "/" + fileName;
				exportedTexRel.emplace(normTex, rel);
				return rel;
			};

			std::ostringstream mtl;
			uint32_t exportedMaterials = 0;
			if (options.IncludeMaterials && !model.MaterialSlots.empty())
			{
				mtl << "# Exported by WorldEngine ModelExporter\n";
				for (size_t slotIdx = 0; slotIdx < model.MaterialSlots.size(); ++slotIdx)
				{
					const std::string& slotPath = model.MaterialSlots[slotIdx];
					MaterialDesc desc;
					desc.Name = slotPath.empty()
						? ("material_" + std::to_string(slotIdx))
						: std::filesystem::path(slotPath).stem().string();
					if (!slotPath.empty())
					{
						std::string matError;
						if (!LoadMaterialDescRecursive(slotPath, searchRoots, 0, desc, matError))
							warnings.push_back("material slot #" + std::to_string(slotIdx) + ": " + matError);
					}
					std::string mName = SanitizeFilenameStem(desc.Name, "material_" + std::to_string(slotIdx));
					uint32_t suffix = 1u;
					while (usedMatNames.count(mName) != 0u)
						mName = SanitizeFilenameStem(desc.Name, "material") + "_" + std::to_string(suffix++);
					usedMatNames.insert(mName);
					matNames[slotIdx] = mName;

					const float rough = std::clamp(desc.Roughness, 0.04f, 1.0f);
					const float ns = std::clamp(2.0f / (rough * rough) - 2.0f, 1.0f, 1000.0f);
					mtl << "newmtl " << mName << "\n"
						<< "Ka 0.0 0.0 0.0\n"
						<< "Kd " << desc.BaseColor.r << " " << desc.BaseColor.g << " " << desc.BaseColor.b << "\n"
						<< "Ke " << desc.Emissive.r << " " << desc.Emissive.g << " " << desc.Emissive.b << "\n"
						<< "Ns " << ns << "\n"
						<< "Pr " << rough << "\n"
						<< "Pm " << std::clamp(desc.Metallic, 0.0f, 1.0f) << "\n"
						<< "d " << std::clamp(desc.BaseColor.a, 0.0f, 1.0f) << "\n"
						<< "illum 2\n";

					const std::string kdMap = exportObjTexture(desc.AlbedoTexture);
					if (!kdMap.empty()) mtl << "map_Kd " << kdMap << "\n";
					const std::string bumpMap = exportObjTexture(desc.NormalTexture);
					if (!bumpMap.empty()) mtl << "map_Bump " << bumpMap << "\n";
					const std::string keMap = exportObjTexture(desc.EmissiveTexture);
					if (!keMap.empty()) mtl << "map_Ke " << keMap << "\n";
					const std::string mrMap = exportObjTexture(desc.MetallicRoughnessTexture);
					if (!mrMap.empty()) mtl << "map_Ns " << mrMap << "\n";
					mtl << "\n";
					++exportedMaterials;
				}
			}

			struct MeshInstance
			{
				uint32_t MeshIndex = 0;
				glm::mat4 Transform { 1.0f };
				std::string Name;
			};
			std::vector<MeshInstance> instances;
			if (!model.Nodes.empty())
			{
				const std::vector<glm::mat4> worldMats = ComputeNodeWorldMatrices(model.Nodes);
				for (size_t nodeIdx = 0; nodeIdx < model.Nodes.size(); ++nodeIdx)
				{
					const WModelNode& node = model.Nodes[nodeIdx];
					if (node.MeshIndex >= 0 && static_cast<size_t>(node.MeshIndex) < meshRanges.size())
					{
						const std::string instName = node.Name.empty()
							? ("Mesh_" + std::to_string(node.MeshIndex))
							: SanitizeFilenameStem(node.Name, "Mesh");
						instances.push_back({ static_cast<uint32_t>(node.MeshIndex), worldMats[nodeIdx], instName });
					}
				}
			}
			if (instances.empty())
			{
				for (size_t meshIdx = 0; meshIdx < meshRanges.size(); ++meshIdx)
					instances.push_back({ static_cast<uint32_t>(meshIdx), glm::mat4(1.0f),
						"Mesh_" + std::to_string(meshIdx) });
			}

			std::ostringstream obj;
			obj << "# Exported by WorldEngine ModelExporter\n";
			if (exportedMaterials > 0u)
				obj << "mtllib " << mtlFileName << "\n";

			uint64_t nextObjVertex = 1ull;
			uint32_t exportedSubmeshes = 0;
			uint32_t exportedVertices = 0;
			uint32_t exportedTriangles = 0;

			for (const MeshInstance& inst : instances)
			{
				const WModelMeshRange& range = meshRanges[inst.MeshIndex];
				const bool isSkinnedMesh = range.SkinIndex >= 0;
				const glm::mat4 worldMat = isSkinnedMesh ? glm::mat4(1.0f) : inst.Transform;
				const glm::mat3 normalMat = glm::transpose(glm::inverse(glm::mat3(worldMat)));
				obj << "o " << inst.Name << "\n";

				const uint32_t endSubmesh = std::min<uint32_t>(
					range.FirstSubmesh + range.SubmeshCount,
					static_cast<uint32_t>(model.Submeshes.size()));
				for (uint32_t subIdx = range.FirstSubmesh; subIdx < endSubmesh; ++subIdx)
				{
					const WModelSubmesh& submesh = model.Submeshes[subIdx];
					if (submesh.IndexCount < 3u
						|| static_cast<uint64_t>(submesh.IndexOffset) + submesh.IndexCount > model.Indices.size())
					{
						continue;
					}

					if (options.IncludeMaterials && submesh.MaterialSlot >= 0
						&& static_cast<size_t>(submesh.MaterialSlot) < matNames.size()
						&& !matNames[static_cast<size_t>(submesh.MaterialSlot)].empty())
					{
						obj << "usemtl " << matNames[static_cast<size_t>(submesh.MaterialSlot)] << "\n";
					}

					std::unordered_map<uint32_t, uint64_t> remap;
					std::vector<uint32_t> orderedGlobals;
					std::vector<uint64_t> faceCorners;
					faceCorners.reserve(submesh.IndexCount);

					for (uint32_t idxPos = 0; idxPos < submesh.IndexCount; ++idxPos)
					{
						const uint32_t gv = model.Indices[submesh.IndexOffset + idxPos];
						if (gv >= model.Vertices.size())
						{
							if (error)
								*error = "submesh index out of range (" + std::to_string(gv) + ")";
							return false;
						}
						auto found = remap.find(gv);
						if (found == remap.end())
						{
							const uint64_t oneBased = nextObjVertex++;
							remap.emplace(gv, oneBased);
							orderedGlobals.push_back(gv);
							faceCorners.push_back(oneBased);
						}
						else
						{
							faceCorners.push_back(found->second);
						}
					}

					for (uint32_t gv : orderedGlobals)
					{
						const WModelVertex& vert = model.Vertices[gv];
						const glm::vec3 pos = glm::vec3(worldMat * glm::vec4(vert.Position, 1.0f));
						const glm::vec3 rawN = normalMat * vert.Normal;
						const float nLen = glm::length(rawN);
						const glm::vec3 norm = (std::isfinite(nLen) && nLen > 1e-6f)
							? (rawN / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);
						obj << "v " << pos.x << " " << pos.y << " " << pos.z << "\n"
							<< "vt " << vert.TexCoord.x << " " << (1.0f - vert.TexCoord.y) << "\n"
							<< "vn " << norm.x << " " << norm.y << " " << norm.z << "\n";
					}

					for (size_t tri = 0; tri + 2u < faceCorners.size(); tri += 3u)
					{
						const uint64_t vertA = faceCorners[tri];
						const uint64_t vertB = faceCorners[tri + 1u];
						const uint64_t vertC = faceCorners[tri + 2u];
						obj << "f " << vertA << "/" << vertA << "/" << vertA << " "
							<< vertB << "/" << vertB << "/" << vertB << " "
							<< vertC << "/" << vertC << "/" << vertC << "\n";
						++exportedTriangles;
					}

					exportedVertices += static_cast<uint32_t>(orderedGlobals.size());
					++exportedSubmeshes;
				}
			}

			if (exportedMaterials > 0u)
			{
				if (!WriteAtomicFileText(mtlPath, mtl.str(), error))
					return false;
				writtenFiles.push_back(mtlPath);
			}

			if (!WriteAtomicFileText(outputPath, obj.str(), error))
				return false;
			writtenFiles.push_back(outputPath);

			if (result)
			{
				result->OutputPath = outputPath;
				result->Format = ModelExportFormat::Obj;
				result->MeshCount = static_cast<uint32_t>(instances.size());
				result->SubmeshCount = exportedSubmeshes;
				result->VertexCount = exportedVertices;
				result->TriangleCount = exportedTriangles;
				result->MaterialCount = exportedMaterials;
				result->TextureCount = exportedTextureCount;
				result->SkinCount = 0;
				result->AnimationCount = 0;
				result->WrittenFiles = std::move(writtenFiles);
				result->Warnings = std::move(warnings);
			}
			return true;
		}
	}

	ModelExportFormat InferModelExportFormat(const std::filesystem::path& outputPath,
		ModelExportFormat fallback)
	{
		const std::string ext = ToLowerAscii(outputPath.extension().string());
		if (ext == ".glb") return ModelExportFormat::Glb;
		if (ext == ".gltf") return ModelExportFormat::Gltf;
		if (ext == ".obj") return ModelExportFormat::Obj;
		return fallback == ModelExportFormat::Auto ? ModelExportFormat::Glb : fallback;
	}

	const char* ModelExportFormatExtension(ModelExportFormat format)
	{
		switch (format)
		{
			case ModelExportFormat::Gltf: return ".gltf";
			case ModelExportFormat::Obj: return ".obj";
			case ModelExportFormat::Auto:
			case ModelExportFormat::Glb:
			default:
				return ".glb";
		}
	}

	bool ExportWModelData(const WModelData& model, const std::filesystem::path& outputPath,
		const ModelExportOptions& options, ModelExportResult* result, std::string* error)
	{
		const ModelExportFormat format = options.Format == ModelExportFormat::Auto
			? InferModelExportFormat(outputPath, ModelExportFormat::Glb)
			: options.Format;

		std::vector<std::filesystem::path> searchRoots;
		CollectInferredContentRoots(model.Meta.SourcePath, options.SearchRoots, searchRoots);

		switch (format)
		{
			case ModelExportFormat::Glb:
				return ExportGltfInternal(model, outputPath, true, options, searchRoots, result, error);
			case ModelExportFormat::Gltf:
				return ExportGltfInternal(model, outputPath, false, options, searchRoots, result, error);
			case ModelExportFormat::Obj:
				return ExportObjInternal(model, outputPath, options, searchRoots, result, error);
			default:
				if (error) *error = "unsupported model export format";
				return false;
		}
	}

	bool ExportModelFile(const std::string& sourcePathOrLogical,
		const std::filesystem::path& outputPath,
		const ModelExportOptions& options, ModelExportResult* result, std::string* error)
	{
		if (sourcePathOrLogical.empty())
		{
			if (error) *error = "source model path is empty";
			return false;
		}
		WModelData model;
		std::string readError;
		if (!WModelIO::ReadFile(sourcePathOrLogical, model, &readError))
		{
			if (error) *error = readError.empty() ? ("cannot read '" + sourcePathOrLogical + "'") : readError;
			return false;
		}

		ModelExportOptions resolvedOptions = options;
		CollectInferredContentRoots(sourcePathOrLogical, options.SearchRoots, resolvedOptions.SearchRoots);

		const ModelExportFormat format = resolvedOptions.Format == ModelExportFormat::Auto
			? InferModelExportFormat(outputPath, ModelExportFormat::Glb)
			: resolvedOptions.Format;

		switch (format)
		{
			case ModelExportFormat::Glb:
				return ExportGltfInternal(model, outputPath, true, resolvedOptions,
					resolvedOptions.SearchRoots, result, error);
			case ModelExportFormat::Gltf:
				return ExportGltfInternal(model, outputPath, false, resolvedOptions,
					resolvedOptions.SearchRoots, result, error);
			case ModelExportFormat::Obj:
				return ExportObjInternal(model, outputPath, resolvedOptions,
					resolvedOptions.SearchRoots, result, error);
			default:
				if (error) *error = "unsupported model export format";
				return false;
		}
	}
}
