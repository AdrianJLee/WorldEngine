#define GLM_ENABLE_EXPERIMENTAL

#include "wldpch.h"
#include "World/Asset/GltfImporter.h"
#include "World/Asset/FbxImporter.h"
#include "World/Asset/ObjImporter.h"

#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Core/AssetId.h"
#include "World/Core/Log.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <cgltf.h>

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <chrono>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace
{
	uint64_t Fnv1a64AssetIdentity(const std::string& logicalPath)
	{
		uint64_t hash = 1469598103934665603ull;
		const std::string seed = "asset:" + logicalPath;
		for (const char c : seed)
		{
			hash ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
			hash *= 1099511628211ull;
		}
		return hash == 0ull ? 1ull : hash;
	}
}
namespace World::Asset
{
	namespace
	{
		const char* kSupportedRequiredExtensions[] = {
			"KHR_mesh_quantization",
		};

		std::string SanitizeName(const std::string& raw, const std::string& fallback)
		{
			std::string out;
			out.reserve(raw.size());
			for (const char character : raw)
			{
				const unsigned char value = static_cast<unsigned char>(character);
				out.push_back((std::isalnum(value) || character == '_' || character == '-') ? character : '_');
			}
			return out.empty() ? fallback : out;
		}

		float LinearToSrgb(float value)
		{
			if (!(value > 0.0f))
				return 0.0f;
			return std::pow(value, 1.0f / 2.2f);
		}

		glm::vec4 LinearToSrgb4(const cgltf_float* rgba)
		{
			return { LinearToSrgb(rgba[0]), LinearToSrgb(rgba[1]), LinearToSrgb(rgba[2]), rgba[3] };
		}

		glm::vec3 LinearToSrgb3(const cgltf_float* rgb)
		{
			return { LinearToSrgb(rgb[0]), LinearToSrgb(rgb[1]), LinearToSrgb(rgb[2]) };
		}

		std::string ExtensionFromMime(const char* mime)
		{
			if (!mime)
				return {};
			const std::string value = mime;
			if (value == "image/png")
				return "png";
			if (value == "image/jpeg")
				return "jpg";
			return {};
		}

		std::string ExtensionFromUri(const std::string& uri)
		{
			const size_t dot = uri.find_last_of('.');
			if (dot == std::string::npos)
				return {};
			std::string extension = uri.substr(dot + 1);
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			if (extension == "jpeg")
				extension = "jpg";
			return extension;
		}

		bool WriteFileBytes(const std::filesystem::path& path, const void* bytes, size_t size, std::string* error)
		{
			std::error_code ec;
			if (!path.parent_path().empty())
				std::filesystem::create_directories(path.parent_path(), ec);
			const std::filesystem::path temporary = path.string() + ".tmp";
			{
				std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
				if (!file)
				{
					if (error) *error = "cannot write " + temporary.string();
					return false;
				}
				if (size > 0)
					file.write(static_cast<const char*>(bytes), static_cast<std::streamsize>(size));
				file.close();
				if (!file)
				{
					if (error) *error = "write failed: " + temporary.string();
					std::filesystem::remove(temporary, ec);
					return false;
				}
			}
			std::filesystem::rename(temporary, path, ec);
			if (ec)
			{
				if (error) *error = "cannot replace " + path.string() + ": " + ec.message();
				std::filesystem::remove(temporary, ec);
				return false;
			}
			return true;
		}

		struct ImagePayload
		{
			std::vector<uint8_t> Bytes;
			std::string Extension;
		};

		bool ReadImagePayload(const std::filesystem::path& sourceDirectory, const cgltf_image& image,
			ImagePayload& out, std::string& why)
		{
			out = ImagePayload {};
			if (image.buffer_view != nullptr)
			{
				const cgltf_buffer_view& view = *image.buffer_view;
				if (view.buffer == nullptr || view.buffer->data == nullptr)
				{
					why = "embedded image buffer was not loaded";
					return false;
				}
				const auto* begin = static_cast<const uint8_t*>(view.buffer->data) + view.offset;
				out.Bytes.assign(begin, begin + view.size);
				out.Extension = ExtensionFromMime(image.mime_type);
				if (out.Extension.empty())
					out.Extension = ExtensionFromUri(image.name ? image.name : "");
				if (out.Extension.empty())
				{
					why = "embedded image has no supported mime type (expected image/png or image/jpeg)";
					return false;
				}
			}
			else if (image.uri != nullptr)
			{
				std::string uri = image.uri;
				if (uri.rfind("data:", 0) == 0)
				{
					why = "image data URI is not supported (use an external file or a bufferView)";
					return false;
				}
				std::vector<char> decoded(uri.begin(), uri.end());
				decoded.push_back('\0');
				const cgltf_size length = cgltf_decode_uri(decoded.data());
				uri.assign(decoded.data(), length);

				out.Extension = ExtensionFromUri(uri);
				if (out.Extension.empty())
					out.Extension = ExtensionFromMime(image.mime_type);
				const std::filesystem::path resolved = sourceDirectory / std::filesystem::path(uri);
				std::ifstream file(resolved, std::ios::binary | std::ios::ate);
				if (!file)
				{
					why = "cannot open image '" + resolved.string() + "'";
					return false;
				}
				const std::streamoff size = file.tellg();
				if (size > 0)
				{
					file.seekg(0);
					out.Bytes.resize(static_cast<size_t>(size));
					if (!file.read(reinterpret_cast<char*>(out.Bytes.data()), size))
						out.Bytes.clear();
				}
			}
			else
			{
				why = "image has neither uri nor bufferView";
				return false;
			}

			if (out.Bytes.empty())
			{
				why = "image payload is empty";
				return false;
			}
			if (out.Extension != "png" && out.Extension != "jpg")
			{
				why = "unsupported image format '" + out.Extension + "' (expected png or jpg)";
				return false;
			}
			return true;
		}

		bool IsSupportedRequiredExtension(const char* name)
		{
			for (const char* supported : kSupportedRequiredExtensions)
				if (std::strcmp(name, supported) == 0)
					return true;
			return false;
		}

		const char* kKnownOptionalExtensions[] = {
			"KHR_materials_clearcoat",
			"KHR_materials_sheen",
			"KHR_materials_anisotropy",
			"KHR_materials_transmission",
			"KHR_materials_volume",
			"KHR_materials_emissive_strength",
		};

		bool IsKnownExtension(const char* name)
		{
			if (IsSupportedRequiredExtension(name))
				return true;
			for (const char* known : kKnownOptionalExtensions)
				if (std::strcmp(name, known) == 0)
					return true;
			return false;
		}

		WModelBounds ComputeBounds(const std::vector<glm::vec3>& positions)
		{
			WModelBounds bounds;
			if (positions.empty())
				return bounds;
			glm::vec3 min(std::numeric_limits<float>::max());
			glm::vec3 max(std::numeric_limits<float>::lowest());
			for (const glm::vec3& position : positions)
			{
				min = glm::min(min, position);
				max = glm::max(max, position);
			}
			bounds.Min = min;
			bounds.Max = max;
			return bounds;
		}

		WModelBounds ComputeBounds(const std::vector<WModelVertex>& vertices)
		{
			WModelBounds bounds;
			if (vertices.empty())
				return bounds;
			glm::vec3 min(std::numeric_limits<float>::max());
			glm::vec3 max(std::numeric_limits<float>::lowest());
			for (const WModelVertex& vertex : vertices)
			{
				min = glm::min(min, vertex.Position);
				max = glm::max(max, vertex.Position);
			}
			bounds.Min = min;
			bounds.Max = max;
			return bounds;
		}

		void GenerateFaceNormals(const std::vector<glm::vec3>& positions,
			const std::vector<uint32_t>& indices, std::vector<glm::vec3>& normals)
		{
			normals.assign(positions.size(), glm::vec3(0.0f));
			for (size_t index = 0; index + 2 < indices.size(); index += 3)
			{
				const glm::vec3& a = positions[indices[index]];
				const glm::vec3& b = positions[indices[index + 1]];
				const glm::vec3& c = positions[indices[index + 2]];
				const glm::vec3 faceNormal = glm::cross(b - a, c - a);
				normals[indices[index]] += faceNormal;
				normals[indices[index + 1]] += faceNormal;
				normals[indices[index + 2]] += faceNormal;
			}
			for (glm::vec3& normal : normals)
			{
				if (glm::length(normal) > 1e-8f)
					normal = glm::normalize(normal);
				else
					normal = glm::vec3(0.0f, 1.0f, 0.0f);
			}
		}

		const cgltf_accessor* FindAttribute(const cgltf_primitive& primitive,
			cgltf_attribute_type type, cgltf_int index)
		{
			for (cgltf_size i = 0; i < primitive.attributes_count; ++i)
				if (primitive.attributes[i].type == type && primitive.attributes[i].index == index)
					return primitive.attributes[i].data;
			return nullptr;
		}

		bool ReadVec3(const cgltf_accessor& accessor, cgltf_size index, glm::vec3& out)
		{
			cgltf_float values[3] = { 0.0f, 0.0f, 0.0f };
			if (!cgltf_accessor_read_float(&accessor, index, values, 3))
				return false;
			out = { values[0], values[1], values[2] };
			return true;
		}

		bool ReadVec2(const cgltf_accessor& accessor, cgltf_size index, glm::vec2& out)
		{
			cgltf_float values[2] = { 0.0f, 0.0f };
			if (!cgltf_accessor_read_float(&accessor, index, values, 2))
				return false;
			out = { values[0], values[1] };
			return true;
		}

		bool ReadVec4(const cgltf_accessor& accessor, cgltf_size index, glm::vec4& out)
		{
			cgltf_float values[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			const cgltf_size comps = accessor.type == cgltf_type_vec3 ? 3u : 4u;
			if (!cgltf_accessor_read_float(&accessor, index, values, comps))
				return false;
			out = { values[0], values[1], values[2], comps == 3u ? 1.0f : values[3] };
			return true;
		}

		const cgltf_accessor* FindMorphAttribute(const cgltf_morph_target& target,
			cgltf_attribute_type type, cgltf_int index = 0)
		{
			for (cgltf_size i = 0; i < target.attributes_count; ++i)
				if (target.attributes[i].type == type && target.attributes[i].index == index)
					return target.attributes[i].data;
			return nullptr;
		}

		uint64_t Fnv1a64(const void* data, size_t size)
		{
			uint64_t hash = 14695981039346656037ULL;
			const auto* bytes = static_cast<const uint8_t*>(data);
			for (size_t index = 0; index < size; ++index)
			{
				hash ^= bytes[index];
				hash *= 1099511628211ULL;
			}
			return hash;
		}

		//
		//
		std::string FindReusableFile(const std::filesystem::path& contentRoot,
			const std::vector<std::string>& logicalDirectories, const std::string& extension,
			const std::vector<uint8_t>& data)
		{
			if (contentRoot.empty() || data.empty())
				return {};
			const uint64_t hash = Fnv1a64(data.data(), data.size());
			for (const std::string& directory : logicalDirectories)
			{
				if (directory.empty())
					continue;
				std::error_code ec;
				const std::filesystem::path dir = contentRoot / std::filesystem::path(directory);
				std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec);
				if (ec)
					continue;
				for (const std::filesystem::directory_entry& entry : it)
				{
					std::error_code typeError;
					if (!entry.is_regular_file(typeError))
						continue;
					if (entry.path().extension().string() != extension)
						continue;
					std::error_code sizeError;
					const uintmax_t size = entry.file_size(sizeError);
					if (sizeError || size != data.size())
						continue;
					std::ifstream file(entry.path(), std::ios::binary);
					if (!file)
						continue;
					std::vector<uint8_t> candidate(static_cast<size_t>(size));
					if (!candidate.empty() && !file.read(reinterpret_cast<char*>(candidate.data()), static_cast<std::streamsize>(size)))
						continue;
					if (candidate.size() != data.size()
						|| Fnv1a64(candidate.data(), candidate.size()) != hash)
						continue;
					std::error_code relativeError;
					const std::filesystem::path relative =
						std::filesystem::relative(entry.path(), contentRoot, relativeError);
					if (relativeError || relative.empty())
						continue;
					return relative.generic_string();
				}
			}
			return {};
		}

		std::string FindReusableTextureAsset(const std::filesystem::path& contentRoot,
			const std::vector<std::string>& logicalDirectories, const TextureImportSettings& expected,
			const std::vector<uint8_t>& imagePayloadBytes)
		{
			if (contentRoot.empty() || imagePayloadBytes.empty())
				return {};
			const TextureCompression expectedComp = expected.EffectiveCompression();
			const bool expectedSrgb = expected.EffectiveSrgb();
			for (const std::string& directory : logicalDirectories)
			{
				if (directory.empty())
					continue;
				std::error_code ec;
				const std::filesystem::path dir = contentRoot / std::filesystem::path(directory);
				std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec);
				if (ec)
					continue;
				for (const std::filesystem::directory_entry& entry : it)
				{
					std::error_code typeError;
					if (!entry.is_regular_file(typeError))
						continue;
					if (entry.path().extension().string() != ".wtex")
						continue;
					TextureAssetFile candidate;
					std::string err;
					if (!LoadTextureAssetFile(entry.path(), candidate, err))
						continue;
					if (candidate.Payload != imagePayloadBytes)
						continue;
					if (candidate.Settings.Usage != expected.Usage
						|| candidate.Settings.EffectiveCompression() != expectedComp
						|| candidate.Settings.EffectiveSrgb() != expectedSrgb)
						continue;
					std::error_code relativeError;
					const std::filesystem::path relative =
						std::filesystem::relative(entry.path(), contentRoot, relativeError);
					if (relativeError || relative.empty())
						continue;
					return relative.generic_string();
				}
			}
			return {};
		}

		bool ReadSourceBytes(const std::string& sourcePath, std::vector<uint8_t>& out)
		{
			std::ifstream file(sourcePath, std::ios::binary | std::ios::ate);
			if (!file)
				return false;
			const std::streamoff size = file.tellg();
			if (size < 0)
				return false;
			file.seekg(0);
			out.resize(static_cast<size_t>(size));
			if (size > 0 && !file.read(reinterpret_cast<char*>(out.data()), size))
			{
				out.clear();
				return false;
			}
			return true;
		}
	}

	bool GltfImporter::ImportAsBytes(const std::string& sourcePath,
		const ModelImportSettings& settings, GltfImportMetadata& metadata,
		GltfImportBytesResult* result, std::string* error)
	{
		if (result)
			*result = GltfImportBytesResult {};
		const auto fail = [error](const std::string& message)
		{
			if (error) *error = message;
			return false;
		};
		const auto warn = [](std::vector<std::string>& warnings, const std::string& message)
		{
			warnings.push_back(message);
			WLD_CORE_WARN("[gltf] {0}", message);
		};

		if (sourcePath.empty())
			return fail("glTF import failed: source path is empty");
		metadata.Settings = settings;
		std::error_code ec;
		if (!std::filesystem::is_regular_file(std::filesystem::path(sourcePath), ec))
			return fail("glTF import failed: source file not found: " + sourcePath);

		std::vector<uint8_t> sourceBytes;
		if (!ReadSourceBytes(sourcePath, sourceBytes))
			return fail("glTF import failed: cannot read source file: " + sourcePath);
		const uint64_t sourceFingerprint = Fnv1a64(sourceBytes.data(), sourceBytes.size());

		cgltf_options options {};
		cgltf_data* data = nullptr;
		const cgltf_result parseResult = cgltf_parse(&options, sourceBytes.data(), sourceBytes.size(), &data);
		if (parseResult != cgltf_result_success || data == nullptr)
			return fail("glTF import failed: cannot parse '" + sourcePath + "' (cgltf code "
				+ std::to_string(static_cast<int>(parseResult)) + ")");
		struct DataGuard
		{
			cgltf_data* Data;
			~DataGuard() { if (Data) cgltf_free(Data); }
		} guard { data };

		std::vector<std::string> warnings;

		for (cgltf_size index = 0; index < data->accessors_count; ++index)
			if (data->accessors[index].is_sparse)
				return fail("glTF import failed: unsupported feature: sparse accessor #" + std::to_string(index));
		for (cgltf_size index = 0; index < data->meshes_count; ++index)
		{
			for (cgltf_size primitive = 0; primitive < data->meshes[index].primitives_count; ++primitive)
			{
				const cgltf_primitive& source = data->meshes[index].primitives[primitive];
				if (source.has_draco_mesh_compression)
					return fail("glTF import failed: unsupported feature: Draco compression (mesh #"
						+ std::to_string(index) + " primitive #" + std::to_string(primitive) + ")");
			}
		}
		for (cgltf_size index = 0; index < data->textures_count; ++index)
			if (data->textures[index].has_basisu || data->textures[index].basisu_image != nullptr)
				return fail("glTF import failed: unsupported feature: KTX2/Basis textures (texture #"
					+ std::to_string(index) + ")");
		for (cgltf_size index = 0; index < data->extensions_required_count; ++index)
			if (!IsSupportedRequiredExtension(data->extensions_required[index]))
				return fail(std::string("glTF import failed: unsupported required extension '")
					+ data->extensions_required[index] + "'");
		for (cgltf_size index = 0; index < data->extensions_used_count; ++index)
			if (!IsKnownExtension(data->extensions_used[index]))
				warn(warnings, std::string("extension '") + data->extensions_used[index]
					+ "' is not supported by D5 and was ignored");

		if (data->meshes_count == 0)
			return fail("glTF import failed: the file contains no meshes");

		const cgltf_result bufferResult = cgltf_load_buffers(&options, data, sourcePath.c_str());
		if (bufferResult != cgltf_result_success)
			return fail("glTF import failed: cannot load buffers (missing external .bin or bad data URI; cgltf code "
				+ std::to_string(static_cast<int>(bufferResult)) + ")");

		struct SkinVertexData
		{
			std::vector<glm::vec4> Joints;
			std::vector<glm::vec4> Weights;
			std::vector<glm::vec4> Joints1;
			std::vector<glm::vec4> Weights1;
			bool HasSkin8 = false;
		};
		const auto readSkinVertices = [&fail, &warn](const cgltf_primitive& primitive,
			const std::string& label, SkinVertexData& out,
			std::vector<std::string>& warnings) -> bool
		{
			out = SkinVertexData {};
			const cgltf_accessor* joints = FindAttribute(primitive, cgltf_attribute_type_joints, 0);
			const cgltf_accessor* weights = FindAttribute(primitive, cgltf_attribute_type_weights, 0);
			if (joints == nullptr || weights == nullptr)
				return fail("glTF import failed: " + label
					+ " is bound to a skin but is missing JOINTS_0 or WEIGHTS_0");
			if (joints->type != cgltf_type_vec4)
				return fail("glTF import failed: " + label + " JOINTS_0 must be VEC4");
			if (joints->component_type != cgltf_component_type_r_8u
				&& joints->component_type != cgltf_component_type_r_16u)
				return fail("glTF import failed: " + label
					+ " JOINTS_0 must use unsigned byte or unsigned short components");
			if (weights->type != cgltf_type_vec4 || weights->component_type != cgltf_component_type_r_32f)
			{
				const bool normalizedInteger = (weights->component_type == cgltf_component_type_r_8u
					|| weights->component_type == cgltf_component_type_r_16u) && weights->normalized != 0;
				if (weights->type != cgltf_type_vec4 || !normalizedInteger)
					return fail("glTF import failed: " + label
						+ " WEIGHTS_0 must be VEC4 float or normalized u8/u16");
			}
			if (joints->count != weights->count)
				return fail("glTF import failed: " + label
					+ " JOINTS_0 and WEIGHTS_0 have different vertex counts");

			out.Joints.assign(static_cast<size_t>(joints->count), glm::vec4(0.0f));
			out.Weights.assign(static_cast<size_t>(weights->count), glm::vec4(0.0f));
			uint32_t nonCanonicalWeights = 0;
			for (cgltf_size vertex = 0; vertex < joints->count; ++vertex)
			{
				cgltf_float jointValues[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				cgltf_float weightValues[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				if (!cgltf_accessor_read_float(joints, vertex, jointValues, 4)
					|| !cgltf_accessor_read_float(weights, vertex, weightValues, 4))
					return fail("glTF import failed: cannot read JOINTS_0/WEIGHTS_0 (" + label + ")");
				glm::vec4& joint = out.Joints[static_cast<size_t>(vertex)];
				glm::vec4& weight = out.Weights[static_cast<size_t>(vertex)];
				joint = { jointValues[0], jointValues[1], jointValues[2], jointValues[3] };
				weight = { weightValues[0], weightValues[1], weightValues[2], weightValues[3] };
				for (int component = 0; component < 4; ++component)
				{
					if (joint[component] < 0.0f
						|| joint[component] > static_cast<float>(WModelIO::kMaxJointsPerSkin - 1u)
						|| std::floor(joint[component]) != joint[component])
						return fail("glTF import failed: " + label + " JOINTS_0 contains joint index "
							+ std::to_string(joint[component]) + " (must be an integer in 0.."
							+ std::to_string(WModelIO::kMaxJointsPerSkin - 1u) + ")");
				}
				const float weightSum = weight.x + weight.y + weight.z + weight.w;
				if (std::fabs(weightSum - 1.0f) > 0.01f)
					++nonCanonicalWeights;
			}
			const cgltf_accessor* joints1 = FindAttribute(primitive, cgltf_attribute_type_joints, 1);
			const cgltf_accessor* weights1 = FindAttribute(primitive, cgltf_attribute_type_weights, 1);
			if (joints1 != nullptr && weights1 != nullptr
				&& joints1->count == joints->count && weights1->count == weights->count
				&& joints1->type == cgltf_type_vec4 && weights1->type == cgltf_type_vec4)
			{
				out.HasSkin8 = true;
				out.Joints1.assign(static_cast<size_t>(joints1->count), glm::vec4(0.0f));
				out.Weights1.assign(static_cast<size_t>(weights1->count), glm::vec4(0.0f));
				for (cgltf_size vertex = 0; vertex < joints1->count; ++vertex)
				{
					cgltf_float j1[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					cgltf_float w1[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					if (!cgltf_accessor_read_float(joints1, vertex, j1, 4)
						|| !cgltf_accessor_read_float(weights1, vertex, w1, 4))
						return fail("glTF import failed: cannot read JOINTS_1/WEIGHTS_1 (" + label + ")");
					out.Joints1[static_cast<size_t>(vertex)] = { j1[0], j1[1], j1[2], j1[3] };
					out.Weights1[static_cast<size_t>(vertex)] = { w1[0], w1[1], w1[2], w1[3] };
					for (int c = 0; c < 4; ++c)
					{
						const float jv = out.Joints1[static_cast<size_t>(vertex)][c];
						if (jv < 0.0f || jv > static_cast<float>(WModelIO::kMaxJointsPerSkin - 1u)
							|| std::floor(jv) != jv)
							return fail("glTF import failed: " + label + " JOINTS_1 out of range");
					}
				}
				nonCanonicalWeights = 0;
				for (size_t vertex = 0; vertex < out.Weights.size(); ++vertex)
				{
					const glm::vec4& w0 = out.Weights[vertex];
					const glm::vec4& w1 = out.Weights1[vertex];
					const float sum = w0.x + w0.y + w0.z + w0.w + w1.x + w1.y + w1.z + w1.w;
					if (std::fabs(sum - 1.0f) > 0.01f)
						++nonCanonicalWeights;
				}
			}
			if (nonCanonicalWeights > 0)
				warn(warnings, label + ": " + std::to_string(nonCanonicalWeights)
					+ " vertex/vertices have weights summing to != 1 (>0.01 off); "
					"weights are written as authored (no re-normalization)");
			return true;
		};

		const auto bakeAnimations = [&fail, &warn, &warnings, &settings](
			const cgltf_data& source, std::vector<WModelAnimation>& outAnimations) -> bool
		{
			const float sampleRate = settings.AnimationSampleRate > 0.0f
				? settings.AnimationSampleRate : 30.0f;
			const float scale = std::isfinite(settings.Scale) && settings.Scale > 0.0f
				? settings.Scale : 1.0f;
			outAnimations.clear();
			outAnimations.reserve(source.animations_count);
			for (cgltf_size animationIndex = 0; animationIndex < source.animations_count; ++animationIndex)
			{
				const cgltf_animation& sourceAnimation = source.animations[animationIndex];
				const std::string label = "animation " + std::to_string(animationIndex)
					+ (sourceAnimation.name != nullptr
						? std::string(" ('") + sourceAnimation.name + "')" : std::string());
				WModelAnimation animation;
				animation.Name = sourceAnimation.name ? sourceAnimation.name
					: ("Animation " + std::to_string(animationIndex));

				bool warnedStep = false;
				bool warnedCubic = false;
				float duration = 0.0f;
				for (cgltf_size channelIndex = 0; channelIndex < sourceAnimation.channels_count; ++channelIndex)
				{
					const cgltf_animation_channel& sourceChannel = sourceAnimation.channels[channelIndex];
					if (sourceChannel.sampler == nullptr)
					{
						warn(warnings, label + " channel " + std::to_string(channelIndex)
							+ " has no sampler; channel was skipped");
						continue;
					}
					if (sourceChannel.target_node == nullptr)
					{
						warn(warnings, label + " channel " + std::to_string(channelIndex)
							+ " has no target node; channel was skipped");
						continue;
					}
					if (sourceChannel.target_path == cgltf_animation_path_type_weights)
					{
						const cgltf_animation_sampler& sampler = *sourceChannel.sampler;
						if (sampler.input == nullptr || sampler.output == nullptr || sampler.input->count == 0)
							continue;
						const cgltf_size keyCount = sampler.input->count;
						const bool cubic = sampler.interpolation == cgltf_interpolation_type_cubic_spline;
						const cgltf_size strideFactor = cubic ? 3u : 1u;
						const cgltf_size rawTargetCount = sampler.output->count / (keyCount * strideFactor);
						if (rawTargetCount == 0)
							continue;
						const uint32_t targetCount = static_cast<uint32_t>(
							std::min<cgltf_size>(rawTargetCount, WModelIO::kMaxMorphTargets));
						WModelMorphAnimationChannel morphChannel;
						morphChannel.TargetNode = static_cast<uint32_t>(sourceChannel.target_node - source.nodes);
						morphChannel.TargetCount = targetCount;
						morphChannel.Times.resize(static_cast<size_t>(keyCount), 0.0f);
						morphChannel.Weights.resize(static_cast<size_t>(keyCount) * targetCount, 0.0f);
						for (cgltf_size key = 0; key < keyCount; ++key)
						{
							cgltf_float t = 0.0f;
							if (!cgltf_accessor_read_float(sampler.input, key, &t, 1))
								return fail("glTF import failed: cannot read morph weight key time");
							morphChannel.Times[static_cast<size_t>(key)] = t;
							duration = std::max(duration, t);
							const cgltf_size baseOut = cubic ? (key * 3u + 1u) * rawTargetCount : key * rawTargetCount;
							for (uint32_t mt = 0; mt < targetCount; ++mt)
							{
								cgltf_float w = 0.0f;
								cgltf_accessor_read_float(sampler.output, baseOut + mt, &w, 1);
								morphChannel.Weights[static_cast<size_t>(key) * targetCount + mt] = w;
							}
						}
						animation.MorphChannels.push_back(std::move(morphChannel));
						continue;
					}
					if (sourceChannel.target_path != cgltf_animation_path_type_translation
						&& sourceChannel.target_path != cgltf_animation_path_type_rotation
						&& sourceChannel.target_path != cgltf_animation_path_type_scale)
					{
						warn(warnings, label + " channel " + std::to_string(channelIndex)
							+ " targets an unsupported path; channel was skipped");
						continue;
					}
					const cgltf_animation_sampler& sampler = *sourceChannel.sampler;
					if (sampler.input == nullptr || sampler.output == nullptr)
						return fail("glTF import failed: " + label + " channel "
							+ std::to_string(channelIndex) + " has no input/output accessor");
					const cgltf_size keyCount = sampler.input->count;
					if (keyCount == 0)
						return fail("glTF import failed: " + label + " channel "
							+ std::to_string(channelIndex) + " has no keyframes");

					const bool cubic = sampler.interpolation == cgltf_interpolation_type_cubic_spline;
					if (sampler.interpolation == cgltf_interpolation_type_step)
					{
						if (!warnedStep)
						{
							warnedStep = true;
							warn(warnings, label + " uses STEP interpolation; "
								"keys are baked at the sample rate");
						}
					}
					else if (cubic && !warnedCubic)
					{
						warnedCubic = true;
						warn(warnings, label + " uses CUBICSPLINE interpolation; the value part of each key "
							"is baked linearly (tangents are ignored)");
					}

					std::vector<float> times(static_cast<size_t>(keyCount), 0.0f);
					std::vector<glm::vec4> values(static_cast<size_t>(keyCount), glm::vec4(0.0f));
					for (cgltf_size key = 0; key < keyCount; ++key)
					{
						cgltf_float time = 0.0f;
						if (!cgltf_accessor_read_float(sampler.input, key, &time, 1))
							return fail("glTF import failed: cannot read " + label
								+ " channel input (key " + std::to_string(key) + ")");
						times[static_cast<size_t>(key)] = time;
						const cgltf_size outputIndex = cubic ? key * 3u + 1u : key;
						cgltf_float value[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
						if (!cgltf_accessor_read_float(sampler.output, outputIndex, value, 4))
							return fail("glTF import failed: cannot read " + label
								+ " channel output (key " + std::to_string(key) + ")");
						values[static_cast<size_t>(key)] = { value[0], value[1], value[2], value[3] };
					}
					{
						std::vector<size_t> order(times.size());
						for (size_t index = 0; index < order.size(); ++index)
							order[index] = index;
						std::stable_sort(order.begin(), order.end(),
							[&times](size_t left, size_t right) { return times[left] < times[right]; });
						std::vector<float> sortedTimes(times.size());
						std::vector<glm::vec4> sortedValues(values.size());
						for (size_t index = 0; index < order.size(); ++index)
						{
							sortedTimes[index] = times[order[index]];
							sortedValues[index] = values[order[index]];
						}
						times.swap(sortedTimes);
						values.swap(sortedValues);
					}
					duration = std::max(duration, times.back());

					WModelAnimationChannel channel;
					channel.TargetNode = static_cast<uint32_t>(sourceChannel.target_node - source.nodes);
					switch (sourceChannel.target_path)
					{
					case cgltf_animation_path_type_translation:
						channel.Path = WModelIO::WModelAnimationPath::Translation;
						break;
					case cgltf_animation_path_type_rotation:
						channel.Path = WModelIO::WModelAnimationPath::Rotation;
						break;
					default:
						channel.Path = WModelIO::WModelAnimationPath::Scale;
						break;
					}

					const uint32_t sampleCount = static_cast<uint32_t>(duration * sampleRate) + 1u;
					channel.Keys.reserve(sampleCount);
					for (uint32_t sample = 0; sample < sampleCount; ++sample)
					{
						const float time = static_cast<float>(sample) / sampleRate;
						const auto upper = std::upper_bound(times.begin(), times.end(), time);
						const size_t rightIndex = std::min(
							static_cast<size_t>(upper - times.begin()), times.size() - 1u);
						const size_t leftIndex = rightIndex > 0u ? rightIndex - 1u : 0u;
						const glm::vec4& left = values[leftIndex];
						const glm::vec4& right = values[rightIndex];
						float factor = 0.0f;
						if (rightIndex != leftIndex)
						{
							const float span = times[rightIndex] - times[leftIndex];
							if (span > 0.0f)
								factor = std::min(1.0f,
									std::max(0.0f, (time - times[leftIndex]) / span));
						}
						glm::vec4 value = left;
						if (factor > 0.0f)
						{
							if (channel.Path == WModelIO::WModelAnimationPath::Rotation)
							{
								const glm::quat leftRotation { left.w, left.x, left.y, left.z };
								const glm::quat rightRotation { right.w, right.x, right.y, right.z };
								const glm::quat blended = glm::normalize(
									glm::slerp(leftRotation, rightRotation, factor));
								value = { blended.x, blended.y, blended.z, blended.w };
							}
							else
							{
								value = left + (right - left) * factor;
							}
						}
						WModelAnimationKey key;
						key.Time = time;
						key.Value = value;
						if (channel.Path == WModelIO::WModelAnimationPath::Translation)
						{
							key.Value.x *= scale;
							key.Value.y *= scale;
							key.Value.z *= scale;
						}
						else if (channel.Path == WModelIO::WModelAnimationPath::Scale)
						{
							key.Value.x *= scale;
							key.Value.y *= scale;
							key.Value.z *= scale;
						}
						channel.Keys.push_back(key);
					}
					animation.Channels.push_back(std::move(channel));
				}
				animation.Duration = duration;
				if (animation.Channels.empty() && animation.MorphChannels.empty())
					warn(warnings, label + " has no importable channels");
				outAnimations.push_back(std::move(animation));
			}
			return true;
		};

		const std::filesystem::path source(sourcePath);
		const std::filesystem::path sourceDirectory = source.parent_path();
		const std::string modelName = SanitizeName(source.stem().string(), "model");
		//
		std::string modelDirectory;
		{
			const auto normalizeDirectory = [](std::string text)
			{
				std::replace(text.begin(), text.end(), '\\', '/');
				if (text.empty())
					return std::string();
				if (text.size() >= 7 && text.compare(text.size() - 7, 7, ".wmodel") == 0)
				{
					const size_t slash = text.find_last_of('/');
					text = slash == std::string::npos ? std::string() : text.substr(0, slash + 1);
				}
				if (!text.empty() && text.back() != '/')
					text.push_back('/');
				return text;
			};

			modelDirectory = normalizeDirectory(metadata.DestinationLogicalDir);
			if (modelDirectory.empty())
				modelDirectory = normalizeDirectory(metadata.LogicalModelPath);
			if (modelDirectory.empty())
			{
				std::string sourceText = metadata.SourceLogicalPath;
				std::replace(sourceText.begin(), sourceText.end(), '\\', '/');
				const size_t slash = sourceText.find_last_of('/');
				if (slash != std::string::npos)
				{
					std::string sourceDirectory = sourceText.substr(0, slash + 1);
					if (sourceDirectory.find("..") == std::string::npos)
						modelDirectory = std::move(sourceDirectory);
				}
			}
			if (modelDirectory.empty())
				modelDirectory = "models/";
		}
		std::vector<std::string> materialLookupDirs { modelDirectory + "materials/" };
		std::vector<std::string> textureLookupDirs { modelDirectory + "textures/" };
		if (!settings.SharedMaterialFolder.empty())
		{
			std::string shared = settings.SharedMaterialFolder;
			std::replace(shared.begin(), shared.end(), '\\', '/');
			if (!shared.empty() && shared.back() != '/')
				shared.push_back('/');
			materialLookupDirs.insert(materialLookupDirs.begin(), shared);
			textureLookupDirs.insert(textureLookupDirs.begin(), shared);
		}
		const std::filesystem::path dedupRoot = metadata.ContentRootAbsolute.empty()
			? std::filesystem::path() : std::filesystem::path(metadata.ContentRootAbsolute);

		std::vector<MaterialDesc> materialDescs;
		std::vector<std::string> materialPaths;
		std::vector<std::vector<uint8_t>> materialBytes;
		materialDescs.reserve(data->materials_count);
		materialPaths.reserve(data->materials_count);
		struct PendingTexture
		{
			std::string RelativePath;
			std::vector<uint8_t> WtexBytes;
		};
		std::vector<PendingTexture> pendingTextures;
		std::unordered_map<uint64_t, std::string> writtenImages;
		std::unordered_set<cgltf_size> usedImageIndices;
		std::unordered_map<std::string, uint32_t> materialNameCounts;

		const auto resolveImage = [&](const cgltf_texture* texture, const std::string& purpose,
			TextureUsage usage, TextureCompression compression,
			std::string& outRelative, std::string& why) -> bool
		{
			if (texture == nullptr)
				return true;
			if (!settings.ExportTextures)
			{
				outRelative.clear();
				return true;
			}
			if (texture->has_basisu || texture->basisu_image != nullptr)
			{
				why = "KTX2/Basis texture is not supported (" + purpose + ")";
				return false;
			}
			if (texture->image == nullptr)
			{
				why = "texture has no image (" + purpose + ")";
				return false;
			}
			const cgltf_size imageIndex = static_cast<cgltf_size>(texture->image - data->images);
			const uint64_t imageUsageKey = (static_cast<uint64_t>(imageIndex) << 16)
				| (static_cast<uint64_t>(usage) << 8)
				| static_cast<uint64_t>(compression);
			const auto existing = writtenImages.find(imageUsageKey);
			if (existing != writtenImages.end())
			{
				outRelative = existing->second;
				return true;
			}
			ImagePayload payload;
			std::string readError;
			if (!ReadImagePayload(sourceDirectory, *texture->image, payload, readError))
			{
				why = readError + " (" + purpose + ")";
				return false;
			}

			TextureImportSettings texSettings;
			texSettings.Usage = usage;
			texSettings.Compression = compression;

			std::string suffix;
			if (usedImageIndices.count(imageIndex) != 0)
			{
				if (usage == TextureUsage::Normal)
					suffix = "_normal";
				else if (usage == TextureUsage::Data)
					suffix = "_data";
				else
					suffix = "_color";
			}
			usedImageIndices.insert(imageIndex);

			std::string relative = modelDirectory + "textures/" + modelName + "_"
				+ std::to_string(imageIndex) + suffix + ".wtex";
			if (settings.ReuseTextures)
			{
				const std::string reused = FindReusableTextureAsset(
					dedupRoot, textureLookupDirs, texSettings, payload.Bytes);
				if (!reused.empty())
					relative = reused;
			}

			if (!dedupRoot.empty())
			{
				const std::filesystem::path existingTex = dedupRoot / std::filesystem::path(relative);
				TextureAssetFile prevTex;
				std::string prevErr;
				if (LoadTextureAssetFile(existingTex, prevTex, prevErr) && prevTex.Settings.Identity.IsValid())
					texSettings.Identity = prevTex.Settings.Identity;
			}
			if (!texSettings.Identity.IsValid())
				texSettings.Identity = AssetId { Fnv1a64AssetIdentity(relative) };

			std::vector<uint8_t> wtexBytes;
			std::string serError;
			if (!SerializeTextureAssetBytes(texSettings, payload.Bytes, wtexBytes, serError, &texSettings.Identity))
			{
				why = serError + " (" + purpose + ")";
				return false;
			}
			writtenImages.emplace(imageUsageKey, relative);
			pendingTextures.push_back({ relative, std::move(wtexBytes) });
			outRelative = relative;
			return true;
		};

		for (cgltf_size index = 0; index < data->materials_count; ++index)
		{
			const cgltf_material& source = data->materials[index];
			MaterialDesc desc;
			desc.Name = source.name ? source.name : ("Material " + std::to_string(index));
			desc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
			if (source.has_pbr_metallic_roughness)
			{
				const cgltf_pbr_metallic_roughness& pbr = source.pbr_metallic_roughness;
				desc.BaseColor = LinearToSrgb4(pbr.base_color_factor);
				desc.Metallic = pbr.metallic_factor;
				desc.Roughness = pbr.roughness_factor;
				{
					std::string texturePath;
					std::string reason;
					if (!resolveImage(pbr.base_color_texture.texture, "baseColorTexture",
							TextureUsage::Color, TextureCompression::Auto, texturePath, reason))
						return fail("glTF import failed: " + reason);
					desc.AlbedoTexture = texturePath;
				}
				{
					std::string texturePath;
					std::string reason;
					if (!resolveImage(pbr.metallic_roughness_texture.texture, "metallicRoughnessTexture",
							TextureUsage::Data, TextureCompression::BC7, texturePath, reason))
						return fail("glTF import failed: " + reason);
					desc.MetallicRoughnessTexture = texturePath;
				}
			}
			desc.Emissive = LinearToSrgb3(source.emissive_factor);
			if (source.has_emissive_strength && source.emissive_strength.emissive_strength > 0.0f)
				desc.Emissive *= source.emissive_strength.emissive_strength;
			{
				std::string texturePath;
				std::string reason;
				if (!resolveImage(source.emissive_texture.texture, "emissiveTexture",
						TextureUsage::Color, TextureCompression::Auto, texturePath, reason))
					return fail("glTF import failed: " + reason);
				desc.EmissiveTexture = texturePath;
			}
			{
				std::string texturePath;
				std::string reason;
				if (!resolveImage(source.occlusion_texture.texture, "occlusionTexture",
						TextureUsage::Data, TextureCompression::BC7, texturePath, reason))
					return fail("glTF import failed: " + reason);
				desc.OcclusionTexture = texturePath;
				if (source.occlusion_texture.texture != nullptr)
					desc.OcclusionStrength = std::clamp(source.occlusion_texture.scale, 0.0f, 1.0f);
			}
			{
				std::string texturePath;
				std::string reason;
				if (!resolveImage(source.normal_texture.texture, "normalTexture",
						TextureUsage::Normal, TextureCompression::Auto, texturePath, reason))
					return fail("glTF import failed: " + reason);
				desc.NormalTexture = texturePath;
			}
			if (source.alpha_mode == cgltf_alpha_mode_blend)
				desc.BlendMode = MaterialBlendMode::Transparent;
			else if (source.alpha_mode == cgltf_alpha_mode_mask)
			{
				desc.BlendMode = MaterialBlendMode::Masked;
				desc.AlphaCutoff = std::clamp(source.alpha_cutoff, 0.0f, 1.0f);
			}
			else
				desc.BlendMode = MaterialBlendMode::Opaque;
			desc.DoubleSided = source.double_sided != 0;
			if (source.has_clearcoat)
			{
				desc.ClearCoat = std::clamp(source.clearcoat.clearcoat_factor, 0.0f, 1.0f);
				desc.ClearCoatRoughness = std::clamp(source.clearcoat.clearcoat_roughness_factor, 0.04f, 1.0f);
			}
			if (source.has_sheen)
			{
				desc.Sheen = std::clamp(std::max({
					source.sheen.sheen_color_factor[0],
					source.sheen.sheen_color_factor[1],
					source.sheen.sheen_color_factor[2] }), 0.0f, 1.0f);
			}
			if (source.has_anisotropy)
			{
				desc.Anisotropy = std::clamp(source.anisotropy.anisotropy_strength, -0.95f, 0.95f);
			}
			if (source.has_transmission || source.has_volume)
			{
				float sss = 0.0f;
				if (source.has_transmission) sss = std::max(sss, source.transmission.transmission_factor);
				if (source.has_volume)
				{
					sss = std::max(sss, std::min(1.0f, source.volume.thickness_factor));
					desc.SubsurfaceColor = {
						std::clamp(source.volume.attenuation_color[0], 0.0f, 1.0f),
						std::clamp(source.volume.attenuation_color[1], 0.0f, 1.0f),
						std::clamp(source.volume.attenuation_color[2], 0.0f, 1.0f) };
				}
				desc.Subsurface = std::clamp(sss, 0.0f, 1.0f);
			}
			if (source.has_pbr_specular_glossiness || source.has_iridescence || source.has_dispersion)
				warn(warnings, "material '" + desc.Name + "': some niche KHR material extensions were ignored");

			const std::string baseName = SanitizeName(desc.Name, "material_" + std::to_string(index));
			uint32_t& count = materialNameCounts[baseName];
			std::string fileName = modelName + "_" + baseName;
			if (count > 0)
				fileName += "_" + std::to_string(count);
			++count;
			const std::string materialProposedPath = modelDirectory + "materials/" + fileName + ".wmat";
			const AssetId materialIdentity { Fnv1a64AssetIdentity(materialProposedPath) };
			const std::string text = MaterialIO::Serialize(desc, materialIdentity);
			std::vector<uint8_t> bytes(text.begin(), text.end());
			std::string materialPath = materialProposedPath;
			if (settings.ReuseMaterials)
			{
				const std::string reused = FindReusableFile(dedupRoot, materialLookupDirs, ".wmat", bytes);
				if (!reused.empty())
					materialPath = reused;
			}
			materialPaths.push_back(materialPath);
			materialBytes.push_back(std::move(bytes));
			materialDescs.push_back(std::move(desc));
		}

		WModelData model;
		model.MaterialSlots = materialPaths;
		std::unordered_map<cgltf_size, int32_t> meshSkinBindings;
		if (settings.ImportSkins)
		{
			std::unordered_map<cgltf_size, cgltf_size> meshSkinFirstNode;
			for (cgltf_size nodeIndex = 0; nodeIndex < data->nodes_count; ++nodeIndex)
			{
				const cgltf_node& sourceNode = data->nodes[nodeIndex];
				if (sourceNode.mesh == nullptr || sourceNode.skin == nullptr)
					continue;
				const cgltf_size meshIndex = static_cast<cgltf_size>(sourceNode.mesh - data->meshes);
				const cgltf_size skinIndex = static_cast<cgltf_size>(sourceNode.skin - data->skins);
				const auto existing = meshSkinBindings.find(meshIndex);
				if (existing == meshSkinBindings.end())
				{
					meshSkinBindings.emplace(meshIndex, static_cast<int32_t>(skinIndex));
					meshSkinFirstNode.emplace(meshIndex, nodeIndex);
				}
				else if (existing->second != static_cast<int32_t>(skinIndex))
				{
					warn(warnings, "mesh " + std::to_string(meshIndex)
						+ " is referenced by node " + std::to_string(meshSkinFirstNode[meshIndex])
						+ " (skin " + std::to_string(existing->second) + ") and node "
						+ std::to_string(nodeIndex) + " (skin " + std::to_string(skinIndex)
						+ "); the first skin is used");
				}
			}
		}
		uint32_t primitivesMissingNormals = 0;
		uint32_t primitivesMissingUv = 0;
		std::vector<uint8_t> hasExplicitTangent;
		bool anyTexCoord1 = false;
		bool anyColor0 = false;
		bool anySkin8 = false;
		struct PendingMorphTarget
		{
			std::string Name;
			float DefaultWeight = 0.0f;
			bool HasNormal = false;
			bool HasTangent = false;
			struct Range
			{
				uint32_t VertexBase = 0;
				std::vector<glm::vec3> Pos;
				std::vector<glm::vec3> Norm;
				std::vector<glm::vec3> Tan;
			};
			std::vector<Range> Ranges;
		};
		std::vector<PendingMorphTarget> pendingMorphs;
		for (cgltf_size meshIndex = 0; meshIndex < data->meshes_count; ++meshIndex)
		{
			const cgltf_mesh& sourceMesh = data->meshes[meshIndex];
			WModelMeshRange range;
			range.FirstSubmesh = static_cast<uint32_t>(model.Submeshes.size());
			const auto skinBinding = meshSkinBindings.find(meshIndex);
			range.SkinIndex = skinBinding != meshSkinBindings.end() ? skinBinding->second : -1;
			for (cgltf_size primitiveIndex = 0; primitiveIndex < sourceMesh.primitives_count; ++primitiveIndex)
			{
				const cgltf_primitive& primitive = sourceMesh.primitives[primitiveIndex];
				const std::string label = "mesh " + std::to_string(meshIndex) + " primitive " + std::to_string(primitiveIndex);
				if (primitive.type != cgltf_primitive_type_triangles)
					return fail("glTF import failed: " + label + " is not TRIANGLES (points/lines are not supported)");

				const cgltf_accessor* positions = FindAttribute(primitive, cgltf_attribute_type_position, 0);
				if (positions == nullptr)
					return fail("glTF import failed: " + label + " has no POSITION attribute");
				if (positions->count == 0)
					return fail("glTF import failed: " + label + " has no vertices");

				std::vector<glm::vec3> localPositions(static_cast<size_t>(positions->count));
				for (cgltf_size vertex = 0; vertex < positions->count; ++vertex)
					if (!ReadVec3(*positions, vertex, localPositions[static_cast<size_t>(vertex)]))
						return fail("glTF import failed: cannot read POSITION (" + label + ")");

				std::vector<uint32_t> localIndices;
				if (primitive.indices != nullptr)
				{
					localIndices.resize(static_cast<size_t>(primitive.indices->count));
					for (cgltf_size index = 0; index < primitive.indices->count; ++index)
						localIndices[static_cast<size_t>(index)] =
							static_cast<uint32_t>(cgltf_accessor_read_index(primitive.indices, index));
				}
				else
				{
					localIndices.resize(static_cast<size_t>(positions->count));
					for (size_t index = 0; index < localIndices.size(); ++index)
						localIndices[index] = static_cast<uint32_t>(index);
				}
				if (localIndices.size() % 3 != 0)
					return fail("glTF import failed: " + label + " index count is not a multiple of 3");
				for (const uint32_t index : localIndices)
					if (index >= positions->count)
						return fail("glTF import failed: " + label + " index " + std::to_string(index)
							+ " is out of range (vertex count " + std::to_string(positions->count) + ")");

				std::vector<glm::vec3> localNormals;
				const cgltf_accessor* normals = FindAttribute(primitive, cgltf_attribute_type_normal, 0);
				if (normals != nullptr)
				{
					localNormals.resize(static_cast<size_t>(positions->count));
					for (cgltf_size vertex = 0; vertex < positions->count; ++vertex)
						if (!ReadVec3(*normals, vertex, localNormals[static_cast<size_t>(vertex)]))
							return fail("glTF import failed: cannot read NORMAL (" + label + ")");
				}
				else
				{
					if (!settings.GenerateNormals)
						return fail("glTF import failed: " + label
							+ " has no NORMAL and generateNormals is disabled in the import settings");
					++primitivesMissingNormals;
					GenerateFaceNormals(localPositions, localIndices, localNormals);
				}

				const cgltf_accessor* uvs = FindAttribute(primitive, cgltf_attribute_type_texcoord, 0);
				std::vector<glm::vec2> localUvs;
				if (uvs != nullptr)
				{
					localUvs.resize(static_cast<size_t>(positions->count));
					for (cgltf_size vertex = 0; vertex < positions->count; ++vertex)
						if (!ReadVec2(*uvs, vertex, localUvs[static_cast<size_t>(vertex)]))
							return fail("glTF import failed: cannot read TEXCOORD_0 (" + label + ")");
				}
				else
				{
					++primitivesMissingUv;
					localUvs.assign(static_cast<size_t>(positions->count), glm::vec2(0.0f));
				}

				const uint32_t vertexBase = static_cast<uint32_t>(model.Vertices.size());
				const uint32_t indexBase = static_cast<uint32_t>(model.Indices.size());
				SkinVertexData skinVertices;
				if (range.SkinIndex >= 0)
				{
					if (!readSkinVertices(primitive, label, skinVertices, warnings))
						return false;
					if (skinVertices.Joints.size() != localPositions.size())
						return fail("glTF import failed: " + label
							+ " JOINTS_0 vertex count does not match POSITION");
				}
				const cgltf_accessor* tangentsAcc = FindAttribute(primitive, cgltf_attribute_type_tangent, 0);
				const cgltf_accessor* uv1Acc = FindAttribute(primitive, cgltf_attribute_type_texcoord, 1);
				const cgltf_accessor* color0Acc = FindAttribute(primitive, cgltf_attribute_type_color, 0);
				if (uv1Acc != nullptr) anyTexCoord1 = true;
				if (color0Acc != nullptr) anyColor0 = true;
				if (skinVertices.HasSkin8) anySkin8 = true;

				model.Vertices.reserve(model.Vertices.size() + localPositions.size());
				model.Tangents.reserve(model.Tangents.size() + localPositions.size());
				hasExplicitTangent.reserve(hasExplicitTangent.size() + localPositions.size());
				model.TexCoords1.reserve(model.TexCoords1.size() + localPositions.size());
				model.Colors.reserve(model.Colors.size() + localPositions.size());
				for (size_t vertex = 0; vertex < localPositions.size(); ++vertex)
				{
					model.Vertices.push_back({ localPositions[vertex], localNormals[vertex], localUvs[vertex] });
					glm::vec4 tangentValue(0.0f);
					bool explicitTan = false;
					if (tangentsAcc != nullptr && vertex < tangentsAcc->count
						&& ReadVec4(*tangentsAcc, vertex, tangentValue))
					{
						explicitTan = true;
						tangentValue.w = tangentValue.w < 0.0f ? -1.0f : 1.0f;
					}
					model.Tangents.push_back(tangentValue);
					hasExplicitTangent.push_back(explicitTan ? 1u : 0u);

					glm::vec2 uv1Val = localUvs[vertex];
					if (uv1Acc != nullptr && vertex < uv1Acc->count)
						ReadVec2(*uv1Acc, vertex, uv1Val);
					model.TexCoords1.push_back(uv1Val);

					glm::vec4 colVal(1.0f);
					if (color0Acc != nullptr && vertex < color0Acc->count)
						ReadVec4(*color0Acc, vertex, colVal);
					model.Colors.push_back(colVal);
				}
				if (range.SkinIndex >= 0)
				{
					model.SkinVertices.reserve(model.SkinVertices.size() + skinVertices.Joints.size());
					for (size_t vertex = 0; vertex < skinVertices.Joints.size(); ++vertex)
						model.SkinVertices.push_back({ skinVertices.Joints[vertex], skinVertices.Weights[vertex] });
					if (anySkin8)
					{
						model.SkinVertices1.resize(vertexBase, WModelSkinVertex{});
						model.SkinVertices1.reserve(model.SkinVertices1.size() + localPositions.size());
						for (size_t vertex = 0; vertex < localPositions.size(); ++vertex)
						{
							if (skinVertices.HasSkin8)
								model.SkinVertices1.push_back({ skinVertices.Joints1[vertex], skinVertices.Weights1[vertex] });
							else
								model.SkinVertices1.push_back(WModelSkinVertex{});
						}
					}
				}
				if (primitive.targets_count > 0)
				{
					const cgltf_mesh& srcMesh = data->meshes[meshIndex];
					const uint32_t tCount = static_cast<uint32_t>(
						std::min<cgltf_size>(primitive.targets_count, WModelIO::kMaxMorphTargets));
					if (pendingMorphs.size() < tCount)
					{
						const size_t oldSz = pendingMorphs.size();
						pendingMorphs.resize(tCount);
						for (size_t ti = oldSz; ti < tCount; ++ti)
						{
							if (srcMesh.target_names && ti < srcMesh.target_names_count && srcMesh.target_names[ti])
								pendingMorphs[ti].Name = srcMesh.target_names[ti];
							else
								pendingMorphs[ti].Name = "MorphTarget_" + std::to_string(ti);
							if (srcMesh.weights && ti < srcMesh.weights_count)
								pendingMorphs[ti].DefaultWeight = srcMesh.weights[ti];
						}
					}
					for (uint32_t ti = 0; ti < tCount; ++ti)
					{
						const cgltf_morph_target& srcTarget = primitive.targets[ti];
						PendingMorphTarget::Range mr;
						mr.VertexBase = vertexBase;
						if (const cgltf_accessor* pAcc = FindMorphAttribute(srcTarget, cgltf_attribute_type_position, 0))
						{
							mr.Pos.resize(localPositions.size(), glm::vec3(0.0f));
							for (size_t v = 0; v < localPositions.size() && v < pAcc->count; ++v)
								ReadVec3(*pAcc, v, mr.Pos[v]);
						}
						if (const cgltf_accessor* nAcc = FindMorphAttribute(srcTarget, cgltf_attribute_type_normal, 0))
						{
							pendingMorphs[ti].HasNormal = true;
							mr.Norm.resize(localPositions.size(), glm::vec3(0.0f));
							for (size_t v = 0; v < localPositions.size() && v < nAcc->count; ++v)
								ReadVec3(*nAcc, v, mr.Norm[v]);
						}
						if (const cgltf_accessor* tAcc = FindMorphAttribute(srcTarget, cgltf_attribute_type_tangent, 0))
						{
							pendingMorphs[ti].HasTangent = true;
							mr.Tan.resize(localPositions.size(), glm::vec3(0.0f));
							for (size_t v = 0; v < localPositions.size() && v < tAcc->count; ++v)
								ReadVec3(*tAcc, v, mr.Tan[v]);
						}
						pendingMorphs[ti].Ranges.push_back(std::move(mr));
					}
				}
				model.Indices.reserve(model.Indices.size() + localIndices.size());
				for (const uint32_t index : localIndices)
					model.Indices.push_back(vertexBase + index);

				WModelSubmesh submesh;
				submesh.IndexOffset = indexBase;
				submesh.IndexCount = static_cast<uint32_t>(localIndices.size());
				submesh.MaterialSlot = primitive.material != nullptr
					? static_cast<int32_t>(primitive.material - data->materials) : -1;
				submesh.Bounds = ComputeBounds(localPositions);
				model.Submeshes.push_back(submesh);
			}
			range.SubmeshCount = static_cast<uint32_t>(model.Submeshes.size()) - range.FirstSubmesh;
			if (range.SubmeshCount == 0)
				return fail("glTF import failed: mesh " + std::to_string(meshIndex) + " has no primitives");
			model.Meshes.push_back(range);
		}
		model.Bounds = ComputeBounds(model.Vertices);
		if (primitivesMissingNormals > 0)
			warn(warnings, std::to_string(primitivesMissingNormals)
				+ " primitive(s) have no NORMAL; face normals were generated");
		if (primitivesMissingUv > 0)
			warn(warnings, std::to_string(primitivesMissingUv)
				+ " primitive(s) have no TEXCOORD_0; UVs were set to zero");

		{
			const float scale = settings.Scale;
			glm::mat4 axisMatrix(1.0f);
			if (settings.UpAxis == 1u)
			{
				axisMatrix = glm::rotate(axisMatrix, glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			}
			const auto transformVec = [&](const glm::vec3& value)
			{
				return glm::vec3(axisMatrix * glm::vec4(value * scale, 0.0f));
			};
			const auto transformBounds = [&](WModelBounds& bounds)
			{
				if (bounds.Min == bounds.Max)
					return;
				const glm::vec3 first = transformVec(bounds.Min);
				const glm::vec3 second = transformVec(bounds.Max);
				bounds.Min = glm::min(first, second);
				bounds.Max = glm::max(first, second);
			};

			for (WModelVertex& vertex : model.Vertices)
			{
				vertex.Position = transformVec(vertex.Position);
				vertex.Normal = glm::vec3(axisMatrix * glm::vec4(vertex.Normal, 0.0f));
			}
			for (size_t v = 0; v < model.Tangents.size(); ++v)
			{
				if (v < hasExplicitTangent.size() && hasExplicitTangent[v])
				{
					const glm::vec3 rotT = glm::vec3(axisMatrix * glm::vec4(glm::vec3(model.Tangents[v]), 0.0f));
					const float len = glm::length(rotT);
					model.Tangents[v] = glm::vec4(len > 1e-6f ? rotT / len : glm::vec3(1.0f, 0.0f, 0.0f), model.Tangents[v].w);
				}
			}
			bool needsTangentGen = false;
			for (uint8_t flag : hasExplicitTangent)
				if (flag == 0u) { needsTangentGen = true; break; }
			if (needsTangentGen && !model.Vertices.empty())
			{
				const std::vector<glm::vec4> generated = WModelIO::ComputeTangentsFromArrays(
					model.Vertices.data(), model.Vertices.size(),
					model.Indices.data(), model.Indices.size());
				for (size_t v = 0; v < model.Vertices.size(); ++v)
					if (v >= hasExplicitTangent.size() || !hasExplicitTangent[v])
						model.Tangents[v] = generated[v];
			}
			if (!anyTexCoord1) model.TexCoords1.clear();
			if (!anyColor0) model.Colors.clear();
			if (!anySkin8) model.SkinVertices1.clear();
			else if (model.SkinVertices1.size() < model.Vertices.size())
				model.SkinVertices1.resize(model.Vertices.size(), WModelSkinVertex{});

			if (!pendingMorphs.empty() && !model.Vertices.empty())
			{
				const size_t totalVerts = model.Vertices.size();
				model.MorphTargets.reserve(pendingMorphs.size());
				model.DefaultMorphWeights.reserve(pendingMorphs.size());
				for (const PendingMorphTarget& pm : pendingMorphs)
				{
					WModelMorphTarget mt;
					mt.Name = pm.Name;
					mt.PositionDeltas.assign(totalVerts, glm::vec3(0.0f));
					if (pm.HasNormal) mt.NormalDeltas.assign(totalVerts, glm::vec3(0.0f));
					if (pm.HasTangent) mt.TangentDeltas.assign(totalVerts, glm::vec3(0.0f));
					for (const auto& rng : pm.Ranges)
					{
						for (size_t i = 0; i < rng.Pos.size() && rng.VertexBase + i < totalVerts; ++i)
							mt.PositionDeltas[rng.VertexBase + i] = transformVec(rng.Pos[i]);
						for (size_t i = 0; i < rng.Norm.size() && rng.VertexBase + i < totalVerts; ++i)
							mt.NormalDeltas[rng.VertexBase + i] = glm::vec3(axisMatrix * glm::vec4(rng.Norm[i], 0.0f));
						for (size_t i = 0; i < rng.Tan.size() && rng.VertexBase + i < totalVerts; ++i)
							mt.TangentDeltas[rng.VertexBase + i] = glm::vec3(axisMatrix * glm::vec4(rng.Tan[i], 0.0f));
					}
					model.MorphTargets.push_back(std::move(mt));
					model.DefaultMorphWeights.push_back(pm.DefaultWeight);
				}
			}
			for (WModelSubmesh& submesh : model.Submeshes)
				transformBounds(submesh.Bounds);
			model.Bounds = ComputeBounds(model.Vertices);
		}

		model.Nodes.reserve(data->nodes_count);
		for (cgltf_size index = 0; index < data->nodes_count; ++index)
		{
			const cgltf_node& source = data->nodes[index];
			WModelNode node;
			node.Parent = source.parent != nullptr
				? static_cast<int32_t>(source.parent - data->nodes) : -1;
			node.MeshIndex = source.mesh != nullptr
				? static_cast<int32_t>(source.mesh - data->meshes) : -1;
			node.Name = source.name ? source.name : "";
			if (source.has_matrix)
			{
				const glm::mat4 matrix = glm::make_mat4(source.matrix);
				glm::vec3 translation { 0.0f };
				glm::vec3 scale { 1.0f };
				glm::vec3 skew { 0.0f };
				glm::vec4 perspective { 0.0f };
				glm::quat rotation { 1.0f, 0.0f, 0.0f, 0.0f };
				if (!glm::decompose(matrix, scale, rotation, translation, skew, perspective))
					return fail("glTF import failed: node " + std::to_string(index)
						+ " matrix cannot be decomposed into TRS (shear is not supported)");
				node.Translation = translation;
				node.Rotation = rotation;
				node.Scale = scale;
			}
			else
			{
				if (source.has_translation)
					node.Translation = { source.translation[0], source.translation[1], source.translation[2] };
				if (source.has_rotation)
					node.Rotation = glm::quat(source.rotation[3], source.rotation[0],
						source.rotation[1], source.rotation[2]);
				if (source.has_scale)
					node.Scale = { source.scale[0], source.scale[1], source.scale[2] };
			}
			model.Nodes.push_back(std::move(node));
		}

		if (!settings.ImportSkins && data->skins_count > 0)
			warn(warnings, "importSkins is disabled: " + std::to_string(data->skins_count)
				+ " skin(s) were skipped and skinned meshes are imported as static");
		else if (settings.ImportSkins)
		{
			model.Skins.reserve(data->skins_count);
			for (cgltf_size skinIndex = 0; skinIndex < data->skins_count; ++skinIndex)
			{
				const cgltf_skin& sourceSkin = data->skins[skinIndex];
				if (sourceSkin.joints_count == 0)
					return fail("glTF import failed: skin " + std::to_string(skinIndex)
						+ " has no joints");
				if (sourceSkin.joints_count > WModelIO::kMaxJointsPerSkin)
					return fail("glTF import failed: skin " + std::to_string(skinIndex) + " has "
						+ std::to_string(sourceSkin.joints_count) + " joints, above the per-skin limit of "
						+ std::to_string(WModelIO::kMaxJointsPerSkin));

				WModelSkin skin;
				skin.Name = sourceSkin.name ? sourceSkin.name : ("Skin " + std::to_string(skinIndex));
				const size_t jointCount = static_cast<size_t>(sourceSkin.joints_count);
				skin.JointNames.resize(jointCount);
				skin.JointNodes.resize(jointCount);
				skin.JointParents.assign(jointCount, -1);
				skin.InverseBindMatrices.assign(jointCount, glm::mat4(1.0f));
				skin.BindTranslations.assign(jointCount, glm::vec3(0.0f));
				skin.BindRotations.assign(jointCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
				skin.BindScales.assign(jointCount, glm::vec3(1.0f));

				std::unordered_map<const cgltf_node*, int32_t> jointIndices;
				jointIndices.reserve(jointCount);
				for (size_t joint = 0; joint < jointCount; ++joint)
				{
					jointIndices.emplace(sourceSkin.joints[joint], static_cast<int32_t>(joint));
					skin.JointNodes[joint] = static_cast<uint32_t>(sourceSkin.joints[joint] - data->nodes);
				}

				if (sourceSkin.inverse_bind_matrices != nullptr)
				{
					for (size_t joint = 0; joint < jointCount; ++joint)
					{
						cgltf_float values[16] = {};
						if (!cgltf_accessor_read_float(sourceSkin.inverse_bind_matrices, joint, values, 16))
							return fail("glTF import failed: cannot read skin "
								+ std::to_string(skinIndex) + " inverseBindMatrices (joint "
								+ std::to_string(joint) + ")");
						skin.InverseBindMatrices[joint] = glm::make_mat4(values);
					}
				}

				for (size_t joint = 0; joint < jointCount; ++joint)
				{
					const cgltf_node& jointNode = *sourceSkin.joints[joint];
					skin.JointNames[joint] = jointNode.name != nullptr
						? jointNode.name : ("joint_" + std::to_string(joint));
					if (jointNode.parent != nullptr)
					{
						const auto parent = jointIndices.find(jointNode.parent);
						if (parent != jointIndices.end())
							skin.JointParents[joint] = parent->second;
					}
					if (jointNode.has_matrix)
					{
						const glm::mat4 matrix = glm::make_mat4(jointNode.matrix);
						glm::vec3 translation { 0.0f };
						glm::vec3 scale { 1.0f };
						glm::vec3 skew { 0.0f };
						glm::vec4 perspective { 0.0f };
						glm::quat rotation { 1.0f, 0.0f, 0.0f, 0.0f };
						if (!glm::decompose(matrix, scale, rotation, translation, skew, perspective))
							return fail("glTF import failed: skin " + std::to_string(skinIndex)
								+ " joint " + std::to_string(joint)
								+ " matrix cannot be decomposed into TRS (shear is not supported)");
						skin.BindTranslations[joint] = translation;
						skin.BindRotations[joint] = rotation;
						skin.BindScales[joint] = scale;
					}
					else
					{
						if (jointNode.has_translation)
							skin.BindTranslations[joint] = { jointNode.translation[0],
								jointNode.translation[1], jointNode.translation[2] };
						if (jointNode.has_rotation)
							skin.BindRotations[joint] = glm::quat(jointNode.rotation[3],
								jointNode.rotation[0], jointNode.rotation[1], jointNode.rotation[2]);
						if (jointNode.has_scale)
							skin.BindScales[joint] = { jointNode.scale[0], jointNode.scale[1],
								jointNode.scale[2] };
					}
				}
				model.Skins.push_back(std::move(skin));
			}
		}

		if (settings.ImportAnimations)
		{
			if (!bakeAnimations(*data, model.Animations))
				return false;
		}
		else if (data->animations_count > 0)
		{
			warn(warnings, "importAnimations is disabled: " + std::to_string(data->animations_count)
				+ " animation(s) were skipped");
		}

		if (!model.SkinVertices.empty())
			model.VertexLayoutId = WModelIO::kVertexLayoutSkinned;
		if ((!model.SkinVertices.empty()) != (model.VertexLayoutId == WModelIO::kVertexLayoutSkinned))
			return fail("glTF import failed: internal error building the skinned vertex layout");

		const std::string modelRelative = modelDirectory + modelName + ".wmodel";
		std::vector<GltfInMemoryOutput> outputs;
		outputs.reserve(pendingTextures.size() + materialDescs.size() + 1u);

		if (!settings.ExportMaterials)
		{
			warn(warnings, "exportMaterials is disabled: no .wmat files were produced; "
				"mesh material slots are empty");
			const size_t materialCount = materialPaths.size();
			model.MaterialSlots.assign(materialCount, std::string());
			materialPaths.clear();
			materialPaths.resize(materialCount);
			for (WModelSubmesh& submesh : model.Submeshes)
				submesh.MaterialSlot = -1;
		}
		for (const PendingTexture& texture : pendingTextures)
		{
			GltfInMemoryOutput output;
			output.LogicalPath = texture.RelativePath;
			output.Data = texture.WtexBytes;
			outputs.push_back(std::move(output));
		}
		for (size_t index = 0; index < materialDescs.size(); ++index)
		{
			if (materialPaths[index].empty())
				continue;
			GltfInMemoryOutput output;
			output.LogicalPath = materialPaths[index];
			output.Data = materialBytes[index];
			outputs.push_back(std::move(output));
		}

		model.Meta.Valid = true;
		model.Meta.SourceFingerprint = sourceFingerprint;
		model.Meta.ImporterVersion = metadata.ImporterVersion;
		model.Meta.SettingsHash = metadata.SettingsHash;
		model.Meta.UpAxis = metadata.UpAxis;
		model.Meta.Scale = metadata.Scale;
		model.Meta.SourcePath = metadata.SourceLogicalPath;
		model.Meta.HasSettings = true;
		model.Meta.Identity = AssetId {};
		if (!metadata.ContentRootAbsolute.empty())
		{
			const std::filesystem::path existing = std::filesystem::path(metadata.ContentRootAbsolute)
				/ std::filesystem::path(modelRelative);
			WModelData::MetaData previous;
			std::string previousError;
			if (WModelIO::ReadMeta(existing.string(), previous, &previousError)
				&& previous.Valid && previous.Identity.IsValid())
				model.Meta.Identity = previous.Identity;
		}
		if (!model.Meta.Identity.IsValid())
		{
			model.Meta.Identity = AssetId { Fnv1a64AssetIdentity(modelRelative) };
		}
		model.Meta.Settings = metadata.Settings;
		if (model.Meta.UpAxis > 1u)
			return fail("glTF import failed: invalid upAxis metadata value "
				+ std::to_string(model.Meta.UpAxis));
		if (!std::isfinite(model.Meta.Scale) || model.Meta.Scale <= 0.0f)
			return fail("glTF import failed: invalid scale metadata value "
				+ std::to_string(model.Meta.Scale));
		{
			std::vector<uint8_t> modelBytes = WModelIO::Serialize(model);
			WModelBounds verifiedBounds;
			WModelData::MetaData verifiedMeta;
			std::string verifyError;
			if (!WModelIO::ParseHeaderAndBounds(modelBytes.data(), modelBytes.size(), verifiedBounds, &verifiedMeta, &verifyError))
				return fail("glTF import failed: produced .wmodel is invalid: " + verifyError);
			GltfInMemoryOutput output;
			output.LogicalPath = modelRelative;
			output.Data = std::move(modelBytes);
			outputs.push_back(std::move(output));
		}

		if (result)
		{
			result->Summary.WModelPath = modelRelative;
			result->Summary.MaterialPaths = materialPaths;
			result->Summary.TexturePaths.reserve(pendingTextures.size());
			for (const PendingTexture& texture : pendingTextures)
				result->Summary.TexturePaths.push_back(texture.RelativePath);
			result->Summary.Warnings = warnings;
			result->Summary.VertexCount = static_cast<uint32_t>(model.Vertices.size());
			result->Summary.IndexCount = static_cast<uint32_t>(model.Indices.size());
			result->Summary.MeshCount = static_cast<uint32_t>(model.Meshes.size());
			result->Summary.SubmeshCount = static_cast<uint32_t>(model.Submeshes.size());
			result->Summary.NodeCount = static_cast<uint32_t>(model.Nodes.size());
			result->Summary.MaterialSlotCount = static_cast<uint32_t>(model.MaterialSlots.size());
			result->Summary.SourceFingerprint = sourceFingerprint;
			result->Summary.UpAxis = metadata.UpAxis;
			result->Metadata = metadata;
			result->Outputs = std::move(outputs);
		}
		WLD_CORE_INFO("[gltf] imported '{0}' -> {1} (meshes={2} submeshes={3} nodes={4} materials={5} textures={6} warnings={7}, bytes)",
			sourcePath, modelRelative, model.Meshes.size(), model.Submeshes.size(), model.Nodes.size(),
			model.MaterialSlots.size(), pendingTextures.size(), warnings.size());
		return true;
	}

	bool GltfImporter::ImportFile(const std::string& sourcePath, const std::string& outputRoot,
		GltfImportResult* result, std::string* error, const std::string& destinationLogicalDir)
	{
		return ImportFileImpl(sourcePath, outputRoot, nullptr, result, error, destinationLogicalDir);
	}

	bool GltfImporter::ImportFileWithSettings(const std::string& sourcePath, const std::string& outputRoot,
		const ModelImportSettings& settings, GltfImportResult* result, std::string* error,
		const std::string& destinationLogicalDir)
	{
		return ImportFileImpl(sourcePath, outputRoot, &settings, result, error, destinationLogicalDir);
	}

	bool GltfImporter::ImportFileImpl(const std::string& sourcePath, const std::string& outputRoot,
		const ModelImportSettings* explicitSettings, GltfImportResult* result, std::string* error,
		const std::string& destinationLogicalDir)
	{
		if (result)
			*result = GltfImportResult {};
		if (outputRoot.empty())
		{
			if (error) *error = "glTF import failed: output root is empty";
			return false;
		}

		std::string sourceLogicalPath;
		{
			std::error_code ec;
			const std::filesystem::path sourceAbsolute = std::filesystem::absolute(std::filesystem::path(sourcePath), ec);
			std::error_code rootError;
			const std::filesystem::path rootAbsolute = std::filesystem::absolute(std::filesystem::path(outputRoot), rootError);
			std::filesystem::path relative = (!ec && !rootError)
				? std::filesystem::relative(sourceAbsolute, rootAbsolute, ec)
				: std::filesystem::path();
			if (ec || relative.empty() || relative.is_absolute())
				relative = std::filesystem::path(sourcePath).filename();
			sourceLogicalPath = relative.generic_string();
		}
		std::string settingsWarning;
		const std::string existingModel = ModelImportSettings::FindProducedModel(
			std::filesystem::path(sourcePath).parent_path().string(), sourceLogicalPath);
		bool settingsFromAsset = false;
		const ModelImportSettings settings = explicitSettings ? *explicitSettings
			: ModelImportSettings::ResolveForImport(existingModel, &settingsWarning, &settingsFromAsset);
		if (result && !settingsWarning.empty())
			result->Warnings.push_back(settingsWarning);
		GltfImportMetadata metadata;
		metadata.ImporterVersion = 1;
		metadata.SettingsHash = ModelImportSettings::Hash(settings);
		metadata.UpAxis = settings.UpAxis;
		metadata.Scale = settings.Scale;
		metadata.LogicalModelPath.clear();
		metadata.DestinationLogicalDir = destinationLogicalDir;
		metadata.ContentRootAbsolute = std::filesystem::absolute(std::filesystem::path(outputRoot)).string();
		metadata.SourceLogicalPath = sourceLogicalPath;

		GltfImportBytesResult bytes;
		std::string importError;
		if (!ImportAsBytes(sourcePath, settings, metadata, &bytes, &importError))
		{
			if (error) *error = importError;
			return false;
		}

		const std::filesystem::path root(outputRoot);
		for (const GltfInMemoryOutput& output : bytes.Outputs)
		{
			std::string writeError;
			if (!WriteFileBytes(root / output.LogicalPath, output.Data.data(), output.Data.size(), &writeError))
			{
				if (error)
					*error = "glTF import failed: cannot write " + output.LogicalPath + ": " + writeError;
				return false;
			}
		}
		if (result)
			*result = bytes.Summary;
		if (error)
			error->clear();
		return true;
	}

	std::string ModelImportFileName(const std::filesystem::path& source)
	{
		std::string extension = source.extension().string();
		std::transform(extension.begin(), extension.end(), extension.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (extension != ".fbx") return SanitizeName(source.stem().string(), "model") + ".wmodel";
		std::string stem;
		for (unsigned char c : source.stem().string())
		{
			if (std::isalnum(c) || c == '-' || c == '_') stem.push_back(static_cast<char>(c));
			else if (c == ' ' || c == '.' || c == ':' || c == '/' || c == '\\') stem.push_back('_');
		}
		const size_t first = stem.find_first_not_of('_');
		return (first == std::string::npos ? "model" : stem.substr(first, stem.find_last_not_of('_') - first + 1)) + ".wmodel";
	}

	bool ImportNewModel(const std::filesystem::path& source, const std::filesystem::path& outputRoot,
		const std::string& destination, GltfImportResult& result, std::string& error)
	{
		namespace fs = std::filesystem;
		struct Staging
		{
			fs::path Directory;
			std::vector<fs::path> Created;
			~Staging()
			{
				std::error_code ec;
				for (const auto& file : Created) fs::remove(file, ec);
				if (!Directory.empty()) fs::remove_all(Directory, ec);
			}
		};
		const auto fail = [&](std::string detail) { error = std::move(detail); return false; };
		try
		{
			if (outputRoot.empty()) return fail("No output root");
			const fs::path base = fs::path(destination.empty() ? "models" : destination).lexically_normal();
			if (base.has_root_path() || (!base.empty() && *base.begin() == "..")) return fail("Invalid model destination");
			fs::create_directories(outputRoot);
			const auto root = fs::canonical(outputRoot);
			const auto file = ModelImportFileName(source);
			const auto stem = fs::path(file).stem().string();
			for (unsigned suffix = 1; suffix <= 10000; ++suffix)
			{
				const auto dir = suffix == 1 ? base : base / (stem + "_" + std::to_string(suffix));
				if (fs::exists(root / dir / file) || (suffix > 1 && fs::exists(root / dir))) continue;
				const auto candidate = fs::temp_directory_path() / ("we-model-" +
					std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(suffix));
				if (!fs::create_directory(candidate)) continue;
				Staging stage { candidate, {} };
				GltfImportResult imported;
				auto extension = source.extension().string();
				std::transform(extension.begin(), extension.end(), extension.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (extension == ".gltf" || extension == ".glb")
				{
					GltfImportMetadata metadata;
					std::error_code ec;
					const auto relative = fs::relative(source, root, ec);
					metadata.SourceLogicalPath = (!ec && !relative.empty()) ? relative.generic_string() : source.filename().string();
					metadata.ContentRootAbsolute = root.string();
					metadata.DestinationLogicalDir = dir.generic_string();
					const auto existing = ModelImportSettings::FindProducedModel(source.parent_path().string(), metadata.SourceLogicalPath);
					std::string warning;
					const auto settings = ModelImportSettings::ResolveForImport(existing, &warning);
					metadata.SettingsHash = ModelImportSettings::Hash(settings);
					metadata.UpAxis = settings.UpAxis;
					metadata.Scale = settings.Scale;
					GltfImportBytesResult data;
					if (!GltfImporter::ImportAsBytes(source.string(), settings, metadata, &data, &error)) return false;
					for (const auto& item : data.Outputs)
					{
						const auto logical = fs::path(item.LogicalPath).lexically_normal();
						if (logical.empty() || logical.has_root_path() || *logical.begin() == "..") return fail("Invalid model output");
						const auto path = stage.Directory / logical;
						if (fs::exists(path))
						{
							std::vector<uint8_t> previous;
							if (ReadSourceBytes(path.string(), previous) && previous == item.Data) continue;
							return fail("Duplicate model output " + logical.generic_string());
						}
						if (!WriteFileBytes(path, item.Data.data(), item.Data.size(), &error)) return false;
					}
					imported = std::move(data.Summary);
					if (!warning.empty()) imported.Warnings.push_back(warning);
				}
				else if (!ImportFile(source, stage.Directory, &imported, &error, dir.generic_string())) return false;
				if (fs::path(imported.WModelPath).lexically_normal() != (dir / file).lexically_normal())
					return fail("Unexpected model output " + imported.WModelPath);
				std::vector<fs::path> files;
				for (const auto& item : fs::recursive_directory_iterator(stage.Directory))
					if (item.is_regular_file()) files.push_back(item.path().lexically_relative(stage.Directory));
				// Make the model visible last. Two imports may share a material or texture leaf
				// even when their model names differ, so validate the entire set under the lock.
				std::stable_partition(files.begin(), files.end(), [](const fs::path& p) { return p.extension() != ".wmodel"; });
				static std::mutex commit;
				std::lock_guard<std::mutex> lock(commit);
				bool collision = false;
				std::vector<fs::path> publish;
				for (const auto& logical : files)
				{
					const auto target = root / logical;
					if (fs::weakly_canonical(target) != target.lexically_normal()) return fail("Linked model output " + logical.generic_string());
					if (!fs::exists(target)) { publish.push_back(logical); continue; }
					// The glTF reader can deliberately reuse a shared texture or material.
					// Only identical bytes or matching embedded data and import settings qualify.
					if (target.extension() == ".wtex")
					{
						TextureAssetFile existing, pending;
						std::string why;
						if (LoadTextureAssetFile(target, existing, why) && LoadTextureAssetFile(stage.Directory / logical, pending, why)
							&& !pending.Payload.empty() && existing.Payload == pending.Payload
							&& existing.Settings.Usage == pending.Settings.Usage
							&& existing.Settings.EffectiveCompression() == pending.Settings.EffectiveCompression()
							&& existing.Settings.EffectiveSrgb() == pending.Settings.EffectiveSrgb()) continue;
					}
					else if (target.extension() == ".wmat")
					{
						std::vector<uint8_t> saved, pending;
						if (ReadSourceBytes(target.string(), saved) && ReadSourceBytes((stage.Directory / logical).string(), pending)
							&& !saved.empty() && saved == pending) continue;
					}
					collision = true;
					break;
				}
				if (collision) continue;
				for (const auto& logical : publish)
				{
					const auto target = root / logical;
					fs::create_directories(target.parent_path());
					if (!fs::copy_file(stage.Directory / logical, target, fs::copy_options::none)) return fail("Cannot publish " + logical.generic_string());
					stage.Created.push_back(target);
					if (fs::file_size(target) == 0 || fs::file_size(target) != fs::file_size(stage.Directory / logical))
						return fail("Incomplete output " + logical.generic_string());
					if (target.extension() == ".wtex")
					{
						TextureAssetFile texture;
						if (!LoadTextureAssetFile(target, texture, error) || texture.Payload.empty()) return fail("Unreadable texture " + logical.generic_string());
					}
					else if (target.extension() == ".wclip")
					{
						WAnimationClipData clip;
						if (!WAnimationClipIO::ReadFile(target.string(), clip, &error)) return fail("Unreadable animation " + logical.generic_string());
					}
					else if (target.extension() == ".wskeleton")
					{
						WSkeletonData skeleton;
						if (!WSkeletonIO::ReadFile(target.string(), skeleton, &error)) return fail("Unreadable skeleton " + logical.generic_string());
					}
					else if (target.extension() == ".wmat")
					{
						std::string text;
						MaterialDocument material;
						if (!MaterialIO::ReadFileText(target.string(), text) || !MaterialIO::ParseDocument(text, material, &error).Success)
							return fail("Unreadable material " + logical.generic_string());
					}
				}
				WModelData check;
				if (!WModelIO::ReadFile((root / imported.WModelPath).string(), check, &error) || !check.Meta.Valid ||
					check.Vertices.size() != imported.VertexCount || check.Indices.size() != imported.IndexCount ||
					check.Meta.SourceFingerprint != imported.SourceFingerprint)
					return fail("Model reload mismatch " + imported.WModelPath + " " + error);
				result = std::move(imported);
				stage.Created.clear();
				return true;
			}
			return fail("No free model destination");
		}
		catch (const std::exception& ex) { return fail(ex.what()); }
	}

	bool ImportFile(const std::filesystem::path& sourcePath, const std::filesystem::path& outputRoot,
		GltfImportResult* result, std::string* error, const std::string& destinationLogicalDir)
	{
		std::string ext = sourcePath.extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(),
			[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
		if (ext == ".obj")
		{
			std::string warning;
			const ModelImportSettings settings = ModelImportSettings::ResolveForImport("", &warning);
			return ObjImporter::ImportFile(sourcePath.string(), outputRoot.string(), settings, result, error, destinationLogicalDir);
		}
		if (ext == ".fbx")
		{
			if (result)
				*result = GltfImportResult {};
			if (outputRoot.empty())
			{
				if (error) *error = "FBX import failed: output root is empty";
				return false;
			}
			std::string sourceLogicalPath;
			{
				std::error_code ec;
				const std::filesystem::path sourceAbsolute = std::filesystem::absolute(sourcePath, ec);
				std::error_code rootError;
				const std::filesystem::path rootAbsolute = std::filesystem::absolute(outputRoot, rootError);
				std::filesystem::path relative = (!ec && !rootError)
					? std::filesystem::relative(sourceAbsolute, rootAbsolute, ec)
					: std::filesystem::path();
				if (ec || relative.empty() || relative.is_absolute())
					relative = sourcePath.filename();
				sourceLogicalPath = relative.generic_string();
			}
			std::string settingsWarning;
			const std::string existingModel = ModelImportSettings::FindProducedModel(
				sourcePath.parent_path().string(), sourceLogicalPath);
			const ModelImportSettings settings = ModelImportSettings::ResolveForImport(existingModel, &settingsWarning);
			FbxImportResult fbxResult;
			if (!FbxImporter::ImportFileWithSettings(sourcePath.string(), outputRoot.string(), settings,
					&fbxResult, error, destinationLogicalDir))
				return false;
			if (result)
			{
				result->WModelPath = fbxResult.WModelPath;
				result->MaterialPaths = fbxResult.MaterialPaths;
				result->Warnings = fbxResult.Warnings;
				if (!settingsWarning.empty())
					result->Warnings.push_back(settingsWarning);
				result->VertexCount = fbxResult.VertexCount;
				result->IndexCount = fbxResult.IndexCount;
				result->SubmeshCount = fbxResult.SubmeshCount;
				result->UpAxis = settings.UpAxis;

				WModelData metaModel;
				std::string metaErr;
				const std::filesystem::path modelDiskPath = outputRoot / fbxResult.WModelPath;
				if (WModelIO::ReadMetadata(modelDiskPath.string(), metaModel, &metaErr))
				{
					result->MeshCount = static_cast<uint32_t>(metaModel.Meshes.size());
					result->NodeCount = static_cast<uint32_t>(metaModel.Nodes.size());
					result->MaterialSlotCount = static_cast<uint32_t>(metaModel.MaterialSlots.size());
					result->SourceFingerprint = metaModel.Meta.SourceFingerprint;
					result->UpAxis = metaModel.Meta.UpAxis;
				}
				else
				{
					result->MeshCount = (fbxResult.SubmeshCount > 0u) ? 1u : 0u;
					result->MaterialSlotCount = static_cast<uint32_t>(fbxResult.MaterialPaths.size());
				}

				std::unordered_set<std::string> seenTextures;
				for (const std::string& matRel : fbxResult.MaterialPaths)
				{
					std::string matText;
					const std::filesystem::path matDiskPath = outputRoot / matRel;
					if (!MaterialIO::ReadFileText(matDiskPath.string(), matText))
						continue;
					MaterialDesc matDesc;
					std::string parseErr;
					if (!MaterialIO::Parse(matText, matDesc, &parseErr).Success)
						continue;
					const std::string* texFields[] = {
						&matDesc.AlbedoTexture,
						&matDesc.NormalTexture,
						&matDesc.MetallicRoughnessTexture,
						&matDesc.OcclusionTexture,
						&matDesc.EmissiveTexture,
						&matDesc.HeightTexture,
						&matDesc.WrinkleNormalTexture
					};
					for (const std::string* texPath : texFields)
					{
						if (!texPath->empty() && seenTextures.insert(*texPath).second)
							result->TexturePaths.push_back(*texPath);
					}
				}
			}
			return true;
		}
		return GltfImporter::ImportFile(sourcePath.string(), outputRoot.string(), result, error,
			destinationLogicalDir);
	}
}
