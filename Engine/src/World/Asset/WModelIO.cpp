#include "wldpch.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/AssetId.h"

#include "World/Core/Application.h"
#include "World/Utils/Paths.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>

namespace World::Asset::WModelIO
{
	namespace
	{
		constexpr char kMagic[4] = { 'W', 'M', 'D', 'L' };
		constexpr char kCollisionMagic[4] = { 'C', 'O', 'L', 'L' };
		constexpr char kExtVertexMagic[4] = { 'E', 'X', 'T', 'V' };
		constexpr char kMorphMagic[4] = { 'M', 'R', 'P', 'H' };
		constexpr uint64_t kHeaderSize = 4u + 12u * 4u;
		// meta: sourceFingerprint(u64) + importerVersion(u32) + settingsHash(u64) +
		constexpr uint64_t kMetaSize = 8u + 4u + 8u + 1u + 4u + 4u + 8u;
		constexpr uint64_t kMinSkinBytes = 4u + 4u;
		constexpr uint64_t kMinAnimationBytes = 4u + 4u + 4u;  // nameLength + duration + channelCount
		constexpr uint64_t kMinChannelBytes = 4u + 1u + 4u;    // targetNode + path + keyCount
		constexpr uint64_t kMinKeyBytes = 4u + 16u;            // time + value(vec4)

		void AppendU32(std::vector<uint8_t>& out, uint32_t value)
		{
			out.push_back(static_cast<uint8_t>(value & 0xFFu));
			out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
			out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
			out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
		}

		void AppendI32(std::vector<uint8_t>& out, int32_t value)
		{
			AppendU32(out, static_cast<uint32_t>(value));
		}

		void AppendF32(std::vector<uint8_t>& out, float value)
		{
			uint32_t bits = 0;
			std::memcpy(&bits, &value, sizeof(bits));
			AppendU32(out, bits);
		}

		void AppendU8(std::vector<uint8_t>& out, uint8_t value)
		{
			out.push_back(value);
		}

		void AppendU64(std::vector<uint8_t>& out, uint64_t value)
		{
			AppendU32(out, static_cast<uint32_t>(value & 0xFFFFFFFFu));
			AppendU32(out, static_cast<uint32_t>((value >> 32) & 0xFFFFFFFFu));
		}

		void AppendVec2(std::vector<uint8_t>& out, const glm::vec2& value)
		{
			AppendF32(out, value.x);
			AppendF32(out, value.y);
		}

		void AppendVec3(std::vector<uint8_t>& out, const glm::vec3& value)
		{
			AppendF32(out, value.x);
			AppendF32(out, value.y);
			AppendF32(out, value.z);
		}

		void AppendVec4(std::vector<uint8_t>& out, const glm::vec4& value)
		{
			AppendF32(out, value.x);
			AppendF32(out, value.y);
			AppendF32(out, value.z);
			AppendF32(out, value.w);
		}

		void AppendQuat(std::vector<uint8_t>& out, const glm::quat& value)
		{
			AppendF32(out, value.x);
			AppendF32(out, value.y);
			AppendF32(out, value.z);
			AppendF32(out, value.w);
		}

		void AppendMat4(std::vector<uint8_t>& out, const glm::mat4& value)
		{
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					AppendF32(out, value[column][row]);
		}

		void AppendString(std::vector<uint8_t>& out, const std::string& value)
		{
			AppendU32(out, static_cast<uint32_t>(value.size()));
			out.insert(out.end(), value.begin(), value.end());
		}

		bool IsFiniteVec2(const glm::vec2& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y);
		}

		bool IsFiniteVec3(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool IsFiniteVec4(const glm::vec4& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z)
				&& std::isfinite(value.w);
		}

		bool IsFiniteQuat(const glm::quat& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z)
				&& std::isfinite(value.w);
		}

		bool IsFiniteMat4(const glm::mat4& value)
		{
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					if (!std::isfinite(value[column][row]))
						return false;
			return true;
		}

		struct Reader
		{
			const uint8_t* Data = nullptr;
			uint64_t Size = 0;
			uint64_t Offset = 0;
			std::string Error;

			bool Failed() const { return !Error.empty(); }
			uint64_t Remaining() const { return Size - Offset; }

			bool Ensure(uint64_t count, const char* what)
			{
				if (Failed())
					return false;
				if (count > Size - Offset)
				{
					Error = std::string("truncated while reading ") + what;
					return false;
				}
				return true;
			}

			bool ReadRaw(void* destination, uint64_t count, const char* what)
			{
				if (!Ensure(count, what))
					return false;
				std::memcpy(destination, Data + Offset, static_cast<size_t>(count));
				Offset += count;
				return true;
			}

			bool Skip(uint64_t count, const char* what)
			{
				if (!Ensure(count, what))
					return false;
				Offset += count;
				return true;
			}

			bool ReadU32(uint32_t& out, const char* what)
			{
				uint8_t bytes[4] = { 0, 0, 0, 0 };
				if (!ReadRaw(bytes, sizeof(bytes), what))
					return false;
				out = static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8)
					| (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
				return true;
			}

			bool ReadI32(int32_t& out, const char* what)
			{
				uint32_t raw = 0;
				if (!ReadU32(raw, what))
					return false;
				out = static_cast<int32_t>(raw);
				return true;
			}

			bool ReadF32(float& out, const char* what)
			{
				uint32_t raw = 0;
				if (!ReadU32(raw, what))
					return false;
				std::memcpy(&out, &raw, sizeof(out));
				return true;
			}

			bool ReadU64(uint64_t& out, const char* what)
			{
				uint32_t low = 0;
				uint32_t high = 0;
				if (!ReadU32(low, what) || !ReadU32(high, what))
					return false;
				out = static_cast<uint64_t>(low) | (static_cast<uint64_t>(high) << 32);
				return true;
			}

			bool ReadU8(uint8_t& out, const char* what)
			{
				if (!Ensure(1, what))
					return false;
				out = Data[Offset];
				++Offset;
				return true;
			}

			bool ReadVec2(glm::vec2& out, const char* what)
			{
				return ReadF32(out.x, what) && ReadF32(out.y, what);
			}

			bool ReadVec3(glm::vec3& out, const char* what)
			{
				return ReadF32(out.x, what) && ReadF32(out.y, what) && ReadF32(out.z, what);
			}

			bool ReadVec4(glm::vec4& out, const char* what)
			{
				return ReadF32(out.x, what) && ReadF32(out.y, what) && ReadF32(out.z, what)
					&& ReadF32(out.w, what);
			}

			bool ReadQuat(glm::quat& out, const char* what)
			{
				float x = 0.0f;
				float y = 0.0f;
				float z = 0.0f;
				float w = 1.0f;
				if (!ReadF32(x, what) || !ReadF32(y, what) || !ReadF32(z, what) || !ReadF32(w, what))
					return false;
				out = glm::quat(w, x, y, z);
				return true;
			}

			bool ReadMat4(glm::mat4& out, const char* what)
			{
				glm::mat4 value(1.0f);
				for (int column = 0; column < 4; ++column)
					for (int row = 0; row < 4; ++row)
						if (!ReadF32(value[column][row], what))
							return false;
				out = value;
				return true;
			}

			bool ReadString(std::string& out, uint32_t length, const char* what)
			{
				if (!Ensure(length, what))
					return false;
				out.assign(reinterpret_cast<const char*>(Data + Offset), length);
				Offset += length;
				return true;
			}
		};

		bool ReadMetaBlock(Reader& reader, WModelData::MetaData& meta, std::string& error)
		{
			meta.Valid = true;
			uint32_t metaReserved = 0;
			uint32_t sourcePathLength = 0;
			if (!reader.ReadU64(meta.SourceFingerprint, "meta.sourceFingerprint")
				|| !reader.ReadU32(meta.ImporterVersion, "meta.importerVersion")
				|| !reader.ReadU64(meta.SettingsHash, "meta.settingsHash")
				|| !reader.ReadU8(meta.UpAxis, "meta.upAxis")
				|| !reader.ReadF32(meta.Scale, "meta.scale")
				|| !reader.ReadU32(metaReserved, "meta.reserved")
				|| !reader.ReadU32(sourcePathLength, "meta.sourcePathLength")
				|| !reader.ReadString(meta.SourcePath, sourcePathLength, "meta.sourcePath"))
			{
				error = reader.Error;
				return false;
			}
			(void)metaReserved;
			if (meta.UpAxis > 1u)
			{
				error = "invalid meta.upAxis " + std::to_string(meta.UpAxis) + " (expected 0 or 1)";
				return false;
			}
			if (!std::isfinite(meta.Scale) || meta.Scale <= 0.0f)
			{
				error = "invalid meta.scale " + std::to_string(meta.Scale)
					+ " (expected a positive finite number)";
				return false;
			}
			uint8_t hasSettings = 0;
			if (!reader.ReadU8(hasSettings, "meta.hasSettings"))
			{
				error = reader.Error;
				return false;
			}
			if (hasSettings > 1u)
			{
				error = "invalid meta.hasSettings " + std::to_string(hasSettings) + " (expected 0 or 1)";
				return false;
			}
			if (hasSettings == 1u)
				{
				meta.HasSettings = true;
				ModelImportSettings& settings = meta.Settings;
				uint8_t flags[6] = {};
				uint8_t reuseTextures = 0;
				uint32_t sharedFolderLength = 0;
				if (!reader.ReadF32(settings.Scale, "meta.settings.scale")
					|| !reader.ReadU8(settings.UpAxis, "meta.settings.upAxis")
					|| !reader.ReadU8(flags[0], "meta.settings.exportMaterials")
					|| !reader.ReadU8(flags[1], "meta.settings.exportTextures")
					|| !reader.ReadU8(flags[2], "meta.settings.importAnimations")
					|| !reader.ReadU8(flags[3], "meta.settings.importSkins")
					|| !reader.ReadF32(settings.AnimationSampleRate, "meta.settings.animationSampleRate")
					|| !reader.ReadU8(flags[4], "meta.settings.generateNormals")
					|| !reader.ReadU8(flags[5], "meta.settings.reuseMaterials")
					|| !reader.ReadU8(reuseTextures, "meta.settings.reuseTextures")
					|| !reader.ReadU32(sharedFolderLength, "meta.settings.sharedFolderLength")
					|| !reader.ReadString(settings.SharedMaterialFolder, sharedFolderLength,
						"meta.settings.sharedMaterialFolder"))
				{
					error = reader.Error;
					return false;
				}
				settings.ExportMaterials = flags[0] != 0;
				settings.ExportTextures = flags[1] != 0;
				settings.ImportAnimations = flags[2] != 0;
				settings.ImportSkins = flags[3] != 0;
				settings.GenerateNormals = flags[4] != 0;
				settings.ReuseMaterials = flags[5] != 0;
				settings.ReuseTextures = reuseTextures != 0;
				if (settings.UpAxis > 1u)
				{
					error = "invalid meta.settings.upAxis " + std::to_string(settings.UpAxis) + " (expected 0 or 1)";
					return false;
				}
				if (!std::isfinite(settings.Scale) || settings.Scale <= 0.0f)
				{
					error = "invalid meta.settings.scale (expected a positive finite number)";
					return false;
				}
				if (!std::isfinite(settings.AnimationSampleRate) || settings.AnimationSampleRate <= 0.0f)
				{
					error = "invalid meta.settings.animationSampleRate (expected a positive finite number)";
					return false;
				}
			}   // hasSettings == 1
			if (!reader.ReadU64(meta.Identity.Value, "meta.assetId"))
			{
				error = reader.Error;
				return false;
			}
			return true;
		}

		bool ParseImpl(const uint8_t* bytes, size_t size, WModelData& out, std::string& error,
			bool includeGeometry = true)
		{
			out = WModelData {};
			if (bytes == nullptr || size < kHeaderSize)
			{
				error = "truncated: file is smaller than the .wmodel v6 header";
				return false;
			}

			Reader reader { bytes, static_cast<uint64_t>(size), 0, {} };

			char magic[4] = { 0, 0, 0, 0 };
			reader.ReadRaw(magic, sizeof(magic), "magic");
			if (std::memcmp(magic, kMagic, sizeof(kMagic)) != 0)
			{
				error = "bad magic: expected 'WMDL'";
				return false;
			}

			uint32_t version = 0;
			reader.ReadU32(version, "version");
			if (version < kMinSupportedVersion || version > kFormatVersion)
			{
				error = "unsupported .wmodel version " + std::to_string(version)
					+ " (this build reads versions " + std::to_string(kMinSupportedVersion)
					+ ".." + std::to_string(kFormatVersion)
					+ "); please re-import the source asset ";
				return false;
			}

			uint32_t flags = 0;
			uint32_t vertexLayoutId = 0;
			uint32_t reserved = 0;
			reader.ReadU32(flags, "flags");
			reader.ReadU32(vertexLayoutId, "vertexLayoutId");
			reader.ReadU32(reserved, "reserved");
			(void)reserved;
			if (GetVertexStride(vertexLayoutId) == 0u)
			{
				error = "unsupported vertex layout id " + std::to_string(vertexLayoutId)
					+ " (expected " + std::to_string(kVertexLayoutStandard) + " = position/normal/uv or "
					+ std::to_string(kVertexLayoutSkinned) + " = standard + joints/weights)";
				return false;
			}

			uint32_t vertexCount = 0;
			uint32_t indexCount = 0;
			uint32_t meshCount = 0;
			uint32_t submeshCount = 0;
			uint32_t nodeCount = 0;
			uint32_t materialSlotCount = 0;
			uint32_t skinCount = 0;
			uint32_t animationCount = 0;
			reader.ReadU32(vertexCount, "vertexCount");
			reader.ReadU32(indexCount, "indexCount");
			reader.ReadU32(meshCount, "meshCount");
			reader.ReadU32(submeshCount, "submeshCount");
			reader.ReadU32(nodeCount, "nodeCount");
			reader.ReadU32(materialSlotCount, "materialSlotCount");
			reader.ReadU32(skinCount, "jointCount(skin count)");
			reader.ReadU32(animationCount, "animationCount");
			if (reader.Failed())
			{
				error = reader.Error;
				return false;
			}
			if (size < kHeaderSize + kMetaSize)
			{
				error = "truncated: file is smaller than the .wmodel v6 meta block";
				return false;
			}

			if (static_cast<uint64_t>(vertexCount) * GetVertexStride(vertexLayoutId) > size)
			{
				error = "invalid vertexCount " + std::to_string(vertexCount) + ": larger than the file";
				return false;
			}
			if (static_cast<uint64_t>(indexCount) * sizeof(uint32_t) > size)
			{
				error = "invalid indexCount " + std::to_string(indexCount) + ": larger than the file";
				return false;
			}
			if (indexCount % 3u != 0u)
			{
				error = "invalid indexCount " + std::to_string(indexCount) + ": not a multiple of 3 (triangles only)";
				return false;
			}

			out.Flags = flags;
			out.VertexLayoutId = vertexLayoutId;

			if (!ReadMetaBlock(reader, out.Meta, error))
				return false;

			// Bounds
			if (!reader.ReadVec3(out.Bounds.Min, "bounds.min") || !reader.ReadVec3(out.Bounds.Max, "bounds.max"))
			{
				error = reader.Error;
				return false;
			}

			// Submeshes[]
			out.Submeshes.resize(submeshCount);
			for (uint32_t index = 0; index < submeshCount; ++index)
			{
				WModelSubmesh& submesh = out.Submeshes[index];
				const std::string label = "submesh " + std::to_string(index);
				if (!reader.ReadU32(submesh.IndexOffset, (label + ".indexOffset").c_str())
					|| !reader.ReadU32(submesh.IndexCount, (label + ".indexCount").c_str())
					|| !reader.ReadI32(submesh.MaterialSlot, (label + ".materialSlot").c_str())
					|| !reader.ReadVec3(submesh.Bounds.Min, (label + ".bounds.min").c_str())
					|| !reader.ReadVec3(submesh.Bounds.Max, (label + ".bounds.max").c_str()))
				{
					error = reader.Error;
					return false;
				}
				if (static_cast<uint64_t>(submesh.IndexOffset) + submesh.IndexCount > indexCount)
				{
					error = "submesh " + std::to_string(index) + " index range ["
						+ std::to_string(submesh.IndexOffset) + ", "
						+ std::to_string(static_cast<uint64_t>(submesh.IndexOffset) + submesh.IndexCount)
						+ ") is out of bounds (indexCount = " + std::to_string(indexCount) + ")";
					return false;
				}
				const int64_t slot = submesh.MaterialSlot;
				if (slot < -1 || slot >= static_cast<int64_t>(materialSlotCount))
				{
					error = "submesh " + std::to_string(index) + " references unknown material slot "
						+ std::to_string(slot) + " (materialSlotCount = " + std::to_string(materialSlotCount) + ")";
					return false;
				}
			}

			// Meshes[]
			out.Meshes.resize(meshCount);
			for (uint32_t index = 0; index < meshCount; ++index)
			{
				WModelMeshRange& range = out.Meshes[index];
				const std::string label = "mesh " + std::to_string(index);
				if (!reader.ReadU32(range.FirstSubmesh, (label + ".firstSubmesh").c_str())
					|| !reader.ReadU32(range.SubmeshCount, (label + ".submeshCount").c_str())
					|| !reader.ReadI32(range.SkinIndex, (label + ".skinIndex").c_str()))
				{
					error = reader.Error;
					return false;
				}
				if (static_cast<uint64_t>(range.FirstSubmesh) + range.SubmeshCount > submeshCount)
				{
					error = "mesh " + std::to_string(index) + " submesh range is out of bounds (submeshCount = "
						+ std::to_string(submeshCount) + ")";
					return false;
				}
				const int64_t skinIndex = range.SkinIndex;
				if (skinIndex < -1 || skinIndex >= static_cast<int64_t>(skinCount))
				{
					error = "mesh " + std::to_string(index) + " references unknown skin "
						+ std::to_string(skinIndex) + " (-1 = static, Skins[] length = "
						+ std::to_string(skinCount) + ")";
					return false;
				}
			}

			// Nodes[]
			out.Nodes.resize(nodeCount);
			for (uint32_t index = 0; index < nodeCount; ++index)
			{
				WModelNode& node = out.Nodes[index];
				const std::string label = "node " + std::to_string(index);
				uint32_t nameLength = 0;
				if (!reader.ReadI32(node.Parent, (label + ".parent").c_str())
					|| !reader.ReadI32(node.MeshIndex, (label + ".meshIndex").c_str())
					|| !reader.ReadVec3(node.Translation, (label + ".translation").c_str()))
				{
					error = reader.Error;
					return false;
				}
				float rotation[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
				if (!reader.ReadF32(rotation[0], (label + ".rotation.x").c_str())
					|| !reader.ReadF32(rotation[1], (label + ".rotation.y").c_str())
					|| !reader.ReadF32(rotation[2], (label + ".rotation.z").c_str())
					|| !reader.ReadF32(rotation[3], (label + ".rotation.w").c_str())
					|| !reader.ReadVec3(node.Scale, (label + ".scale").c_str())
					|| !reader.ReadU32(nameLength, (label + ".nameLength").c_str())
					|| !reader.ReadString(node.Name, nameLength, (label + ".name").c_str()))
				{
					error = reader.Error;
					return false;
				}
				node.Rotation = glm::quat(rotation[3], rotation[0], rotation[1], rotation[2]);
				if (node.Parent < -1 || node.Parent >= static_cast<int32_t>(nodeCount))
				{
					error = "node " + std::to_string(index) + " has out-of-range parent " + std::to_string(node.Parent);
					return false;
				}
				if (node.MeshIndex < -1 || node.MeshIndex >= static_cast<int32_t>(meshCount))
				{
					error = "node " + std::to_string(index) + " has out-of-range meshIndex "
						+ std::to_string(node.MeshIndex);
					return false;
				}
			}

			for (uint32_t index = 0; index < nodeCount; ++index)
			{
				int32_t current = static_cast<int32_t>(index);
				uint32_t steps = 0;
				while (current != -1)
				{
					if (++steps > nodeCount)
					{
						error = "node hierarchy contains a cycle (starting at node " + std::to_string(index) + ")";
						return false;
					}
					current = out.Nodes[static_cast<size_t>(current)].Parent;
				}
			}

			// MaterialSlots[]
			out.MaterialSlots.resize(materialSlotCount);
			for (uint32_t index = 0; index < materialSlotCount; ++index)
			{
				uint32_t pathLength = 0;
				const std::string label = "material slot " + std::to_string(index);
				if (!reader.ReadU32(pathLength, (label + " pathLength").c_str())
					|| !reader.ReadString(out.MaterialSlots[index], pathLength, (label + " path").c_str()))
				{
					error = reader.Error;
					return false;
				}
			}

			if (static_cast<uint64_t>(skinCount) * kMinSkinBytes > reader.Remaining())
			{
				error = "invalid jointCount " + std::to_string(skinCount)
					+ ": the Skins[] array is larger than the file";
				return false;
			}
			out.Skins.resize(skinCount);
			for (uint32_t index = 0; index < skinCount; ++index)
			{
				WModelSkin& skin = out.Skins[index];
				const std::string label = "skin " + std::to_string(index);
				uint32_t nameLength = 0;
				uint32_t jointCount = 0;
				if (!reader.ReadU32(nameLength, (label + ".nameLength").c_str())
					|| !reader.ReadString(skin.Name, nameLength, (label + ".name").c_str())
					|| !reader.ReadU32(jointCount, (label + ".jointCount").c_str()))
				{
					error = reader.Error;
					return false;
				}
				if (jointCount > kMaxJointsPerSkin)
				{
					error = label + " declares jointCount " + std::to_string(jointCount)
						+ ", above the per-skin limit of " + std::to_string(kMaxJointsPerSkin);
					return false;
				}

				skin.JointNames.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					const std::string jointLabel = label + " joint " + std::to_string(joint);
					uint32_t jointNameLength = 0;
					if (!reader.ReadU32(jointNameLength, (jointLabel + ".nameLength").c_str())
						|| !reader.ReadString(skin.JointNames[joint], jointNameLength,
							(jointLabel + ".name").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				skin.JointNodes.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					if (!reader.ReadU32(skin.JointNodes[joint],
						(label + " joint " + std::to_string(joint) + ".node").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				skin.JointParents.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					if (!reader.ReadI32(skin.JointParents[joint],
						(label + " joint " + std::to_string(joint) + ".parent").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				skin.InverseBindMatrices.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					if (!reader.ReadMat4(skin.InverseBindMatrices[joint],
						(label + " joint " + std::to_string(joint) + ".inverseBind").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				skin.BindTranslations.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					if (!reader.ReadVec3(skin.BindTranslations[joint],
						(label + " joint " + std::to_string(joint) + ".bindTranslation").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				skin.BindRotations.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					if (!reader.ReadQuat(skin.BindRotations[joint],
						(label + " joint " + std::to_string(joint) + ".bindRotation").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				skin.BindScales.resize(jointCount);
				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					if (!reader.ReadVec3(skin.BindScales[joint],
						(label + " joint " + std::to_string(joint) + ".bindScale").c_str()))
					{
						error = reader.Error;
						return false;
					}
				}

				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					const std::string jointLabel = label + " joint " + std::to_string(joint);
					const int32_t parent = skin.JointParents[joint];
					if (parent < -1 || parent >= static_cast<int32_t>(jointCount))
					{
						error = jointLabel + " has out-of-range parent " + std::to_string(parent)
							+ " (jointCount = " + std::to_string(jointCount) + ")";
						return false;
					}
					if (skin.JointNodes[joint] >= nodeCount)
					{
						error = jointLabel + " references node " + std::to_string(skin.JointNodes[joint])
							+ " (nodeCount = " + std::to_string(nodeCount) + ")";
						return false;
					}
					if (!IsFiniteMat4(skin.InverseBindMatrices[joint])
						|| !IsFiniteVec3(skin.BindTranslations[joint])
						|| !IsFiniteQuat(skin.BindRotations[joint])
						|| !IsFiniteVec3(skin.BindScales[joint]))
					{
						error = jointLabel + " has a non-finite bind pose or inverse bind matrix";
						return false;
					}
				}

				for (uint32_t joint = 0; joint < jointCount; ++joint)
				{
					int32_t current = static_cast<int32_t>(joint);
					uint32_t steps = 0;
					while (current != -1)
					{
						if (++steps > jointCount)
						{
							error = label + " joint hierarchy contains a cycle (starting at joint "
								+ std::to_string(joint) + ")";
							return false;
						}
						current = skin.JointParents[static_cast<size_t>(current)];
					}
				}
			}

			if (static_cast<uint64_t>(animationCount) * kMinAnimationBytes > reader.Remaining())
			{
				error = "invalid animationCount " + std::to_string(animationCount)
					+ ": the Animations[] array is larger than the file";
				return false;
			}
			out.Animations.resize(animationCount);
			for (uint32_t index = 0; index < animationCount; ++index)
			{
				WModelAnimation& animation = out.Animations[index];
				const std::string label = "animation " + std::to_string(index);
				uint32_t nameLength = 0;
				uint32_t channelCount = 0;
				if (!reader.ReadU32(nameLength, (label + ".nameLength").c_str())
					|| !reader.ReadString(animation.Name, nameLength, (label + ".name").c_str())
					|| !reader.ReadF32(animation.Duration, (label + ".duration").c_str())
					|| !reader.ReadU32(channelCount, (label + ".channelCount").c_str()))
				{
					error = reader.Error;
					return false;
				}
				if (!std::isfinite(animation.Duration) || animation.Duration < 0.0f)
				{
					error = label + " has invalid duration " + std::to_string(animation.Duration)
						+ " (expected a non-negative finite number)";
					return false;
				}
				if (static_cast<uint64_t>(channelCount) * kMinChannelBytes > reader.Remaining())
				{
					error = label + " declares channelCount " + std::to_string(channelCount)
						+ ": larger than the file";
					return false;
				}
				animation.Channels.resize(channelCount);
				for (uint32_t channelIndex = 0; channelIndex < channelCount; ++channelIndex)
				{
					WModelAnimationChannel& channel = animation.Channels[channelIndex];
					const std::string channelLabel = label + " channel " + std::to_string(channelIndex);
					uint8_t path = 0;
					uint32_t keyCount = 0;
					if (!reader.ReadU32(channel.TargetNode, (channelLabel + ".targetNode").c_str())
						|| !reader.ReadU8(path, (channelLabel + ".path").c_str())
						|| !reader.ReadU32(keyCount, (channelLabel + ".keyCount").c_str()))
					{
						error = reader.Error;
						return false;
					}
					if (path > static_cast<uint8_t>(WModelAnimationPath::Scale))
					{
						error = channelLabel + " has invalid path " + std::to_string(path)
							+ " (expected 0 = T, 1 = R, 2 = S)";
						return false;
					}
					channel.Path = static_cast<WModelAnimationPath>(path);
					if (channel.TargetNode >= nodeCount)
					{
						error = channelLabel + " targets node " + std::to_string(channel.TargetNode)
							+ " but the model has " + std::to_string(nodeCount) + " node(s)";
						return false;
					}
					if (static_cast<uint64_t>(keyCount) * kMinKeyBytes > reader.Remaining())
					{
						error = channelLabel + " declares keyCount " + std::to_string(keyCount)
							+ ": larger than the file";
						return false;
					}
					channel.Keys.resize(keyCount);
					for (uint32_t keyIndex = 0; keyIndex < keyCount; ++keyIndex)
					{
						WModelAnimationKey& key = channel.Keys[keyIndex];
						const std::string keyLabel = channelLabel + " key " + std::to_string(keyIndex);
						if (!reader.ReadF32(key.Time, (keyLabel + ".time").c_str())
							|| !reader.ReadVec4(key.Value, (keyLabel + ".value").c_str()))
						{
							error = reader.Error;
							return false;
						}
						if (!std::isfinite(key.Time) || !IsFiniteVec4(key.Value))
						{
							error = keyLabel + " is not finite";
							return false;
						}
					}
				}
			}

			// VertexData / Indices
			const bool skinnedVertices = vertexLayoutId == kVertexLayoutSkinned;
			if (!includeGeometry)
			{
				const uint64_t vertexBytes = static_cast<uint64_t>(vertexCount) * GetVertexStride(vertexLayoutId);
				const uint64_t indexBytes = static_cast<uint64_t>(indexCount) * sizeof(uint32_t);
				if (!reader.Skip(vertexBytes, "vertex data") || !reader.Skip(indexBytes, "index data"))
				{
					error = reader.Error;
					return false;
				}
			}
			else
			{
				out.Vertices.resize(vertexCount);
				if (skinnedVertices)
					out.SkinVertices.resize(vertexCount);
				for (uint32_t index = 0; index < vertexCount; ++index)
				{
					if (!reader.ReadRaw(&out.Vertices[index], sizeof(WModelVertex), "vertex data"))
					{
						error = reader.Error;
						return false;
					}
					if (!skinnedVertices)
						continue;
					if (!reader.ReadRaw(&out.SkinVertices[index], sizeof(WModelSkinVertex), "vertex skin data"))
					{
						error = reader.Error;
						return false;
					}
					const WModelSkinVertex& skinVertex = out.SkinVertices[index];
					for (int component = 0; component < 4; ++component)
					{
						const float joint = skinVertex.Joints[component];
						if (!std::isfinite(joint) || joint < 0.0f
							|| joint > static_cast<float>(kMaxJointsPerSkin - 1u) || std::floor(joint) != joint)
						{
							error = "vertex " + std::to_string(index) + " has invalid joint index "
								+ std::to_string(joint) + " (expected an integer in 0.."
								+ std::to_string(kMaxJointsPerSkin - 1u) + ")";
							return false;
						}
						if (!std::isfinite(skinVertex.Weights[component]))
						{
							error = "vertex " + std::to_string(index) + " has a non-finite skin weight";
							return false;
						}
					}
				}
				out.Indices.resize(indexCount);
				if (indexCount > 0
					&& !reader.ReadRaw(out.Indices.data(), static_cast<uint64_t>(indexCount) * sizeof(uint32_t),
						"index data"))
				{
					error = reader.Error;
					return false;
				}
			}

			out.Collision = ModelCollisionData{};
			while (reader.Remaining() >= 4u)
			{
				char blockMagic[4] = { 0, 0, 0, 0 };
				if (!reader.ReadRaw(blockMagic, sizeof(blockMagic), "block magic"))
				{
					error = reader.Error;
					return false;
				}
				if (std::memcmp(blockMagic, kCollisionMagic, sizeof(kCollisionMagic)) == 0)
				{
					if (!reader.ReadU8(out.Collision.CollisionType, "collision.type")
						|| !reader.ReadU32(out.Collision.HullCount, "collision.hullCount")
						|| !reader.ReadF32(out.Collision.ConcavityThreshold, "collision.concavityThreshold")
						|| !reader.ReadU32(out.Collision.MaxVerticesPerHull, "collision.maxVerticesPerHull"))
					{
						error = reader.Error;
						return false;
					}
					uint32_t profileLength = 0;
					if (!reader.ReadU32(profileLength, "collision.profileLength")
						|| !reader.ReadString(out.Collision.DefaultCollisionProfile, profileLength, "collision.defaultProfile"))
					{
						error = reader.Error;
						return false;
					}
					uint32_t hullCount = 0;
					if (!reader.ReadU32(hullCount, "collision.hullsCount"))
					{
						error = reader.Error;
						return false;
					}
					if (static_cast<uint64_t>(hullCount) * 16u > reader.Remaining())
					{
						error = "collision declares hullCount " + std::to_string(hullCount)
							+ ": larger than remaining file";
						return false;
					}
					out.Collision.ConvexHulls.resize(hullCount);
					for (uint32_t h = 0; h < hullCount; ++h)
					{
						ConvexHull& hull = out.Collision.ConvexHulls[h];
						if (!reader.ReadVec3(hull.Center, "collision.hull.center")
							|| !reader.ReadF32(hull.Volume, "collision.hull.volume"))
						{
							error = reader.Error;
							return false;
						}
						uint32_t hullVertCount = 0;
						if (!reader.ReadU32(hullVertCount, "collision.hull.vertexCount"))
						{
							error = reader.Error;
							return false;
						}
						if (static_cast<uint64_t>(hullVertCount) * 12u > reader.Remaining())
						{
							error = "collision hull declares vertexCount " + std::to_string(hullVertCount)
								+ ": larger than remaining file";
							return false;
						}
						hull.Vertices.resize(hullVertCount);
						for (uint32_t v = 0; v < hullVertCount; ++v)
						{
							if (!reader.ReadVec3(hull.Vertices[v], "collision.hull.vertex"))
							{
								error = reader.Error;
								return false;
							}
						}
						uint32_t hullIndexCount = 0;
						if (!reader.ReadU32(hullIndexCount, "collision.hull.indexCount"))
						{
							error = reader.Error;
							return false;
						}
						if (static_cast<uint64_t>(hullIndexCount) * sizeof(uint32_t) > reader.Remaining())
						{
							error = "collision hull declares indexCount " + std::to_string(hullIndexCount)
								+ ": larger than remaining file";
							return false;
						}
						hull.Indices.resize(hullIndexCount);
						if (hullIndexCount > 0
							&& !reader.ReadRaw(hull.Indices.data(), static_cast<uint64_t>(hullIndexCount) * sizeof(uint32_t),
								"collision.hull.indices"))
						{
							error = reader.Error;
							return false;
						}
					}
				}
				else if (std::memcmp(blockMagic, kExtVertexMagic, sizeof(kExtVertexMagic)) == 0)
				{
					uint32_t extFlags = 0;
					if (!reader.ReadU32(extFlags, "extv.flags"))
					{
						error = reader.Error;
						return false;
					}
					out.HasUv1 = (extFlags & 2u) != 0u;
					out.HasColors = (extFlags & 4u) != 0u;
					out.HasSkin8 = (extFlags & 8u) != 0u;
					if (!includeGeometry)
					{
						uint64_t skipBytes = 0;
						if ((extFlags & 1u) != 0u) skipBytes += static_cast<uint64_t>(vertexCount) * sizeof(glm::vec4);
						if ((extFlags & 2u) != 0u) skipBytes += static_cast<uint64_t>(vertexCount) * sizeof(glm::vec2);
						if ((extFlags & 4u) != 0u) skipBytes += static_cast<uint64_t>(vertexCount) * sizeof(glm::vec4);
						if ((extFlags & 8u) != 0u) skipBytes += static_cast<uint64_t>(vertexCount) * sizeof(WModelSkinVertex);
						if (!reader.Skip(skipBytes, "extv.payload"))
						{
							error = reader.Error;
							return false;
						}
						continue;
					}
					if ((extFlags & 1u) != 0u)
					{
						if (static_cast<uint64_t>(vertexCount) * sizeof(glm::vec4) > reader.Remaining())
						{
							error = "extv.tangents exceeds remaining file size";
							return false;
						}
						out.Tangents.resize(vertexCount);
						for (uint32_t v = 0; v < vertexCount; ++v)
						{
							if (!reader.ReadVec4(out.Tangents[v], "extv.tangent") || !IsFiniteVec4(out.Tangents[v]))
							{
								error = reader.Failed() ? reader.Error : "extv.tangent contains non-finite value";
								return false;
							}
						}
					}
					if ((extFlags & 2u) != 0u)
					{
						if (static_cast<uint64_t>(vertexCount) * sizeof(glm::vec2) > reader.Remaining())
						{
							error = "extv.texCoords1 exceeds remaining file size";
							return false;
						}
						out.TexCoords1.resize(vertexCount);
						for (uint32_t v = 0; v < vertexCount; ++v)
						{
							if (!reader.ReadVec2(out.TexCoords1[v], "extv.uv1") || !IsFiniteVec2(out.TexCoords1[v]))
							{
								error = reader.Failed() ? reader.Error : "extv.uv1 contains non-finite value";
								return false;
							}
						}
					}
					if ((extFlags & 4u) != 0u)
					{
						if (static_cast<uint64_t>(vertexCount) * sizeof(glm::vec4) > reader.Remaining())
						{
							error = "extv.colors exceeds remaining file size";
							return false;
						}
						out.Colors.resize(vertexCount);
						for (uint32_t v = 0; v < vertexCount; ++v)
						{
							if (!reader.ReadVec4(out.Colors[v], "extv.color") || !IsFiniteVec4(out.Colors[v]))
							{
								error = reader.Failed() ? reader.Error : "extv.color contains non-finite value";
								return false;
							}
						}
					}
					if ((extFlags & 8u) != 0u)
					{
						if (static_cast<uint64_t>(vertexCount) * sizeof(WModelSkinVertex) > reader.Remaining())
						{
							error = "extv.skinVertices1 exceeds remaining file size";
							return false;
						}
						out.SkinVertices1.resize(vertexCount);
						for (uint32_t v = 0; v < vertexCount; ++v)
						{
							if (!reader.ReadRaw(&out.SkinVertices1[v], sizeof(WModelSkinVertex), "extv.skin1"))
							{
								error = reader.Error;
								return false;
							}
							for (int c = 0; c < 4; ++c)
							{
								const float j = out.SkinVertices1[v].Joints[c];
								if (!std::isfinite(j) || j < 0.0f || j > static_cast<float>(kMaxJointsPerSkin - 1u)
									|| std::floor(j) != j || !std::isfinite(out.SkinVertices1[v].Weights[c]))
								{
									error = "extv.skin1 contains invalid joint/weight";
									return false;
								}
							}
						}
					}
				}
				else if (std::memcmp(blockMagic, kMorphMagic, sizeof(kMorphMagic)) == 0)
				{
					uint32_t targetCount = 0;
					if (!reader.ReadU32(targetCount, "morph.targetCount"))
					{
						error = reader.Error;
						return false;
					}
					if (targetCount > kMaxMorphTargets)
					{
						error = "morph.targetCount " + std::to_string(targetCount)
							+ " exceeds limit " + std::to_string(kMaxMorphTargets);
						return false;
					}
					out.DefaultMorphWeights.resize(targetCount, 0.0f);
					for (uint32_t t = 0; t < targetCount; ++t)
					{
						if (!reader.ReadF32(out.DefaultMorphWeights[t], "morph.defaultWeight")
							|| !std::isfinite(out.DefaultMorphWeights[t]))
						{
							error = reader.Failed() ? reader.Error : "morph.defaultWeight is non-finite";
							return false;
						}
					}
					out.MorphTargets.resize(targetCount);
					for (uint32_t t = 0; t < targetCount; ++t)
					{
						WModelMorphTarget& mt = out.MorphTargets[t];
						uint32_t nameLen = 0;
						uint32_t mask = 0;
						if (!reader.ReadU32(nameLen, "morph.nameLen")
							|| !reader.ReadString(mt.Name, nameLen, "morph.name")
							|| !reader.ReadU32(mask, "morph.mask"))
						{
							error = reader.Error;
							return false;
						}
						const auto readDeltas = [&](std::vector<glm::vec3>& dst, const char* what) -> bool
						{
							if (static_cast<uint64_t>(vertexCount) * sizeof(glm::vec3) > reader.Remaining())
							{
								error = std::string(what) + " exceeds remaining file size";
								return false;
							}
							dst.resize(vertexCount);
							for (uint32_t v = 0; v < vertexCount; ++v)
							{
								if (!reader.ReadVec3(dst[v], what) || !IsFiniteVec3(dst[v]))
								{
									error = reader.Failed() ? reader.Error : std::string(what) + " is non-finite";
									return false;
								}
							}
							return true;
						};
						if (!includeGeometry)
						{
							uint64_t skipDeltas = 0;
							if ((mask & 1u) != 0u) skipDeltas += static_cast<uint64_t>(vertexCount) * sizeof(glm::vec3);
							if ((mask & 2u) != 0u) skipDeltas += static_cast<uint64_t>(vertexCount) * sizeof(glm::vec3);
							if ((mask & 4u) != 0u) skipDeltas += static_cast<uint64_t>(vertexCount) * sizeof(glm::vec3);
							if (!reader.Skip(skipDeltas, "morph.deltas"))
							{
								error = reader.Error;
								return false;
							}
						}
						else
						{
							if ((mask & 1u) != 0u && !readDeltas(mt.PositionDeltas, "morph.posDeltas"))
								return false;
							if ((mask & 2u) != 0u && !readDeltas(mt.NormalDeltas, "morph.normalDeltas"))
								return false;
							if ((mask & 4u) != 0u && !readDeltas(mt.TangentDeltas, "morph.tangentDeltas"))
								return false;
						}
					}
					uint32_t animBlockCount = 0;
					if (!reader.ReadU32(animBlockCount, "morph.animBlockCount"))
					{
						error = reader.Error;
						return false;
					}
					for (uint32_t b = 0; b < animBlockCount; ++b)
					{
						uint32_t animIndex = 0;
						uint32_t channelCount = 0;
						if (!reader.ReadU32(animIndex, "morph.animIndex")
							|| !reader.ReadU32(channelCount, "morph.channelCount"))
						{
							error = reader.Error;
							return false;
						}
						if (animIndex >= out.Animations.size())
						{
							error = "morph.animIndex out of range";
							return false;
						}
						auto& channels = out.Animations[animIndex].MorphChannels;
						channels.resize(channelCount);
						for (uint32_t c = 0; c < channelCount; ++c)
						{
							WModelMorphAnimationChannel& ch = channels[c];
							uint32_t keyCount = 0;
							if (!reader.ReadU32(ch.TargetNode, "morph.ch.node")
								|| !reader.ReadU32(ch.TargetCount, "morph.ch.targetCount")
								|| !reader.ReadU32(keyCount, "morph.ch.keyCount"))
							{
								error = reader.Error;
								return false;
							}
							if (ch.TargetCount > kMaxMorphTargets
								|| static_cast<uint64_t>(keyCount) * (1u + ch.TargetCount) * 4u > reader.Remaining())
							{
								error = "morph animation channel size exceeds remaining file";
								return false;
							}
							ch.Times.resize(keyCount);
							for (uint32_t k = 0; k < keyCount; ++k)
							{
								if (!reader.ReadF32(ch.Times[k], "morph.ch.time") || !std::isfinite(ch.Times[k]))
								{
									error = reader.Failed() ? reader.Error : "morph.ch.time is non-finite";
									return false;
								}
							}
							ch.Weights.resize(static_cast<size_t>(keyCount) * ch.TargetCount);
							for (size_t wi = 0; wi < ch.Weights.size(); ++wi)
							{
								if (!reader.ReadF32(ch.Weights[wi], "morph.ch.weight") || !std::isfinite(ch.Weights[wi]))
								{
									error = reader.Failed() ? reader.Error : "morph.ch.weight is non-finite";
									return false;
								}
							}
						}
					}
				}
				else
				{
					error = "unknown trailing block or invalid collision magic";
					return false;
				}
			}
			if (reader.Remaining() > 0)
			{
				error = "trailing bytes after .wmodel payload (" + std::to_string(reader.Remaining())
					+ " unexpected byte(s))";
				return false;
			}

			if (reader.Offset != reader.Size)
			{
				error = "trailing bytes after .wmodel payload (" + std::to_string(reader.Size - reader.Offset)
					+ " unexpected byte(s))";
				return false;
			}
			return true;
		}

		bool ParseMetaImpl(const uint8_t* bytes, size_t size, WModelData::MetaData& out, std::string& error)
		{
			out = WModelData::MetaData {};
			if (bytes == nullptr || size < kHeaderSize)
			{
				error = "truncated: file is smaller than the .wmodel header";
				return false;
			}
			Reader reader { bytes, static_cast<uint64_t>(size), 0, {} };
			char magic[4] = { 0, 0, 0, 0 };
			reader.ReadRaw(magic, sizeof(magic), "magic");
			if (std::memcmp(magic, kMagic, sizeof(kMagic)) != 0)
			{
				error = "bad magic: expected 'WMDL'";
				return false;
			}
			uint32_t version = 0;
			reader.ReadU32(version, "version");
			if (version < kMinSupportedVersion || version > kFormatVersion)
			{
				error = "unsupported .wmodel version " + std::to_string(version)
					+ " (this build reads versions " + std::to_string(kMinSupportedVersion)
					+ ".." + std::to_string(kFormatVersion)
					+ "); please re-import the source asset ";
				return false;
			}
			for (int index = 0; index < 3 + 8; ++index)
			{
				uint32_t skipped = 0;
				reader.ReadU32(skipped, "header");
			}
			if (reader.Failed())
			{
				error = reader.Error;
				return false;
			}
			return ReadMetaBlock(reader, out, error);
		}

		bool ReadBytesLimit(const std::string& path, std::vector<uint8_t>& bytes, size_t maxBytes, std::string* error)
		{
			if (path.empty())
			{
				if (error) *error = "path is empty";
				return false;
			}
			if (Application::HasInstance())
			{
				std::error_code vfsError;
				if (Application::Get().GetContext().Vfs().Read(path, bytes, vfsError) && !bytes.empty())
				{
					if (maxBytes > 0 && bytes.size() > maxBytes)
						bytes.resize(maxBytes);
					if (error) error->clear();
					return true;
				}
			}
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

			std::error_code directEc;
			const auto readStream = [maxBytes](std::ifstream& stream, std::vector<uint8_t>& outBytes) -> bool
			{
				stream.seekg(0, std::ios::end);
				const std::streamoff total = stream.tellg();
				if (total <= 0)
					return false;
				stream.seekg(0, std::ios::beg);
				const size_t targetSize = maxBytes > 0
					? std::min(static_cast<size_t>(total), maxBytes)
					: static_cast<size_t>(total);
				outBytes.resize(targetSize);
				stream.read(reinterpret_cast<char*>(outBytes.data()), static_cast<std::streamsize>(targetSize));
				outBytes.resize(static_cast<size_t>(stream.gcount()));
				return !outBytes.empty();
			};
			if (std::filesystem::exists(path, directEc))
			{
				std::ifstream directFile(path, std::ios::binary);
				if (directFile && readStream(directFile, bytes))
				{
					if (error) error->clear();
					return true;
				}
			}
			const std::filesystem::path candidates[] = {
				engineSubpath.empty() ? (World::Paths::AssetRoot() / path)
					: (World::Paths::EngineContentRoot() / engineSubpath),
			};
			for (const std::filesystem::path& candidate : candidates)
			{
				std::ifstream file(candidate, std::ios::binary);
				if (!file || !readStream(file, bytes))
					continue;
				if (error) error->clear();
				return true;
			}
			if (error) *error = "cannot open '" + path + "'";
			return false;
		}

		bool ReadBytes(const std::string& path, std::vector<uint8_t>& bytes, std::string* error)
		{
			return ReadBytesLimit(path, bytes, 0, error);
		}
	}

	uint32_t GetVertexStride(uint32_t vertexLayoutId)
	{
		switch (vertexLayoutId)
		{
		case kVertexLayoutStandard:
			return static_cast<uint32_t>(sizeof(WModelVertex));
		case kVertexLayoutSkinned:
			return static_cast<uint32_t>(sizeof(WModelVertex) + sizeof(WModelSkinVertex));
		default:
			return 0u;
		}
	}

	std::vector<uint8_t> Serialize(const WModelData& data)
	{
		const bool skinnedVertices = data.VertexLayoutId == kVertexLayoutSkinned;
		std::vector<uint8_t> out;
		out.reserve(static_cast<size_t>(kHeaderSize + kMetaSize)
			+ data.Meta.SourcePath.size() + 4u
			+ data.Vertices.size() * (sizeof(WModelVertex) + (skinnedVertices ? sizeof(WModelSkinVertex) : 0u))
			+ data.Indices.size() * sizeof(uint32_t)
			+ data.Submeshes.size() * (3u * 4u + 6u * 4u)
			+ data.Meshes.size() * 12u
			+ data.Nodes.size() * (2u * 4u + 10u * 4u + 4u)
			+ data.MaterialSlots.size() * 4u
			+ data.Skins.size() * (kMinSkinBytes + 32u)
			+ data.Animations.size() * kMinAnimationBytes);

		out.insert(out.end(), kMagic, kMagic + sizeof(kMagic));
		AppendU32(out, kFormatVersion);
		AppendU32(out, data.Flags);
		AppendU32(out, data.VertexLayoutId);
		AppendU32(out, 0u);   // reserved
		AppendU32(out, static_cast<uint32_t>(data.Vertices.size()));
		AppendU32(out, static_cast<uint32_t>(data.Indices.size()));
		AppendU32(out, static_cast<uint32_t>(data.Meshes.size()));
		AppendU32(out, static_cast<uint32_t>(data.Submeshes.size()));
		AppendU32(out, static_cast<uint32_t>(data.Nodes.size()));
		AppendU32(out, static_cast<uint32_t>(data.MaterialSlots.size()));
		AppendU32(out, static_cast<uint32_t>(data.Skins.size()));
		AppendU32(out, static_cast<uint32_t>(data.Animations.size()));

		AppendU64(out, data.Meta.SourceFingerprint);
		AppendU32(out, data.Meta.ImporterVersion);
		AppendU64(out, data.Meta.SettingsHash);
		AppendU8(out, data.Meta.UpAxis);
		AppendF32(out, data.Meta.Scale);
		AppendU32(out, 0u);   // meta reserved
		AppendString(out, data.Meta.SourcePath);
		AppendU8(out, data.Meta.HasSettings ? 1u : 0u);
		if (data.Meta.HasSettings)
		{
			const ModelImportSettings& settings = data.Meta.Settings;
			AppendF32(out, settings.Scale);
			AppendU8(out, settings.UpAxis);
			AppendU8(out, settings.ExportMaterials ? 1u : 0u);
			AppendU8(out, settings.ExportTextures ? 1u : 0u);
			AppendU8(out, settings.ImportAnimations ? 1u : 0u);
			AppendU8(out, settings.ImportSkins ? 1u : 0u);
			AppendF32(out, settings.AnimationSampleRate);
			AppendU8(out, settings.GenerateNormals ? 1u : 0u);
			AppendU8(out, settings.ReuseMaterials ? 1u : 0u);
			AppendU8(out, settings.ReuseTextures ? 1u : 0u);
			AppendString(out, settings.SharedMaterialFolder);
		}
		AppendU64(out, data.Meta.Identity.Value);
		AppendVec3(out, data.Bounds.Min);
		AppendVec3(out, data.Bounds.Max);

		for (const WModelSubmesh& submesh : data.Submeshes)
		{
			AppendU32(out, submesh.IndexOffset);
			AppendU32(out, submesh.IndexCount);
			AppendI32(out, submesh.MaterialSlot);
			AppendVec3(out, submesh.Bounds.Min);
			AppendVec3(out, submesh.Bounds.Max);
		}
		for (const WModelMeshRange& range : data.Meshes)
		{
			AppendU32(out, range.FirstSubmesh);
			AppendU32(out, range.SubmeshCount);
			AppendI32(out, range.SkinIndex);
		}
		for (const WModelNode& node : data.Nodes)
		{
			AppendI32(out, node.Parent);
			AppendI32(out, node.MeshIndex);
			AppendVec3(out, node.Translation);
			AppendF32(out, node.Rotation.x);
			AppendF32(out, node.Rotation.y);
			AppendF32(out, node.Rotation.z);
			AppendF32(out, node.Rotation.w);
			AppendVec3(out, node.Scale);
			AppendString(out, node.Name);
		}
		for (const std::string& slot : data.MaterialSlots)
			AppendString(out, slot);

		for (const WModelSkin& skin : data.Skins)
		{
			AppendString(out, skin.Name);
			AppendU32(out, static_cast<uint32_t>(skin.JointNames.size()));
			for (const std::string& jointName : skin.JointNames)
				AppendString(out, jointName);
			for (const uint32_t jointNode : skin.JointNodes)
				AppendU32(out, jointNode);
			for (const int32_t parent : skin.JointParents)
				AppendI32(out, parent);
			for (const glm::mat4& inverseBind : skin.InverseBindMatrices)
				AppendMat4(out, inverseBind);
			for (const glm::vec3& translation : skin.BindTranslations)
				AppendVec3(out, translation);
			for (const glm::quat& rotation : skin.BindRotations)
				AppendQuat(out, rotation);
			for (const glm::vec3& scale : skin.BindScales)
				AppendVec3(out, scale);
		}

		for (const WModelAnimation& animation : data.Animations)
		{
			AppendString(out, animation.Name);
			AppendF32(out, animation.Duration);
			AppendU32(out, static_cast<uint32_t>(animation.Channels.size()));
			for (const WModelAnimationChannel& channel : animation.Channels)
			{
				AppendU32(out, channel.TargetNode);
				AppendU8(out, static_cast<uint8_t>(channel.Path));
				AppendU32(out, static_cast<uint32_t>(channel.Keys.size()));
				for (const WModelAnimationKey& key : channel.Keys)
				{
					AppendF32(out, key.Time);
					AppendVec4(out, key.Value);
				}
			}
		}

		if (!data.Vertices.empty())
		{
			const WModelSkinVertex kZeroSkinVertex {};
			for (size_t index = 0; index < data.Vertices.size(); ++index)
			{
				const auto* raw = reinterpret_cast<const uint8_t*>(&data.Vertices[index]);
				out.insert(out.end(), raw, raw + sizeof(WModelVertex));
				if (!skinnedVertices)
					continue;
				const WModelSkinVertex& skinVertex = index < data.SkinVertices.size()
					? data.SkinVertices[index] : kZeroSkinVertex;
				const auto* skinRaw = reinterpret_cast<const uint8_t*>(&skinVertex);
				out.insert(out.end(), skinRaw, skinRaw + sizeof(WModelSkinVertex));
			}
		}
		if (!data.Indices.empty())
		{
			const auto* raw = reinterpret_cast<const uint8_t*>(data.Indices.data());
			out.insert(out.end(), raw, raw + data.Indices.size() * sizeof(uint32_t));
		}

		out.insert(out.end(), kCollisionMagic, kCollisionMagic + sizeof(kCollisionMagic));
		AppendU8(out, data.Collision.CollisionType);
		AppendU32(out, data.Collision.HullCount);
		AppendF32(out, data.Collision.ConcavityThreshold);
		AppendU32(out, data.Collision.MaxVerticesPerHull);
		AppendString(out, data.Collision.DefaultCollisionProfile);
		AppendU32(out, static_cast<uint32_t>(data.Collision.ConvexHulls.size()));
		for (const ConvexHull& hull : data.Collision.ConvexHulls)
		{
			AppendVec3(out, hull.Center);
			AppendF32(out, hull.Volume);
			AppendU32(out, static_cast<uint32_t>(hull.Vertices.size()));
			for (const glm::vec3& vertex : hull.Vertices)
			{
				AppendVec3(out, vertex);
			}
			AppendU32(out, static_cast<uint32_t>(hull.Indices.size()));
			for (uint32_t index : hull.Indices)
			{
				AppendU32(out, index);
			}
		}

		const size_t vCount = data.Vertices.size();
		uint32_t extFlags = 0u;
		if (!data.Tangents.empty() && data.Tangents.size() == vCount) extFlags |= 1u;
		if (!data.TexCoords1.empty() && data.TexCoords1.size() == vCount) extFlags |= 2u;
		if (!data.Colors.empty() && data.Colors.size() == vCount) extFlags |= 4u;
		if (!data.SkinVertices1.empty() && data.SkinVertices1.size() == vCount) extFlags |= 8u;
		if (extFlags != 0u)
		{
			out.insert(out.end(), kExtVertexMagic, kExtVertexMagic + sizeof(kExtVertexMagic));
			AppendU32(out, extFlags);
			if ((extFlags & 1u) != 0u)
				for (const glm::vec4& t : data.Tangents) AppendVec4(out, t);
			if ((extFlags & 2u) != 0u)
				for (const glm::vec2& uv1 : data.TexCoords1) AppendVec2(out, uv1);
			if ((extFlags & 4u) != 0u)
				for (const glm::vec4& c : data.Colors) AppendVec4(out, c);
			if ((extFlags & 8u) != 0u)
			{
				const auto* raw = reinterpret_cast<const uint8_t*>(data.SkinVertices1.data());
				out.insert(out.end(), raw, raw + vCount * sizeof(WModelSkinVertex));
			}
		}

		uint32_t animMorphBlocks = 0u;
		for (const WModelAnimation& animation : data.Animations)
			if (!animation.MorphChannels.empty()) ++animMorphBlocks;
		if (!data.MorphTargets.empty() || animMorphBlocks > 0u)
		{
			out.insert(out.end(), kMorphMagic, kMorphMagic + sizeof(kMorphMagic));
			const uint32_t targetCount = static_cast<uint32_t>(
				std::min<size_t>(data.MorphTargets.size(), kMaxMorphTargets));
			AppendU32(out, targetCount);
			for (uint32_t t = 0; t < targetCount; ++t)
			{
				const float w = t < data.DefaultMorphWeights.size() ? data.DefaultMorphWeights[t] : 0.0f;
				AppendF32(out, w);
			}
			for (uint32_t t = 0; t < targetCount; ++t)
			{
				const WModelMorphTarget& mt = data.MorphTargets[t];
				AppendString(out, mt.Name);
				uint32_t mask = 0u;
				if (mt.PositionDeltas.size() == vCount && vCount > 0u) mask |= 1u;
				if (mt.NormalDeltas.size() == vCount && vCount > 0u) mask |= 2u;
				if (mt.TangentDeltas.size() == vCount && vCount > 0u) mask |= 4u;
				AppendU32(out, mask);
				if ((mask & 1u) != 0u)
					for (const glm::vec3& d : mt.PositionDeltas) AppendVec3(out, d);
				if ((mask & 2u) != 0u)
					for (const glm::vec3& d : mt.NormalDeltas) AppendVec3(out, d);
				if ((mask & 4u) != 0u)
					for (const glm::vec3& d : mt.TangentDeltas) AppendVec3(out, d);
			}
			AppendU32(out, animMorphBlocks);
			for (uint32_t a = 0; a < static_cast<uint32_t>(data.Animations.size()); ++a)
			{
				const auto& mcs = data.Animations[a].MorphChannels;
				if (mcs.empty()) continue;
				AppendU32(out, a);
				AppendU32(out, static_cast<uint32_t>(mcs.size()));
				for (const WModelMorphAnimationChannel& ch : mcs)
				{
					const uint32_t keyCount = static_cast<uint32_t>(ch.Times.size());
					AppendU32(out, ch.TargetNode);
					AppendU32(out, ch.TargetCount);
					AppendU32(out, keyCount);
					for (float tm : ch.Times) AppendF32(out, tm);
					const size_t expectedWeights = static_cast<size_t>(keyCount) * ch.TargetCount;
					for (size_t wi = 0; wi < expectedWeights; ++wi)
						AppendF32(out, wi < ch.Weights.size() ? ch.Weights[wi] : 0.0f);
				}
			}
		}

		return out;
	}

	std::vector<glm::vec4> ComputeTangentsFromArrays(
		const WModelVertex* vertices, size_t vertexCount,
		const uint32_t* indices, size_t indexCount)
	{
		std::vector<glm::vec4> tangents(vertexCount, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
		if (!vertices || vertexCount == 0u)
			return tangents;

		std::vector<glm::vec3> tan1(vertexCount, glm::vec3(0.0f));
		std::vector<glm::vec3> tan2(vertexCount, glm::vec3(0.0f));

		if (indices && indexCount >= 3u)
		{
			for (size_t i = 0; i + 2u < indexCount; i += 3u)
			{
				const uint32_t i0 = indices[i];
				const uint32_t i1 = indices[i + 1u];
				const uint32_t i2 = indices[i + 2u];
				if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
					continue;
				const glm::vec3& p0 = vertices[i0].Position;
				const glm::vec3& p1 = vertices[i1].Position;
				const glm::vec3& p2 = vertices[i2].Position;
				const glm::vec2& uv0 = vertices[i0].TexCoord;
				const glm::vec2& uv1 = vertices[i1].TexCoord;
				const glm::vec2& uv2 = vertices[i2].TexCoord;

				const glm::vec3 e1 = p1 - p0;
				const glm::vec3 e2 = p2 - p0;
				const float du1 = uv1.x - uv0.x;
				const float dv1 = uv1.y - uv0.y;
				const float du2 = uv2.x - uv0.x;
				const float dv2 = uv2.y - uv0.y;

				const float det = du1 * dv2 - du2 * dv1;
				if (std::fabs(det) <= 1e-12f)
					continue;
				const float invDet = 1.0f / det;
				const glm::vec3 sdir = (e1 * dv2 - e2 * dv1) * invDet;
				const glm::vec3 tdir = (e2 * du1 - e1 * du2) * invDet;

				const float areaWeight = glm::length(glm::cross(e1, e2));
				const float w = (std::isfinite(areaWeight) && areaWeight > 1e-12f) ? areaWeight : 1.0f;
				tan1[i0] += sdir * w; tan1[i1] += sdir * w; tan1[i2] += sdir * w;
				tan2[i0] += tdir * w; tan2[i1] += tdir * w; tan2[i2] += tdir * w;
			}
		}

		for (size_t v = 0; v < vertexCount; ++v)
		{
			glm::vec3 n = vertices[v].Normal;
			const float nLen = glm::length(n);
			n = (std::isfinite(nLen) && nLen > 1e-6f) ? (n / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);

			glm::vec3 t = tan1[v];
			t = t - n * glm::dot(n, t);
			const float tLen = glm::length(t);
			if (std::isfinite(tLen) && tLen > 1e-6f)
			{
				t /= tLen;
				const float handedness = (glm::dot(glm::cross(n, t), tan2[v]) < 0.0f) ? -1.0f : 1.0f;
				tangents[v] = glm::vec4(t, handedness);
			}
			else
			{
				const glm::vec3 axis = std::fabs(n.y) < 0.999f
					? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
				const glm::vec3 fallbackT = glm::normalize(glm::cross(axis, n));
				tangents[v] = glm::vec4(fallbackT, 1.0f);
			}
		}
		return tangents;
	}

	void ComputeTangents(WModelData& model)
	{
		model.Tangents = ComputeTangentsFromArrays(
			model.Vertices.data(), model.Vertices.size(),
			model.Indices.data(), model.Indices.size());
	}

	bool Parse(const uint8_t* bytes, size_t size, WModelData& out, std::string* error)
	{
		std::string localError;
		if (ParseImpl(bytes, size, out, localError, true))
		{
			if (error) error->clear();
			return true;
		}
		if (error) *error = localError;
		return false;
	}

	bool ParseMetadata(const uint8_t* bytes, size_t size, WModelData& out, std::string* error)
	{
		std::string localError;
		if (ParseImpl(bytes, size, out, localError, false))
		{
			if (error) error->clear();
			return true;
		}
		if (error) *error = localError;
		return false;
	}

	bool ParseMetaOnly(const uint8_t* bytes, size_t size, WModelData::MetaData& out, std::string* error)
	{
		std::string localError;
		if (ParseMetaImpl(bytes, size, out, localError))
		{
			if (error) error->clear();
			return true;
		}
		if (error) *error = localError;
		return false;
	}

	bool WriteFile(const std::string& path, const WModelData& data, std::string* error)
	{
		if (path.empty())
		{
			if (error) *error = "path is empty";
			return false;
		}
		if (!data.Meta.Valid)
		{
			if (error)
				*error = "refusing to write .wmodel v6 without a valid meta block "
					"(importer must set sourceFingerprint/importerVersion/settingsHash)";
			return false;
		}
		if (GetVertexStride(data.VertexLayoutId) == 0u)
		{
			if (error)
				*error = "refusing to write .wmodel v6: unsupported vertex layout id "
					+ std::to_string(data.VertexLayoutId);
			return false;
		}
		if (data.VertexLayoutId == kVertexLayoutSkinned && data.SkinVertices.size() != data.Vertices.size())
		{
			if (error)
				*error = "refusing to write .wmodel v6: vertex layout "
					+ std::to_string(kVertexLayoutSkinned) + " needs one joints/weights record per vertex (vertices = "
					+ std::to_string(data.Vertices.size()) + ", skin records = "
					+ std::to_string(data.SkinVertices.size()) + ")";
			return false;
		}
		if (data.VertexLayoutId == kVertexLayoutStandard && !data.SkinVertices.empty())
		{
			if (error)
				*error = "refusing to write .wmodel v6: vertex layout " + std::to_string(kVertexLayoutStandard)
					+ " does not carry joints/weights (skin records = "
					+ std::to_string(data.SkinVertices.size()) + ")";
			return false;
		}
		for (size_t index = 0; index < data.Skins.size(); ++index)
		{
			const WModelSkin& skin = data.Skins[index];
			const size_t jointCount = skin.JointNames.size();
			if (skin.JointNodes.size() != jointCount || skin.JointParents.size() != jointCount
				|| skin.InverseBindMatrices.size() != jointCount
				|| skin.BindTranslations.size() != jointCount || skin.BindRotations.size() != jointCount
				|| skin.BindScales.size() != jointCount)
			{
				if (error)
					*error = "refusing to write .wmodel v6: skin " + std::to_string(index)
						+ " joint arrays have different lengths (jointCount = " + std::to_string(jointCount)
						+ ", JointNodes = " + std::to_string(skin.JointNodes.size()) + ")";
				return false;
			}
		}
		for (size_t index = 0; index < data.Meshes.size(); ++index)
		{
			const int64_t skinIndex = data.Meshes[index].SkinIndex;
			if (skinIndex < -1 || skinIndex >= static_cast<int64_t>(data.Skins.size()))
			{
				if (error)
					*error = "refusing to write .wmodel v6: mesh " + std::to_string(index)
						+ " references unknown skin " + std::to_string(skinIndex)
						+ " (Skins[] length = " + std::to_string(data.Skins.size()) + ")";
				return false;
			}
		}
		const std::vector<uint8_t> bytes = Serialize(data);
		if (error) error->clear();
		WModelData verified;
		std::string parseError;
		if (!Parse(bytes.data(), bytes.size(), verified, &parseError))
		{
			if (error) *error = "refusing to write invalid .wmodel: " + parseError;
			return false;
		}

		std::error_code ec;
		const std::filesystem::path target(path);
		if (!target.parent_path().empty())
			std::filesystem::create_directories(target.parent_path(), ec);
		const std::filesystem::path temporary = target.string() + ".tmp";
		{
			std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
			if (!file)
			{
				if (error) *error = "cannot write " + temporary.string();
				return false;
			}
			file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			if (!file)
			{
				if (error) *error = "write failed: " + temporary.string();
				return false;
			}
		}
		std::filesystem::rename(temporary, target, ec);
		if (ec)
		{
			std::filesystem::remove(target, ec);
			ec.clear();
			std::filesystem::rename(temporary, target, ec);
		}
		if (ec)
		{
			if (error) *error = "cannot replace " + target.string() + ": " + ec.message();
			return false;
		}
		return true;
	}

	bool Exists(const std::string& path)
	{
		if (path.empty())
			return false;
		if (Application::HasInstance() && Application::Get().GetContext().Vfs().Exists(path))
			return true;
		std::string norm = path;
		for (char& ch : norm)
			if (ch == '\\') ch = '/';
		std::string engineSubpath;
		if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
			engineSubpath = norm.substr(15);
		else if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
			engineSubpath = norm.substr(7);
		std::error_code ec;
		if (std::filesystem::is_regular_file(path, ec))
			return true;
		const std::filesystem::path candidate = engineSubpath.empty()
			? (World::Paths::AssetRoot() / path)
			: (World::Paths::EngineContentRoot() / engineSubpath);
		return std::filesystem::is_regular_file(candidate, ec);
	}

	bool ReadCounts(const std::string& path, uint32_t& outVertexCount, uint32_t& outIndexCount, std::string* error)
	{
		outVertexCount = 0;
		outIndexCount = 0;
		std::vector<uint8_t> bytes;
		if (!ReadBytesLimit(path, bytes, 64, error))
			return false;
		if (bytes.size() < 32)
		{
			if (error) *error = "truncated .wmodel header";
			return false;
		}
		Reader reader { bytes.data(), static_cast<uint64_t>(bytes.size()), 0, {} };
		char magic[4] = {};
		reader.ReadRaw(magic, sizeof(magic), "magic");
		if (std::memcmp(magic, kMagic, sizeof(kMagic)) != 0)
		{
			if (error) *error = "bad magic";
			return false;
		}
		uint32_t version = 0, flags = 0, layout = 0, reserved = 0;
		reader.ReadU32(version, "version");
		reader.ReadU32(flags, "flags");
		reader.ReadU32(layout, "layout");
		reader.ReadU32(reserved, "reserved");
		reader.ReadU32(outVertexCount, "vertexCount");
		reader.ReadU32(outIndexCount, "indexCount");
		if (reader.Failed() || version < kMinSupportedVersion || version > kFormatVersion)
		{
			if (error) *error = reader.Error.empty() ? "unsupported .wmodel version" : reader.Error;
			return false;
		}
		if (error) error->clear();
		return true;
	}

	bool ReadRawBytes(const std::string& path, std::vector<uint8_t>& out, std::string* error)
	{
		return ReadBytes(path, out, error);
	}

	bool ReadFile(const std::string& path, WModelData& out, std::string* error)
	{
		std::vector<uint8_t> bytes;
		if (!ReadBytes(path, bytes, error))
			return false;
		return Parse(bytes.data(), bytes.size(), out, error);
	}

	bool ReadMetadata(const std::string& path, WModelData& out, std::string* error)
	{
		std::vector<uint8_t> bytes;
		if (!ReadBytes(path, bytes, error))
			return false;
		return ParseMetadata(bytes.data(), bytes.size(), out, error);
	}

	bool ParseHeaderAndBoundsImpl(const uint8_t* bytes, size_t size, WModelBounds& outBounds,
		WModelData::MetaData* outMeta, std::string& error)
	{
		WModelData::MetaData meta{};
		if (bytes == nullptr || size < kHeaderSize)
		{
			error = "truncated: file is smaller than the .wmodel header";
			return false;
		}
		Reader reader { bytes, static_cast<uint64_t>(size), 0, {} };
		char magic[4] = { 0, 0, 0, 0 };
		reader.ReadRaw(magic, sizeof(magic), "magic");
		if (std::memcmp(magic, kMagic, sizeof(kMagic)) != 0)
		{
			error = "bad magic: expected 'WMDL'";
			return false;
		}
		uint32_t version = 0;
		reader.ReadU32(version, "version");
		if (version < kMinSupportedVersion || version > kFormatVersion)
		{
			error = "unsupported .wmodel version " + std::to_string(version);
			return false;
		}
		for (int index = 0; index < 3 + 8; ++index)
		{
			uint32_t skipped = 0;
			reader.ReadU32(skipped, "header");
		}
		if (reader.Failed())
		{
			error = reader.Error;
			return false;
		}
		if (!ReadMetaBlock(reader, meta, error))
			return false;
		if (outMeta)
			*outMeta = meta;
		if (!reader.ReadVec3(outBounds.Min, "bounds.min") || !reader.ReadVec3(outBounds.Max, "bounds.max"))
		{
			error = reader.Error;
			return false;
		}
		return true;
	}

	bool ReadMeta(const std::string& path, WModelData::MetaData& out, std::string* error)
	{
		std::vector<uint8_t> bytes;
		std::string localError;
		if (ReadBytesLimit(path, bytes, 4096, &localError))
		{
			if (ParseMetaImpl(bytes.data(), bytes.size(), out, localError))
			{
				if (error) error->clear();
				return true;
			}
		}
		bytes.clear();
		if (!ReadBytes(path, bytes, error))
			return false;
		return ParseMetaOnly(bytes.data(), bytes.size(), out, error);
	}

	bool ParseHeaderAndBounds(const uint8_t* bytes, size_t size, WModelBounds& outBounds,
		WModelData::MetaData* outMeta, std::string* error)
	{
		std::string localError;
		if (ParseHeaderAndBoundsImpl(bytes, size, outBounds, outMeta, localError))
		{
			if (error) error->clear();
			return true;
		}
		if (error) *error = localError;
		return false;
	}

	bool ReadHeaderAndBounds(const std::string& path, WModelBounds& outBounds,
		WModelData::MetaData* outMeta, std::string* error)
	{
		std::vector<uint8_t> bytes;
		std::string localError;
		if (ReadBytesLimit(path, bytes, 4096, &localError))
		{
			if (ParseHeaderAndBoundsImpl(bytes.data(), bytes.size(), outBounds, outMeta, localError))
			{
				if (error) error->clear();
				return true;
			}
		}
		bytes.clear();
		if (!ReadBytes(path, bytes, error))
			return false;
		if (ParseHeaderAndBoundsImpl(bytes.data(), bytes.size(), outBounds, outMeta, localError))
		{
			if (error) error->clear();
			return true;
		}
		if (error) *error = localError;
		return false;
	}
}

