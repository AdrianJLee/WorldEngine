#define GLM_ENABLE_EXPERIMENTAL

#include "wldpch.h"
#include "World/Asset/FbxImporter.h"

#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/AssetId.h"
#include "World/Core/StringPool.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <stb_image.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace World::Asset
{
	namespace
	{
		constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
		constexpr uint64_t kFnvPrime = 1099511628211ULL;
		constexpr double kFbxTimePerSecond = 46186158000.0;
		constexpr size_t kMaxFbxArrayBytes = 512ULL * 1024ULL * 1024ULL;
		constexpr int kMaxNodeDepth = 256;

		uint64_t Fnv1a64Bytes(const void* data, size_t size)
		{
			uint64_t hash = kFnvOffset;
			const auto* bytes = static_cast<const uint8_t*>(data);
			for (size_t idx = 0; idx < size; ++idx)
			{
				hash ^= static_cast<uint64_t>(bytes[idx]);
				hash *= kFnvPrime;
			}
			return hash;
		}

		uint64_t Fnv1a64AssetIdentity(const std::string& logicalPath)
		{
			const std::string seed = "asset:" + logicalPath;
			const uint64_t hash = Fnv1a64Bytes(seed.data(), seed.size());
			return hash == 0ULL ? 1ULL : hash;
		}

		void Warn(std::vector<std::string>* outWarnings, const std::string& message)
		{
			if (outWarnings)
				outWarnings->push_back(message);
		}

		std::string ToLowerAscii(std::string text)
		{
			for (char& ch : text)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return text;
		}

		std::string SanitizeFileName(const std::string& raw, const std::string& fallback)
		{
			std::string out;
			out.reserve(raw.size());
			for (char ch : raw)
			{
				const unsigned char uc = static_cast<unsigned char>(ch);
				if (std::isalnum(uc) || ch == '_' || ch == '-')
					out.push_back(ch);
				else if (ch == ' ' || ch == '.' || ch == ':' || ch == '/' || ch == '\\')
					out.push_back('_');
			}
			while (!out.empty() && out.front() == '_')
				out.erase(out.begin());
			while (!out.empty() && out.back() == '_')
				out.pop_back();
			return out.empty() ? fallback : out;
		}

		std::string CleanFbxName(const std::string& raw)
		{
			std::string trimmed = raw;
			const size_t nulPos = trimmed.find('\0');
			if (nulPos != std::string::npos)
				trimmed.resize(nulPos);
			const size_t sepPos = trimmed.rfind("::");
			if (sepPos != std::string::npos)
				trimmed = trimmed.substr(sepPos + 2u);
			return trimmed;
		}

		bool IsFiniteVec3(const glm::vec3& vec)
		{
			return std::isfinite(vec.x) && std::isfinite(vec.y) && std::isfinite(vec.z);
		}

		bool IsFiniteQuat(const glm::quat& quat)
		{
			return std::isfinite(quat.x) && std::isfinite(quat.y)
				&& std::isfinite(quat.z) && std::isfinite(quat.w);
		}

		bool IsFiniteMat4(const glm::mat4& mat)
		{
			for (int col = 0; col < 4; ++col)
				for (int row = 0; row < 4; ++row)
					if (!std::isfinite(mat[col][row]))
						return false;
			return true;
		}

		glm::quat SafeNormalizeQuat(const glm::quat& quat)
		{
			if (!IsFiniteQuat(quat))
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			const float len = glm::length(quat);
			if (len <= 1e-6f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return quat / len;
		}

		inline glm::vec3 TransformAbsAxisScale(const glm::mat3& matrix, const glm::vec3& scale)
		{
			const glm::mat3 absMatrix(glm::abs(matrix[0]), glm::abs(matrix[1]), glm::abs(matrix[2]));
			return absMatrix * scale;
		}

		struct FbxProperty
		{
			enum class Kind : uint8_t
			{
				Bool = 0,
				Int64,
				Double,
				String,
				Raw,
				BoolArray,
				Int64Array,
				DoubleArray,
			};

			Kind Type = Kind::Double;
			bool BoolVal = false;
			int64_t IntVal = 0;
			double DoubleVal = 0.0;
			std::string StrVal;
			std::vector<uint8_t> RawVal;
			std::vector<uint8_t> BoolArr;
			std::vector<int64_t> IntArr;
			std::vector<double> DoubleArr;

			bool IsNumeric() const
			{
				return Type == Kind::Bool || Type == Kind::Int64 || Type == Kind::Double;
			}

			bool AsBool(bool fallback = false) const
			{
				switch (Type)
				{
				case Kind::Bool: return BoolVal;
				case Kind::Int64: return IntVal != 0;
				case Kind::Double: return DoubleVal != 0.0;
				case Kind::String:
					if (StrVal == "T" || StrVal == "t" || StrVal == "Y" || StrVal == "y" || StrVal == "1" || StrVal == "true")
						return true;
					if (StrVal == "F" || StrVal == "f" || StrVal == "N" || StrVal == "n" || StrVal == "0" || StrVal == "false")
						return false;
					return fallback;
				default: return fallback;
				}
			}

			int64_t AsInt64(int64_t fallback = 0) const
			{
				switch (Type)
				{
				case Kind::Bool: return BoolVal ? 1 : 0;
				case Kind::Int64: return IntVal;
				case Kind::Double: return std::isfinite(DoubleVal) ? static_cast<int64_t>(DoubleVal) : fallback;
				case Kind::String:
				{
					if (StrVal.empty())
						return fallback;
					char* endPtr = nullptr;
					const long long parsed = std::strtoll(StrVal.c_str(), &endPtr, 10);
					return (endPtr != StrVal.c_str() && *endPtr == '\0') ? static_cast<int64_t>(parsed) : fallback;
				}
				default: return fallback;
				}
			}

			double AsDouble(double fallback = 0.0) const
			{
				switch (Type)
				{
				case Kind::Bool: return BoolVal ? 1.0 : 0.0;
				case Kind::Int64: return static_cast<double>(IntVal);
				case Kind::Double: return std::isfinite(DoubleVal) ? DoubleVal : fallback;
				case Kind::String:
				{
					if (StrVal.empty())
						return fallback;
					char* endPtr = nullptr;
					const double parsed = std::strtod(StrVal.c_str(), &endPtr);
					return (endPtr != StrVal.c_str() && *endPtr == '\0' && std::isfinite(parsed)) ? parsed : fallback;
				}
				default: return fallback;
				}
			}

			std::string AsString() const
			{
				if (Type == Kind::String)
					return StrVal;
				if (Type == Kind::Int64)
					return std::to_string(IntVal);
				if (Type == Kind::Double)
					return std::to_string(DoubleVal);
				if (Type == Kind::Bool)
					return BoolVal ? "1" : "0";
				return {};
			}
		};

		struct FbxNode
		{
			std::string Name;
			std::vector<FbxProperty> Properties;
			std::vector<FbxNode> Children;

			const FbxNode* FindChild(const std::string& childName) const
			{
				for (const FbxNode& child : Children)
					if (child.Name == childName)
						return &child;
				return nullptr;
			}
		};

		bool ExtractDoubleArray(const FbxNode& node, std::vector<double>& out)
		{
			out.clear();
			auto appendFromProps = [&](const std::vector<FbxProperty>& props) -> bool
			{
				for (const FbxProperty& prop : props)
				{
					if (prop.Type == FbxProperty::Kind::DoubleArray)
					{
						out.insert(out.end(), prop.DoubleArr.begin(), prop.DoubleArr.end());
					}
					else if (prop.Type == FbxProperty::Kind::Int64Array)
					{
						out.reserve(out.size() + prop.IntArr.size());
						for (int64_t item : prop.IntArr)
							out.push_back(static_cast<double>(item));
					}
					else if (prop.IsNumeric())
					{
						out.push_back(prop.AsDouble(0.0));
					}
				}
				return !out.empty();
			};

			if (const FbxNode* arrNode = node.FindChild("a"))
			{
				if (appendFromProps(arrNode->Properties))
					return true;
			}
			return appendFromProps(node.Properties);
		}

		bool ExtractInt64Array(const FbxNode& node, std::vector<int64_t>& out)
		{
			out.clear();
			auto appendFromProps = [&](const std::vector<FbxProperty>& props) -> bool
			{
				for (const FbxProperty& prop : props)
				{
					if (prop.Type == FbxProperty::Kind::Int64Array)
					{
						out.insert(out.end(), prop.IntArr.begin(), prop.IntArr.end());
					}
					else if (prop.Type == FbxProperty::Kind::DoubleArray)
					{
						out.reserve(out.size() + prop.DoubleArr.size());
						for (double item : prop.DoubleArr)
							out.push_back(static_cast<int64_t>(item));
					}
					else if (prop.Type == FbxProperty::Kind::BoolArray)
					{
						out.reserve(out.size() + prop.BoolArr.size());
						for (uint8_t item : prop.BoolArr)
							out.push_back(item ? 1 : 0);
					}
					else if (prop.IsNumeric())
					{
						out.push_back(prop.AsInt64(0));
					}
				}
				return !out.empty();
			};

			if (const FbxNode* arrNode = node.FindChild("a"))
			{
				if (appendFromProps(arrNode->Properties))
					return true;
			}
			return appendFromProps(node.Properties);
		}

		bool ExtractInt32Array(const FbxNode& node, std::vector<int32_t>& out)
		{
			std::vector<int64_t> tmp;
			if (!ExtractInt64Array(node, tmp))
				return false;
			out.resize(tmp.size());
			for (size_t idx = 0; idx < tmp.size(); ++idx)
				out[idx] = static_cast<int32_t>(tmp[idx]);
			return true;
		}

		std::string ExtractNodeStringValue(const FbxNode& node, size_t propIndex = 0)
		{
			if (propIndex < node.Properties.size())
				return node.Properties[propIndex].AsString();
			return {};
		}
		struct BinaryReader
		{
			const uint8_t* Data = nullptr;
			size_t Size = 0;
			size_t Cursor = 0;

			size_t Remaining() const { return Cursor <= Size ? (Size - Cursor) : 0u; }

			bool Ensure(size_t count) const
			{
				return count <= Remaining();
			}

			bool ReadU8(uint8_t& out)
			{
				if (!Ensure(1)) return false;
				out = Data[Cursor++];
				return true;
			}

			bool ReadI16(int16_t& out)
			{
				if (!Ensure(2)) return false;
				uint16_t raw = static_cast<uint16_t>(Data[Cursor])
					| (static_cast<uint16_t>(Data[Cursor + 1]) << 8u);
				std::memcpy(&out, &raw, sizeof(out));
				Cursor += 2;
				return true;
			}

			bool ReadU32(uint32_t& out)
			{
				if (!Ensure(4)) return false;
				out = static_cast<uint32_t>(Data[Cursor])
					| (static_cast<uint32_t>(Data[Cursor + 1]) << 8u)
					| (static_cast<uint32_t>(Data[Cursor + 2]) << 16u)
					| (static_cast<uint32_t>(Data[Cursor + 3]) << 24u);
				Cursor += 4;
				return true;
			}

			bool ReadI32(int32_t& out)
			{
				uint32_t raw = 0;
				if (!ReadU32(raw)) return false;
				std::memcpy(&out, &raw, sizeof(out));
				return true;
			}

			bool ReadU64(uint64_t& out)
			{
				if (!Ensure(8)) return false;
				uint64_t low = static_cast<uint64_t>(Data[Cursor])
					| (static_cast<uint64_t>(Data[Cursor + 1]) << 8u)
					| (static_cast<uint64_t>(Data[Cursor + 2]) << 16u)
					| (static_cast<uint64_t>(Data[Cursor + 3]) << 24u);
				uint64_t high = static_cast<uint64_t>(Data[Cursor + 4])
					| (static_cast<uint64_t>(Data[Cursor + 5]) << 8u)
					| (static_cast<uint64_t>(Data[Cursor + 6]) << 16u)
					| (static_cast<uint64_t>(Data[Cursor + 7]) << 24u);
				out = low | (high << 32u);
				Cursor += 8;
				return true;
			}

			bool ReadI64(int64_t& out)
			{
				uint64_t raw = 0;
				if (!ReadU64(raw)) return false;
				std::memcpy(&out, &raw, sizeof(out));
				return true;
			}

			bool ReadF32(float& out)
			{
				uint32_t raw = 0;
				if (!ReadU32(raw)) return false;
				std::memcpy(&out, &raw, sizeof(out));
				return true;
			}

			bool ReadF64(double& out)
			{
				uint64_t raw = 0;
				if (!ReadU64(raw)) return false;
				std::memcpy(&out, &raw, sizeof(out));
				return true;
			}
		};

		bool ReadBinaryProperty(BinaryReader& reader, size_t propEnd, FbxProperty& out, std::string& error)
		{
			if (reader.Cursor >= propEnd)
			{
				error = "FBX binary property truncated before type tag";
				return false;
			}
			uint8_t tag = 0;
			if (!reader.ReadU8(tag))
			{
				error = "FBX binary truncated reading property tag";
				return false;
			}

			switch (static_cast<char>(tag))
			{
			case 'Y':
			{
				int16_t val = 0;
				if (reader.Cursor + 2 > propEnd || !reader.ReadI16(val))
				{
					error = "FBX binary truncated reading 'Y' property";
					return false;
				}
				out.Type = FbxProperty::Kind::Int64;
				out.IntVal = static_cast<int64_t>(val);
				out.DoubleVal = static_cast<double>(val);
				return true;
			}
			case 'C':
			{
				uint8_t val = 0;
				if (reader.Cursor + 1 > propEnd || !reader.ReadU8(val))
				{
					error = "FBX binary truncated reading 'C' property";
					return false;
				}
				out.Type = FbxProperty::Kind::Bool;
				out.BoolVal = (val != 0);
				out.IntVal = out.BoolVal ? 1 : 0;
				out.DoubleVal = out.BoolVal ? 1.0 : 0.0;
				return true;
			}
			case 'I':
			{
				int32_t val = 0;
				if (reader.Cursor + 4 > propEnd || !reader.ReadI32(val))
				{
					error = "FBX binary truncated reading 'I' property";
					return false;
				}
				out.Type = FbxProperty::Kind::Int64;
				out.IntVal = static_cast<int64_t>(val);
				out.DoubleVal = static_cast<double>(val);
				return true;
			}
			case 'F':
			{
				float val = 0.0f;
				if (reader.Cursor + 4 > propEnd || !reader.ReadF32(val))
				{
					error = "FBX binary truncated reading 'F' property";
					return false;
				}
				out.Type = FbxProperty::Kind::Double;
				out.DoubleVal = static_cast<double>(val);
				return true;
			}
			case 'D':
			{
				double val = 0.0;
				if (reader.Cursor + 8 > propEnd || !reader.ReadF64(val))
				{
					error = "FBX binary truncated reading 'D' property";
					return false;
				}
				out.Type = FbxProperty::Kind::Double;
				out.DoubleVal = val;
				return true;
			}
			case 'L':
			{
				int64_t val = 0;
				if (reader.Cursor + 8 > propEnd || !reader.ReadI64(val))
				{
					error = "FBX binary truncated reading 'L' property";
					return false;
				}
				out.Type = FbxProperty::Kind::Int64;
				out.IntVal = val;
				out.DoubleVal = static_cast<double>(val);
				return true;
			}
			case 'S':
			case 'R':
			{
				uint32_t len = 0;
				if (reader.Cursor + 4 > propEnd || !reader.ReadU32(len))
				{
					error = "FBX binary truncated reading string/raw length";
					return false;
				}
				if (static_cast<size_t>(len) > propEnd - reader.Cursor || !reader.Ensure(len))
				{
					error = "FBX binary string/raw length exceeds property list";
					return false;
				}
				if (tag == 'S')
				{
					out.Type = FbxProperty::Kind::String;
					out.StrVal.assign(reinterpret_cast<const char*>(reader.Data + reader.Cursor), len);
				}
				else
				{
					out.Type = FbxProperty::Kind::Raw;
					out.RawVal.assign(reader.Data + reader.Cursor, reader.Data + reader.Cursor + len);
				}
				reader.Cursor += len;
				return true;
			}
			case 'f':
			case 'd':
			case 'l':
			case 'i':
			case 'b':
			case 'c':
			{
				uint32_t arrayLen = 0;
				uint32_t encoding = 0;
				uint32_t compressedLen = 0;
				if (reader.Cursor + 12 > propEnd
					|| !reader.ReadU32(arrayLen)
					|| !reader.ReadU32(encoding)
					|| !reader.ReadU32(compressedLen))
				{
					error = "FBX binary truncated reading array header";
					return false;
				}
				if (static_cast<size_t>(compressedLen) > propEnd - reader.Cursor || !reader.Ensure(compressedLen))
				{
					error = "FBX binary array compressed length exceeds property list";
					return false;
				}

				size_t elemSize = 1u;
				if (tag == 'f' || tag == 'i') elemSize = 4u;
				else if (tag == 'd' || tag == 'l') elemSize = 8u;

				const uint64_t uncompressedBytes64 = static_cast<uint64_t>(arrayLen) * elemSize;
				if (uncompressedBytes64 > kMaxFbxArrayBytes)
				{
					error = "FBX binary array exceeds maximum supported size";
					return false;
				}
				const size_t uncompressedBytes = static_cast<size_t>(uncompressedBytes64);

				const uint8_t* payload = reader.Data + reader.Cursor;
				char* decodedMalloc = nullptr;
				struct MallocGuard
				{
					char* Ptr = nullptr;
					~MallocGuard() { if (Ptr) std::free(Ptr); }
				} guard;

				if (encoding == 0u)
				{
					if (uncompressedBytes > compressedLen)
					{
						error = "FBX binary uncompressed array shorter than element count";
						return false;
					}
				}
				else if (encoding == 1u)
				{
					if (compressedLen > static_cast<uint32_t>(std::numeric_limits<int>::max()))
					{
						error = "FBX binary compressed array exceeds int limit";
						return false;
					}
					if (uncompressedBytes > 0u)
					{
						int decodedLen = 0;
						const size_t guessCap = std::min<size_t>(
							std::max<size_t>(uncompressedBytes, 64u),
							static_cast<size_t>(std::numeric_limits<int>::max()));
						decodedMalloc = stbi_zlib_decode_malloc_guesssize_headerflag(
							reinterpret_cast<const char*>(payload),
							static_cast<int>(compressedLen),
							static_cast<int>(guessCap),
							&decodedLen,
							1);
						guard.Ptr = decodedMalloc;
						if (!decodedMalloc || decodedLen < 0 || static_cast<size_t>(decodedLen) < uncompressedBytes)
						{
							error = "FBX binary zlib inflate failed for array property";
							return false;
						}
						payload = reinterpret_cast<const uint8_t*>(decodedMalloc);
					}
				}
				else
				{
					error = "FBX binary unsupported array encoding " + std::to_string(encoding);
					return false;
				}

				reader.Cursor += compressedLen;

				if (tag == 'f')
				{
					out.Type = FbxProperty::Kind::DoubleArray;
					out.DoubleArr.resize(arrayLen);
					for (uint32_t idx = 0; idx < arrayLen; ++idx)
					{
						float val = 0.0f;
						std::memcpy(&val, payload + static_cast<size_t>(idx) * 4u, 4u);
						out.DoubleArr[idx] = static_cast<double>(val);
					}
				}
				else if (tag == 'd')
				{
					out.Type = FbxProperty::Kind::DoubleArray;
					out.DoubleArr.resize(arrayLen);
					for (uint32_t idx = 0; idx < arrayLen; ++idx)
					{
						double val = 0.0;
						std::memcpy(&val, payload + static_cast<size_t>(idx) * 8u, 8u);
						out.DoubleArr[idx] = val;
					}
				}
				else if (tag == 'i')
				{
					out.Type = FbxProperty::Kind::Int64Array;
					out.IntArr.resize(arrayLen);
					for (uint32_t idx = 0; idx < arrayLen; ++idx)
					{
						int32_t val = 0;
						std::memcpy(&val, payload + static_cast<size_t>(idx) * 4u, 4u);
						out.IntArr[idx] = static_cast<int64_t>(val);
					}
				}
				else if (tag == 'l')
				{
					out.Type = FbxProperty::Kind::Int64Array;
					out.IntArr.resize(arrayLen);
					for (uint32_t idx = 0; idx < arrayLen; ++idx)
					{
						int64_t val = 0;
						std::memcpy(&val, payload + static_cast<size_t>(idx) * 8u, 8u);
						out.IntArr[idx] = val;
					}
				}
				else
				{
					out.Type = FbxProperty::Kind::BoolArray;
					out.BoolArr.resize(arrayLen);
					for (uint32_t idx = 0; idx < arrayLen; ++idx)
						out.BoolArr[idx] = payload[idx] != 0 ? 1u : 0u;
				}
				return true;
			}
			default:
				error = std::string("FBX binary unsupported property type tag '")
					+ static_cast<char>(tag) + "'";
				return false;
			}
		}

		bool ReadBinaryNode(BinaryReader& reader, size_t parentEnd, bool use64Bit, int depth,
			FbxNode& outNode, bool& outIsSentinel, std::string& error)
		{
			outIsSentinel = false;
			if (depth > kMaxNodeDepth)
			{
				error = "FBX binary node nesting exceeds maximum depth";
				return false;
			}

			const size_t headerFixed = use64Bit ? 25u : 13u;
			if (reader.Cursor + headerFixed > parentEnd || !reader.Ensure(headerFixed))
			{
				error = "FBX binary truncated node header";
				return false;
			}

			uint64_t endOffset = 0;
			uint64_t numProps = 0;
			uint64_t propListLen = 0;
			uint8_t nameLen = 0;

			if (use64Bit)
			{
				if (!reader.ReadU64(endOffset) || !reader.ReadU64(numProps)
					|| !reader.ReadU64(propListLen) || !reader.ReadU8(nameLen))
				{
					error = "FBX binary failed reading 64-bit node header";
					return false;
				}
			}
			else
			{
				uint32_t end32 = 0;
				uint32_t props32 = 0;
				uint32_t list32 = 0;
				if (!reader.ReadU32(end32) || !reader.ReadU32(props32)
					|| !reader.ReadU32(list32) || !reader.ReadU8(nameLen))
				{
					error = "FBX binary failed reading 32-bit node header";
					return false;
				}
				endOffset = end32;
				numProps = props32;
				propListLen = list32;
			}

			if (endOffset == 0u && numProps == 0u && propListLen == 0u && nameLen == 0u)
			{
				outIsSentinel = true;
				return true;
			}

			if (endOffset > parentEnd || endOffset < reader.Cursor + nameLen)
			{
				error = "FBX binary invalid node endOffset";
				return false;
			}
			if (!reader.Ensure(nameLen))
			{
				error = "FBX binary truncated node name";
				return false;
			}

			outNode = FbxNode{};
			outNode.Name.assign(reinterpret_cast<const char*>(reader.Data + reader.Cursor), nameLen);
			reader.Cursor += nameLen;

			if (propListLen > endOffset - reader.Cursor)
			{
				error = "FBX binary property list exceeds node bounds";
				return false;
			}
			const size_t propEnd = reader.Cursor + static_cast<size_t>(propListLen);

			if (numProps > static_cast<uint64_t>(propEnd - reader.Cursor))
			{
				error = "FBX binary property count exceeds property list length";
				return false;
			}

			outNode.Properties.resize(static_cast<size_t>(numProps));
			for (uint64_t propIdx = 0; propIdx < numProps; ++propIdx)
			{
				if (!ReadBinaryProperty(reader, propEnd, outNode.Properties[static_cast<size_t>(propIdx)], error))
					return false;
			}
			reader.Cursor = propEnd;

			const size_t sentinelSize = use64Bit ? 25u : 13u;
			if (reader.Cursor < static_cast<size_t>(endOffset))
			{
				while (reader.Cursor + sentinelSize <= static_cast<size_t>(endOffset))
				{
					FbxNode child;
					bool childSentinel = false;
					if (!ReadBinaryNode(reader, static_cast<size_t>(endOffset), use64Bit, depth + 1,
							child, childSentinel, error))
						return false;
					if (childSentinel)
						break;
					outNode.Children.push_back(std::move(child));
				}
				reader.Cursor = static_cast<size_t>(endOffset);
			}
			return true;
		}

		bool IsBinaryFbx(const uint8_t* bytes, size_t size)
		{
			static constexpr uint8_t kMagic[23] = {
				'K','a','y','d','a','r','a',' ','F','B','X',' ','B','i','n','a','r','y',' ',' ',
				0x00, 0x1A, 0x00
			};
			return bytes != nullptr && size >= 27u && std::memcmp(bytes, kMagic, sizeof(kMagic)) == 0;
		}

		bool ParseBinaryFbx(const uint8_t* bytes, size_t size, FbxNode& outRoot, std::string& error)
		{
			if (!IsBinaryFbx(bytes, size))
			{
				error = "FBX binary invalid magic header";
				return false;
			}

			BinaryReader probe { bytes, size, 23u };
			uint32_t ver23 = 0;
			if (!probe.ReadU32(ver23))
			{
				error = "FBX binary truncated version header";
				return false;
			}

			uint32_t version = ver23;
			size_t rootStart = 27u;
			if ((ver23 < 5000u || ver23 > 12000u) && size >= 29u && bytes[23] == 0u && bytes[24] == 0u)
			{
				BinaryReader probe25 { bytes, size, 25u };
				uint32_t ver25 = 0;
				if (probe25.ReadU32(ver25) && ver25 >= 5000u && ver25 <= 12000u)
				{
					version = ver25;
					rootStart = 29u;
				}
			}

			const bool use64Bit = (version >= 7500u);
			const size_t sentinelSize = use64Bit ? 25u : 13u;
			BinaryReader reader { bytes, size, rootStart };
			outRoot = FbxNode{};
			outRoot.Name = "__Root__";

			while (reader.Cursor + sentinelSize <= size)
			{
				FbxNode topChild;
				bool isSentinel = false;
				if (!ReadBinaryNode(reader, size, use64Bit, 0, topChild, isSentinel, error))
					return false;
				if (isSentinel)
					break;
				outRoot.Children.push_back(std::move(topChild));
			}

			if (outRoot.Children.empty())
			{
				error = "FBX binary contains no top-level nodes";
				return false;
			}
			return true;
		}
		struct AsciiToken
		{
			enum class Kind : uint8_t
			{
				Eof = 0,
				Ident,
				String,
				Number,
				Colon,
				Comma,
				LBrace,
				RBrace,
				Star,
			};

			Kind Type = Kind::Eof;
			std::string Text;
			bool IsInt = false;
			int64_t IntVal = 0;
			double DoubleVal = 0.0;
		};

		class AsciiLexer
		{
		public:
			AsciiLexer(const char* data, size_t size)
				: m_Data(data), m_Size(size)
			{
			}

			const AsciiToken& Peek(size_t ahead = 0)
			{
				while (m_Lookahead.size() <= ahead)
					m_Lookahead.push_back(ReadNextToken());
				return m_Lookahead[ahead];
			}

			AsciiToken Consume()
			{
				if (m_Lookahead.empty())
					return ReadNextToken();
				AsciiToken tok = std::move(m_Lookahead.front());
				m_Lookahead.erase(m_Lookahead.begin());
				return tok;
			}

			size_t CurrentLine() const { return m_Line; }

		private:
			void SkipWhitespaceAndComments()
			{
				while (m_Cursor < m_Size)
				{
					const char ch = m_Data[m_Cursor];
					if (ch == '\n')
					{
						++m_Line;
						++m_Cursor;
					}
					else if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\v' || ch == '\f')
					{
						++m_Cursor;
					}
					else if (ch == ';')
					{
						while (m_Cursor < m_Size && m_Data[m_Cursor] != '\n')
							++m_Cursor;
					}
					else
					{
						break;
					}
				}
			}

			AsciiToken ReadNextToken()
			{
				SkipWhitespaceAndComments();
				if (m_Cursor >= m_Size)
					return AsciiToken{ AsciiToken::Kind::Eof, {}, false, 0, 0.0 };

				const char ch = m_Data[m_Cursor];
				if (ch == ':') { ++m_Cursor; return AsciiToken{ AsciiToken::Kind::Colon, ":", false, 0, 0.0 }; }
				if (ch == ',') { ++m_Cursor; return AsciiToken{ AsciiToken::Kind::Comma, ",", false, 0, 0.0 }; }
				if (ch == '{') { ++m_Cursor; return AsciiToken{ AsciiToken::Kind::LBrace, "{", false, 0, 0.0 }; }
				if (ch == '}') { ++m_Cursor; return AsciiToken{ AsciiToken::Kind::RBrace, "}", false, 0, 0.0 }; }
				if (ch == '*') { ++m_Cursor; return AsciiToken{ AsciiToken::Kind::Star, "*", false, 0, 0.0 }; }

				if (ch == '"')
				{
					++m_Cursor;
					std::string str;
					while (m_Cursor < m_Size)
					{
						const char cur = m_Data[m_Cursor++];
						if (cur == '"')
							break;
						if (cur == '\\' && m_Cursor < m_Size)
						{
							const char esc = m_Data[m_Cursor++];
							if (esc == 'n') str.push_back('\n');
							else if (esc == 'r') str.push_back('\r');
							else if (esc == 't') str.push_back('\t');
							else str.push_back(esc);
							continue;
						}
						if (cur == '\n')
							++m_Line;
						str.push_back(cur);
					}
					AsciiToken tok;
					tok.Type = AsciiToken::Kind::String;
					tok.Text = std::move(str);
					return tok;
				}

				const bool startsNumber = std::isdigit(static_cast<unsigned char>(ch))
					|| ((ch == '-' || ch == '+') && m_Cursor + 1u < m_Size
						&& (std::isdigit(static_cast<unsigned char>(m_Data[m_Cursor + 1u]))
							|| m_Data[m_Cursor + 1u] == '.'))
					|| (ch == '.' && m_Cursor + 1u < m_Size
						&& std::isdigit(static_cast<unsigned char>(m_Data[m_Cursor + 1u])));

				if (startsNumber)
				{
					const size_t start = m_Cursor;
					if (m_Data[m_Cursor] == '-' || m_Data[m_Cursor] == '+')
						++m_Cursor;
					bool hasDecimalOrExp = false;
					while (m_Cursor < m_Size)
					{
						const char cur = m_Data[m_Cursor];
						if (std::isdigit(static_cast<unsigned char>(cur)))
						{
							++m_Cursor;
						}
						else if (cur == '.')
						{
							hasDecimalOrExp = true;
							++m_Cursor;
						}
						else if (cur == 'e' || cur == 'E')
						{
							hasDecimalOrExp = true;
							++m_Cursor;
							if (m_Cursor < m_Size && (m_Data[m_Cursor] == '+' || m_Data[m_Cursor] == '-'))
								++m_Cursor;
						}
						else
						{
							break;
						}
					}

					std::string numText(m_Data + start, m_Cursor - start);
					AsciiToken tok;
					tok.Type = AsciiToken::Kind::Number;
					tok.Text = numText;
					if (!hasDecimalOrExp)
					{
						char* intEnd = nullptr;
						const long long parsedInt = std::strtoll(numText.c_str(), &intEnd, 10);
						if (intEnd != numText.c_str() && *intEnd == '\0')
						{
							tok.IsInt = true;
							tok.IntVal = static_cast<int64_t>(parsedInt);
							tok.DoubleVal = static_cast<double>(parsedInt);
							return tok;
						}
					}
					char* dblEnd = nullptr;
					const double parsedDbl = std::strtod(numText.c_str(), &dblEnd);
					tok.IsInt = false;
					tok.DoubleVal = (dblEnd != numText.c_str() && std::isfinite(parsedDbl)) ? parsedDbl : 0.0;
					tok.IntVal = static_cast<int64_t>(tok.DoubleVal);
					return tok;
				}

				if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_')
				{
					const size_t start = m_Cursor;
					while (m_Cursor < m_Size)
					{
						const char cur = m_Data[m_Cursor];
						if (std::isalnum(static_cast<unsigned char>(cur)) || cur == '_' || cur == '-')
							++m_Cursor;
						else
							break;
					}
					AsciiToken tok;
					tok.Type = AsciiToken::Kind::Ident;
					tok.Text.assign(m_Data + start, m_Cursor - start);
					return tok;
				}

				++m_Cursor;
				return AsciiToken{ AsciiToken::Kind::String, std::string(1u, ch), false, 0, 0.0 };
			}

			const char* m_Data = nullptr;
			size_t m_Size = 0;
			size_t m_Cursor = 0;
			size_t m_Line = 1;
			std::vector<AsciiToken> m_Lookahead;
		};

		bool ParseAsciiNode(AsciiLexer& lexer, int depth, FbxNode& outNode, std::string& error)
		{
			if (depth > kMaxNodeDepth)
			{
				error = "FBX ASCII node nesting exceeds maximum depth";
				return false;
			}

			const AsciiToken nameTok = lexer.Consume();
			if (nameTok.Type != AsciiToken::Kind::Ident)
			{
				error = "FBX ASCII expected node name near line " + std::to_string(lexer.CurrentLine());
				return false;
			}
			const AsciiToken colonTok = lexer.Consume();
			if (colonTok.Type != AsciiToken::Kind::Colon)
			{
				error = "FBX ASCII expected ':' after node '" + nameTok.Text + "' near line "
					+ std::to_string(lexer.CurrentLine());
				return false;
			}

			outNode = FbxNode{};
			outNode.Name = nameTok.Text;

			if (outNode.Name == "a")
			{
				bool allInts = true;
				std::vector<int64_t> ints;
				std::vector<double> doubles;

				while (true)
				{
					const AsciiToken& next = lexer.Peek(0);
					if (next.Type == AsciiToken::Kind::Eof
						|| next.Type == AsciiToken::Kind::RBrace
						|| next.Type == AsciiToken::Kind::LBrace)
					{
						break;
					}
					if (next.Type == AsciiToken::Kind::Ident && lexer.Peek(1).Type == AsciiToken::Kind::Colon)
						break;

					AsciiToken valTok = lexer.Consume();
					if (valTok.Type == AsciiToken::Kind::Number)
					{
						if (allInts && valTok.IsInt)
						{
							ints.push_back(valTok.IntVal);
						}
						else
						{
							if (allInts)
							{
								allInts = false;
								doubles.reserve(ints.size() + 16u);
								for (int64_t intItem : ints)
									doubles.push_back(static_cast<double>(intItem));
								ints.clear();
							}
							doubles.push_back(valTok.DoubleVal);
						}
					}
					else if (valTok.Type == AsciiToken::Kind::Ident)
					{
						if (allInts)
						{
							allInts = false;
							doubles.reserve(ints.size() + 16u);
							for (int64_t intItem : ints)
								doubles.push_back(static_cast<double>(intItem));
							ints.clear();
						}
						const double boolNum = (valTok.Text == "T" || valTok.Text == "Y" || valTok.Text == "true") ? 1.0 : 0.0;
						doubles.push_back(boolNum);
					}
					else if (valTok.Type == AsciiToken::Kind::Comma)
					{
						continue;
					}
					else
					{
						break;
					}

					if (lexer.Peek(0).Type == AsciiToken::Kind::Comma)
						lexer.Consume();
					else if (lexer.Peek(0).Type != AsciiToken::Kind::Number)
						break;
				}

				FbxProperty arrProp;
				if (allInts)
				{
					arrProp.Type = FbxProperty::Kind::Int64Array;
					arrProp.IntArr = std::move(ints);
				}
				else
				{
					arrProp.Type = FbxProperty::Kind::DoubleArray;
					arrProp.DoubleArr = std::move(doubles);
				}
				outNode.Properties.push_back(std::move(arrProp));
			}
			else
			{
				while (true)
				{
					const AsciiToken& next = lexer.Peek(0);
					if (next.Type == AsciiToken::Kind::Eof
						|| next.Type == AsciiToken::Kind::RBrace
						|| next.Type == AsciiToken::Kind::LBrace)
					{
						break;
					}
					if (next.Type == AsciiToken::Kind::Ident && lexer.Peek(1).Type == AsciiToken::Kind::Colon)
						break;

					if (next.Type == AsciiToken::Kind::Star)
					{
						lexer.Consume();
						if (lexer.Peek(0).Type == AsciiToken::Kind::Number)
						{
							const AsciiToken lenTok = lexer.Consume();
							FbxProperty prop;
							prop.Type = FbxProperty::Kind::Int64;
							prop.IntVal = lenTok.IntVal;
							prop.DoubleVal = lenTok.DoubleVal;
							outNode.Properties.push_back(std::move(prop));
						}
					}
					else
					{
						const AsciiToken valTok = lexer.Consume();
						FbxProperty prop;
						if (valTok.Type == AsciiToken::Kind::String)
						{
							prop.Type = FbxProperty::Kind::String;
							prop.StrVal = valTok.Text;
						}
						else if (valTok.Type == AsciiToken::Kind::Number)
						{
							if (valTok.IsInt)
							{
								prop.Type = FbxProperty::Kind::Int64;
								prop.IntVal = valTok.IntVal;
								prop.DoubleVal = valTok.DoubleVal;
							}
							else
							{
								prop.Type = FbxProperty::Kind::Double;
								prop.DoubleVal = valTok.DoubleVal;
							}
						}
						else if (valTok.Type == AsciiToken::Kind::Ident)
						{
							prop.Type = FbxProperty::Kind::String;
							prop.StrVal = valTok.Text;
						}
						else
						{
							break;
						}
						outNode.Properties.push_back(std::move(prop));
					}

					if (lexer.Peek(0).Type == AsciiToken::Kind::Comma)
						lexer.Consume();
					else
						break;
				}
			}

			if (lexer.Peek(0).Type == AsciiToken::Kind::LBrace)
			{
				lexer.Consume();
				while (lexer.Peek(0).Type != AsciiToken::Kind::RBrace && lexer.Peek(0).Type != AsciiToken::Kind::Eof)
				{
					FbxNode child;
					if (!ParseAsciiNode(lexer, depth + 1, child, error))
						return false;
					outNode.Children.push_back(std::move(child));
				}
				if (lexer.Peek(0).Type != AsciiToken::Kind::RBrace)
				{
					error = "FBX ASCII missing closing '}' for node '" + outNode.Name + "'";
					return false;
				}
				lexer.Consume();
			}
			return true;
		}

		bool ParseAsciiFbx(const uint8_t* bytes, size_t size, FbxNode& outRoot, std::string& error)
		{
			if (!bytes || size == 0u)
			{
				error = "FBX ASCII input is empty";
				return false;
			}
			size_t offset = 0u;
			if (size >= 3u && bytes[0] == 0xEFu && bytes[1] == 0xBBu && bytes[2] == 0xBFu)
				offset = 3u;

			AsciiLexer lexer(reinterpret_cast<const char*>(bytes + offset), size - offset);
			outRoot = FbxNode{};
			outRoot.Name = "__Root__";

			while (lexer.Peek(0).Type != AsciiToken::Kind::Eof)
			{
				FbxNode child;
				if (!ParseAsciiNode(lexer, 0, child, error))
					return false;
				outRoot.Children.push_back(std::move(child));
			}

			if (outRoot.Children.empty())
			{
				error = "FBX ASCII contains no valid nodes";
				return false;
			}
			return true;
		}

		struct FbxPropertyEntry
		{
			std::string Name;
			std::string Type;
			std::vector<FbxProperty> Values;
		};

		void CollectPropertiesTable(const FbxNode& owner, std::unordered_map<std::string, FbxPropertyEntry>& outMap)
		{
			for (const FbxNode& child : owner.Children)
			{
				if (child.Name == "Properties70")
				{
					for (const FbxNode& pNode : child.Children)
					{
						if (pNode.Name != "P" || pNode.Properties.empty())
							continue;
						FbxPropertyEntry entry;
						entry.Name = pNode.Properties[0].AsString();
						if (pNode.Properties.size() > 1u)
							entry.Type = pNode.Properties[1].AsString();
						if (pNode.Properties.size() > 4u)
						{
							entry.Values.assign(pNode.Properties.begin() + 4, pNode.Properties.end());
						}
						else if (pNode.Properties.size() == 4u && pNode.Properties[3].IsNumeric())
						{
							entry.Values.push_back(pNode.Properties[3]);
						}
						if (!entry.Name.empty())
							outMap[entry.Name] = std::move(entry);
					}
				}
				else if (child.Name == "Properties60")
				{
					for (const FbxNode& pNode : child.Children)
					{
						if (pNode.Name != "Property" || pNode.Properties.empty())
							continue;
						FbxPropertyEntry entry;
						entry.Name = pNode.Properties[0].AsString();
						if (pNode.Properties.size() > 1u)
							entry.Type = pNode.Properties[1].AsString();
						if (pNode.Properties.size() > 3u)
							entry.Values.assign(pNode.Properties.begin() + 3, pNode.Properties.end());
						if (!entry.Name.empty())
							outMap[entry.Name] = std::move(entry);
					}
				}
			}
		}

		bool TryGetPropInt(const std::unordered_map<std::string, FbxPropertyEntry>& props, const char* key, int64_t& outVal)
		{
			const auto it = props.find(key);
			if (it == props.end() || it->second.Values.empty())
				return false;
			outVal = it->second.Values[0].AsInt64(outVal);
			return true;
		}

		bool TryGetPropDouble(const std::unordered_map<std::string, FbxPropertyEntry>& props, const char* key, double& outVal)
		{
			const auto it = props.find(key);
			if (it == props.end() || it->second.Values.empty())
				return false;
			const double candidate = it->second.Values[0].AsDouble(outVal);
			if (!std::isfinite(candidate))
				return false;
			outVal = candidate;
			return true;
		}

		bool TryGetPropVec3(const std::unordered_map<std::string, FbxPropertyEntry>& props, const char* key, glm::vec3& outVal)
		{
			const auto it = props.find(key);
			if (it == props.end() || it->second.Values.size() < 3u)
				return false;
			const float vx = static_cast<float>(it->second.Values[0].AsDouble(outVal.x));
			const float vy = static_cast<float>(it->second.Values[1].AsDouble(outVal.y));
			const float vz = static_cast<float>(it->second.Values[2].AsDouble(outVal.z));
			if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz))
				return false;
			outVal = glm::vec3(vx, vy, vz);
			return true;
		}

		glm::quat EulerDegToQuat(const glm::vec3& eulerDeg, int32_t rotationOrder)
		{
			const glm::vec3 rad = glm::radians(eulerDeg);
			const glm::quat qx = glm::angleAxis(rad.x, glm::vec3(1.0f, 0.0f, 0.0f));
			const glm::quat qy = glm::angleAxis(rad.y, glm::vec3(0.0f, 1.0f, 0.0f));
			const glm::quat qz = glm::angleAxis(rad.z, glm::vec3(0.0f, 0.0f, 1.0f));

			glm::quat result(1.0f, 0.0f, 0.0f, 0.0f);
			switch (rotationOrder)
			{
			case 1: result = qy * qz * qx; break;
			case 2: result = qx * qz * qy; break;
			case 3: result = qz * qx * qy; break;
			case 4: result = qy * qx * qz; break;
			case 5: result = qx * qy * qz; break;
			case 0:
			default:
				result = qz * qy * qx;
				break;
			}
			return SafeNormalizeQuat(result);
		}

		struct FbxTransformProps
		{
			glm::vec3 LclTranslation { 0.0f };
			glm::vec3 LclRotationDeg { 0.0f };
			glm::vec3 LclScaling { 1.0f };
			glm::vec3 PreRotationDeg { 0.0f };
			glm::vec3 PostRotationDeg { 0.0f };
			glm::vec3 RotationOffset { 0.0f };
			glm::vec3 RotationPivot { 0.0f };
			glm::vec3 ScalingOffset { 0.0f };
			glm::vec3 ScalingPivot { 0.0f };
			glm::vec3 GeometricTranslation { 0.0f };
			glm::vec3 GeometricRotationDeg { 0.0f };
			glm::vec3 GeometricScaling { 1.0f };
			int32_t RotationOrder = 0;

			bool HasPivotsOrOffsets() const
			{
				const auto nonZero = [](const glm::vec3& vec)
				{
					return std::fabs(vec.x) > 1e-6f || std::fabs(vec.y) > 1e-6f || std::fabs(vec.z) > 1e-6f;
				};
				return nonZero(RotationOffset) || nonZero(RotationPivot)
					|| nonZero(ScalingOffset) || nonZero(ScalingPivot);
			}

			bool HasGeometricTransform() const
			{
				const auto nonZero = [](const glm::vec3& vec)
				{
					return std::fabs(vec.x) > 1e-6f || std::fabs(vec.y) > 1e-6f || std::fabs(vec.z) > 1e-6f;
				};
				return nonZero(GeometricTranslation)
					|| nonZero(GeometricRotationDeg)
					|| std::fabs(GeometricScaling.x - 1.0f) > 1e-6f
					|| std::fabs(GeometricScaling.y - 1.0f) > 1e-6f
					|| std::fabs(GeometricScaling.z - 1.0f) > 1e-6f;
			}

			glm::mat4 ComputeGeometricMatrix() const
			{
				if (!HasGeometricTransform())
					return glm::mat4(1.0f);
				return glm::translate(glm::mat4(1.0f), GeometricTranslation)
					* glm::mat4_cast(EulerDegToQuat(GeometricRotationDeg, 0))
					* glm::scale(glm::mat4(1.0f), GeometricScaling);
			}

			void EvaluateLocalTrs(const glm::vec3& trans, const glm::vec3& rotDeg, const glm::vec3& scale,
				glm::vec3& outT, glm::quat& outR, glm::vec3& outS) const
			{
				const glm::quat qPre = EulerDegToQuat(PreRotationDeg, 0);
				const glm::quat qLcl = EulerDegToQuat(rotDeg, RotationOrder);
				const glm::quat qPost = EulerDegToQuat(PostRotationDeg, 0);
				const glm::quat qTotal = SafeNormalizeQuat(qPre * qLcl * glm::inverse(qPost));

				if (!HasPivotsOrOffsets())
				{
					outT = trans;
					outR = qTotal;
					outS = scale;
					return;
				}

				const glm::mat4 localMat =
					glm::translate(glm::mat4(1.0f), trans)
					* glm::translate(glm::mat4(1.0f), RotationOffset)
					* glm::translate(glm::mat4(1.0f), RotationPivot)
					* glm::mat4_cast(qTotal)
					* glm::translate(glm::mat4(1.0f), -RotationPivot)
					* glm::translate(glm::mat4(1.0f), ScalingOffset)
					* glm::translate(glm::mat4(1.0f), ScalingPivot)
					* glm::scale(glm::mat4(1.0f), scale)
					* glm::translate(glm::mat4(1.0f), -ScalingPivot);

				glm::vec3 decScale(1.0f), decTrans(0.0f), decSkew(0.0f);
				glm::vec4 decPersp(0.0f);
				glm::quat decRot(1.0f, 0.0f, 0.0f, 0.0f);
				if (glm::decompose(localMat, decScale, decRot, decTrans, decSkew, decPersp)
					&& IsFiniteVec3(decTrans) && IsFiniteQuat(decRot) && IsFiniteVec3(decScale))
				{
					outT = decTrans;
					outR = SafeNormalizeQuat(decRot);
					outS = decScale;
				}
				else
				{
					outT = trans;
					outR = qTotal;
					outS = scale;
				}
			}

			glm::mat4 EvaluateLocalMatrix() const
			{
				glm::vec3 locT(0.0f), locS(1.0f);
				glm::quat locR(1.0f, 0.0f, 0.0f, 0.0f);
				EvaluateLocalTrs(LclTranslation, LclRotationDeg, LclScaling, locT, locR, locS);
				return glm::translate(glm::mat4(1.0f), locT)
					* glm::mat4_cast(locR)
					* glm::scale(glm::mat4(1.0f), locS);
			}
		};

		FbxTransformProps ExtractTransformProps(const FbxNode& modelNode)
		{
			std::unordered_map<std::string, FbxPropertyEntry> props;
			CollectPropertiesTable(modelNode, props);
			FbxTransformProps out;
			TryGetPropVec3(props, "Lcl Translation", out.LclTranslation);
			TryGetPropVec3(props, "Lcl Rotation", out.LclRotationDeg);
			TryGetPropVec3(props, "Lcl Scaling", out.LclScaling);
			TryGetPropVec3(props, "PreRotation", out.PreRotationDeg);
			TryGetPropVec3(props, "PostRotation", out.PostRotationDeg);
			TryGetPropVec3(props, "RotationOffset", out.RotationOffset);
			TryGetPropVec3(props, "RotationPivot", out.RotationPivot);
			TryGetPropVec3(props, "ScalingOffset", out.ScalingOffset);
			TryGetPropVec3(props, "ScalingPivot", out.ScalingPivot);
			TryGetPropVec3(props, "GeometricTranslation", out.GeometricTranslation);
			TryGetPropVec3(props, "GeometricRotation", out.GeometricRotationDeg);
			TryGetPropVec3(props, "GeometricScaling", out.GeometricScaling);
			int64_t rotOrder = 0;
			if (TryGetPropInt(props, "RotationOrder", rotOrder))
				out.RotationOrder = static_cast<int32_t>(rotOrder);
			return out;
		}

		struct LayerMapping
		{
			std::string MappingType = "ByPolygonVertex";
			std::string ReferenceType = "Direct";
			std::vector<int32_t> Indices;
		};

		LayerMapping ReadLayerMapping(const FbxNode& layerElem)
		{
			LayerMapping out;
			if (const FbxNode* mapNode = layerElem.FindChild("MappingInformationType"))
				out.MappingType = ExtractNodeStringValue(*mapNode);
			if (const FbxNode* refNode = layerElem.FindChild("ReferenceInformationType"))
				out.ReferenceType = ExtractNodeStringValue(*refNode);
			return out;
		}

		size_t ResolveLayerDirectIndex(const LayerMapping& map, size_t cpIdx, size_t pvIdx, size_t polyIdx, size_t dataCount)
		{
			if (dataCount == 0u)
				return std::numeric_limits<size_t>::max();

			size_t logicalIdx = 0u;
			if (map.MappingType == "ByPolygonVertex")
				logicalIdx = pvIdx;
			else if (map.MappingType == "ByVertice" || map.MappingType == "ByVertex" || map.MappingType == "ByControlPoint")
				logicalIdx = cpIdx;
			else if (map.MappingType == "ByPolygon")
				logicalIdx = polyIdx;
			else if (map.MappingType == "AllSame")
				logicalIdx = 0u;
			else
				return std::numeric_limits<size_t>::max();

			size_t directIdx = logicalIdx;
			if (map.ReferenceType == "IndexToDirect" || map.ReferenceType == "Index")
			{
				if (logicalIdx >= map.Indices.size())
					return std::numeric_limits<size_t>::max();
				const int32_t mapped = map.Indices[logicalIdx];
				if (mapped < 0)
					return std::numeric_limits<size_t>::max();
				directIdx = static_cast<size_t>(mapped);
			}
			return directIdx < dataCount ? directIdx : std::numeric_limits<size_t>::max();
		}

		struct FbxConnection
		{
			std::string Kind;
			int64_t ChildId = 0;
			int64_t ParentId = 0;
			std::string PropertyName;
		};

		struct FbxObjectEntry
		{
			int64_t Id = 0;
			std::string Tag;
			std::string Name;
			std::string SubType;
			const FbxNode* Node = nullptr;
		};

		struct FbxParsedScene
		{
			FbxNode RootNode;
			std::unordered_map<int64_t, FbxObjectEntry> ObjectsById;
			std::vector<int64_t> OrderedObjectIds;
			std::unordered_map<int64_t, std::vector<FbxConnection>> ChildrenOf;
			std::unordered_map<int64_t, std::vector<FbxConnection>> ParentsOf;

			bool HasUnitScaleFactor = false;
			double UnitScaleFactor = 1.0;
			int32_t FbxUpAxis = 1;
			int32_t FbxUpAxisSign = 1;
			int32_t FbxFrontAxis = 2;
			int32_t FbxFrontAxisSign = 1;
			int32_t FbxCoordAxis = 0;
			int32_t FbxCoordAxisSign = 1;
		};

		bool BuildFbxParsedScene(const uint8_t* bytes, size_t size, FbxParsedScene& outScene, std::string& error)
		{
			if (!bytes || size == 0u)
			{
				error = "FBX import failed: empty source buffer";
				return false;
			}

			if (IsBinaryFbx(bytes, size))
			{
				if (!ParseBinaryFbx(bytes, size, outScene.RootNode, error))
					return false;
			}
			else
			{
				if (!ParseAsciiFbx(bytes, size, outScene.RootNode, error))
					return false;
			}

			if (const FbxNode* globalSettings = outScene.RootNode.FindChild("GlobalSettings"))
			{
				std::unordered_map<std::string, FbxPropertyEntry> gProps;
				CollectPropertiesTable(*globalSettings, gProps);
				double unitScale = 1.0;
				if (TryGetPropDouble(gProps, "UnitScaleFactor", unitScale) && unitScale > 0.0)
				{
					outScene.HasUnitScaleFactor = true;
					outScene.UnitScaleFactor = unitScale;
				}
				int64_t intVal = 0;
				if (TryGetPropInt(gProps, "UpAxis", intVal)) outScene.FbxUpAxis = static_cast<int32_t>(intVal);
				if (TryGetPropInt(gProps, "UpAxisSign", intVal)) outScene.FbxUpAxisSign = static_cast<int32_t>(intVal);
				if (TryGetPropInt(gProps, "FrontAxis", intVal)) outScene.FbxFrontAxis = static_cast<int32_t>(intVal);
				if (TryGetPropInt(gProps, "FrontAxisSign", intVal)) outScene.FbxFrontAxisSign = static_cast<int32_t>(intVal);
				if (TryGetPropInt(gProps, "CoordAxis", intVal)) outScene.FbxCoordAxis = static_cast<int32_t>(intVal);
				if (TryGetPropInt(gProps, "CoordAxisSign", intVal)) outScene.FbxCoordAxisSign = static_cast<int32_t>(intVal);
			}

			const auto resolveObjectId = [](const FbxProperty& prop) -> int64_t
			{
				if (prop.IsNumeric())
					return prop.AsInt64(0);
				const std::string str = prop.AsString();
				if (str.empty() || str == "Model::Scene" || str == "Scene" || str == "RootNode")
					return 0;
				const uint64_t hashed = Fnv1a64Bytes(str.data(), str.size()) | 0x4000000000000000ULL;
				return static_cast<int64_t>(hashed);
			};

			if (const FbxNode* objectsNode = outScene.RootNode.FindChild("Objects"))
			{
				for (const FbxNode& objNode : objectsNode->Children)
				{
					if (objNode.Properties.empty())
						continue;

					const bool numericId = objNode.Properties[0].IsNumeric();
					const int64_t id = resolveObjectId(objNode.Properties[0]);
					if (id == 0)
						continue;

					FbxObjectEntry entry;
					entry.Id = id;
					entry.Tag = (objNode.Name == "SubDeformer") ? std::string("Deformer") : objNode.Name;
					if (numericId)
					{
						if (objNode.Properties.size() > 1u)
							entry.Name = CleanFbxName(objNode.Properties[1].AsString());
						if (objNode.Properties.size() > 2u)
							entry.SubType = CleanFbxName(objNode.Properties[2].AsString());
					}
					else
					{
						entry.Name = CleanFbxName(objNode.Properties[0].AsString());
						if (objNode.Properties.size() > 1u)
							entry.SubType = CleanFbxName(objNode.Properties[1].AsString());
					}
					entry.Node = &objNode;

					if (outScene.ObjectsById.find(id) == outScene.ObjectsById.end())
						outScene.OrderedObjectIds.push_back(id);
					outScene.ObjectsById[id] = std::move(entry);
				}
			}

			if (const FbxNode* connsNode = outScene.RootNode.FindChild("Connections"))
			{
				for (const FbxNode& connNode : connsNode->Children)
				{
					if ((connNode.Name != "C" && connNode.Name != "Connect") || connNode.Properties.size() < 3u)
						continue;
					FbxConnection conn;
					conn.Kind = connNode.Properties[0].AsString();
					conn.ChildId = resolveObjectId(connNode.Properties[1]);
					conn.ParentId = resolveObjectId(connNode.Properties[2]);
					if (connNode.Properties.size() > 3u)
						conn.PropertyName = connNode.Properties[3].AsString();

					outScene.ChildrenOf[conn.ParentId].push_back(conn);
					outScene.ParentsOf[conn.ChildId].push_back(conn);
				}
			}

			return true;
		}
		struct ExpandedVertexKey
		{
			int32_t ControlPointIdx = -1;
			uint32_t Nx = 0, Ny = 0, Nz = 0;
			uint32_t U0 = 0, V0 = 0;
			uint32_t U1 = 0, V1 = 0;
			uint32_t Cr = 0, Cg = 0, Cb = 0, Ca = 0;

			static uint32_t FloatBits(float val)
			{
				if (val == 0.0f) val = 0.0f;
				uint32_t bits = 0u;
				std::memcpy(&bits, &val, sizeof(bits));
				return bits;
			}

			bool operator==(const ExpandedVertexKey& other) const
			{
				return ControlPointIdx == other.ControlPointIdx
					&& Nx == other.Nx && Ny == other.Ny && Nz == other.Nz
					&& U0 == other.U0 && V0 == other.V0
					&& U1 == other.U1 && V1 == other.V1
					&& Cr == other.Cr && Cg == other.Cg && Cb == other.Cb && Ca == other.Ca;
			}
		};

		struct ExpandedVertexKeyHash
		{
			size_t operator()(const ExpandedVertexKey& key) const
			{
				uint64_t hash = 14695981039346656037ULL;
				const auto mix = [&hash](uint32_t val)
				{
					hash ^= static_cast<uint64_t>(val);
					hash *= 1099511628211ULL;
				};
				mix(static_cast<uint32_t>(key.ControlPointIdx));
				mix(key.Nx); mix(key.Ny); mix(key.Nz);
				mix(key.U0); mix(key.V0);
				mix(key.U1); mix(key.V1);
				mix(key.Cr); mix(key.Cg); mix(key.Cb); mix(key.Ca);
				return static_cast<size_t>(hash);
			}
		};

		struct FbxScalarCurve
		{
			std::vector<float> Times;
			std::vector<float> Values;

			bool Empty() const { return Times.empty(); }

			float Evaluate(float timeSec, float fallback) const
			{
				if (Times.empty())
					return fallback;
				if (timeSec <= Times.front() || Times.size() == 1u)
					return Values.front();
				if (timeSec >= Times.back())
					return Values.back();

				const auto upper = std::upper_bound(Times.begin(), Times.end(), timeSec);
				const size_t rightIdx = std::min(static_cast<size_t>(upper - Times.begin()), Times.size() - 1u);
				const size_t leftIdx = rightIdx > 0u ? rightIdx - 1u : 0u;
				const float span = Times[rightIdx] - Times[leftIdx];
				const float alpha = span > 1e-6f ? std::clamp((timeSec - Times[leftIdx]) / span, 0.0f, 1.0f) : 0.0f;
				return Values[leftIdx] + (Values[rightIdx] - Values[leftIdx]) * alpha;
			}
		};

		bool ReadAnimCurve(const FbxNode& curveNode, FbxScalarCurve& outCurve)
		{
			outCurve.Times.clear();
			outCurve.Values.clear();
			const FbxNode* keyTimeNode = curveNode.FindChild("KeyTime");
			const FbxNode* keyValNode = curveNode.FindChild("KeyValueFloat");
			if (!keyTimeNode || !keyValNode)
				return false;

			std::vector<int64_t> rawTimes;
			std::vector<double> rawVals;
			if (!ExtractInt64Array(*keyTimeNode, rawTimes) || !ExtractDoubleArray(*keyValNode, rawVals))
				return false;

			const size_t count = std::min(rawTimes.size(), rawVals.size());
			if (count == 0u)
				return false;

			std::vector<std::pair<float, float>> pairs;
			pairs.reserve(count);
			for (size_t idx = 0; idx < count; ++idx)
			{
				const float tSec = static_cast<float>(static_cast<double>(rawTimes[idx]) / kFbxTimePerSecond);
				const float val = static_cast<float>(rawVals[idx]);
				if (std::isfinite(tSec) && std::isfinite(val))
					pairs.emplace_back(std::max(0.0f, tSec), val);
			}
			if (pairs.empty())
				return false;

			std::stable_sort(pairs.begin(), pairs.end(),
				[](const std::pair<float, float>& lhs, const std::pair<float, float>& rhs)
				{
					return lhs.first < rhs.first;
				});

			outCurve.Times.reserve(pairs.size());
			outCurve.Values.reserve(pairs.size());
			for (const auto& pair : pairs)
			{
				outCurve.Times.push_back(pair.first);
				outCurve.Values.push_back(pair.second);
			}
			return true;
		}

		struct ParsedMaterialOutput
		{
			MaterialDesc Desc;
			std::string SanitizedBaseName;
			std::string AlbedoSourceHint;
			std::string NormalSourceHint;
			std::string MetallicSourceHint;
			std::string RoughnessSourceHint;
			std::string OcclusionSourceHint;
			std::string EmissiveSourceHint;
			int64_t AlbedoTextureId = 0;
			int64_t NormalTextureId = 0;
			int64_t MetallicTextureId = 0;
			int64_t RoughnessTextureId = 0;
			int64_t OcclusionTextureId = 0;
			int64_t EmissiveTextureId = 0;
		};

		struct ParsedTextureOutput
		{
			int64_t TextureObjectId = 0;
			std::string RelativeFilename;
			std::string FileName;
			std::vector<uint8_t> EmbeddedBytes;
		};

		bool ParseFbxBytesInternal(
			const uint8_t* bytes,
			size_t size,
			const ModelImportSettings& settings,
			WModelData& outModel,
			std::vector<ParsedMaterialOutput>* outMaterials,
			std::unordered_map<int64_t, ParsedTextureOutput>* outTextures,
			WSkeletonData* outSkeleton,
			std::vector<WAnimationClipData>* outClips,
			std::vector<std::string>* outWarnings,
			std::string* outError)
		{
			const auto fail = [&](const std::string& msg) -> bool
			{
				if (outError) *outError = msg;
				return false;
			};

			outModel = WModelData{};
			if (outMaterials) outMaterials->clear();
			if (outTextures) outTextures->clear();
			if (outSkeleton) *outSkeleton = WSkeletonData{};
			if (outClips) outClips->clear();
			if (outWarnings) outWarnings->clear();

			if (!bytes || size == 0u)
				return fail("FBX import failed: input buffer is empty");

			const uint64_t sourceFingerprint = Fnv1a64Bytes(bytes, size);

			FbxParsedScene scene;
			std::string parseError;
			if (!BuildFbxParsedScene(bytes, size, scene, parseError))
				return fail(parseError);

			const float userScale = (std::isfinite(settings.Scale) && settings.Scale > 0.0f)
				? settings.Scale : 1.0f;
			const float unitToMeters = scene.HasUnitScaleFactor
				? static_cast<float>(scene.UnitScaleFactor * 0.01)
				: 1.0f;
			const float totalScale = (std::isfinite(unitToMeters) && unitToMeters > 0.0f)
				? (unitToMeters * userScale) : userScale;

			glm::mat4 axisRot(1.0f);
			if (scene.FbxUpAxis == 2)
			{
				const float deg = (scene.FbxUpAxisSign < 0) ? 90.0f : -90.0f;
				axisRot = glm::rotate(glm::mat4(1.0f), glm::radians(deg), glm::vec3(1.0f, 0.0f, 0.0f));
			}
			else if (scene.FbxUpAxis == 0)
			{
				const float deg = (scene.FbxUpAxisSign < 0) ? -90.0f : 90.0f;
				axisRot = glm::rotate(glm::mat4(1.0f), glm::radians(deg), glm::vec3(0.0f, 0.0f, 1.0f));
			}
			else if (scene.FbxUpAxis == 1 && scene.FbxUpAxisSign < 0)
			{
				axisRot = glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			}
			else if (settings.UpAxis == 1u)
			{
				axisRot = glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			}
			const glm::mat3 axisRot3 = glm::mat3(axisRot);
			const glm::quat axisQuat = SafeNormalizeQuat(glm::quat_cast(axisRot3));
			const glm::mat4 worldScaleMat = glm::scale(glm::mat4(1.0f), glm::vec3(totalScale));
			const glm::mat4 worldInvScaleMat = glm::scale(glm::mat4(1.0f), glm::vec3(1.0f / std::max(totalScale, 1e-8f)));
			const glm::mat4 axisRotInv = glm::transpose(axisRot);

			std::unordered_map<int64_t, ParsedTextureOutput> parsedTextures;
			for (int64_t objId : scene.OrderedObjectIds)
			{
				const FbxObjectEntry& entry = scene.ObjectsById[objId];
				if (entry.Tag != "Texture")
					continue;
				ParsedTextureOutput tex;
				tex.TextureObjectId = objId;
				if (const FbxNode* relNode = entry.Node->FindChild("RelativeFilename"))
					tex.RelativeFilename = ExtractNodeStringValue(*relNode);
				if (const FbxNode* fileNode = entry.Node->FindChild("FileName"))
					tex.FileName = ExtractNodeStringValue(*fileNode);
				if (tex.RelativeFilename.empty() && tex.FileName.empty())
				{
					if (const FbxNode* mediaNode = entry.Node->FindChild("Media"))
						tex.RelativeFilename = ExtractNodeStringValue(*mediaNode);
				}

				if (const auto childIt = scene.ChildrenOf.find(objId); childIt != scene.ChildrenOf.end())
				{
					for (const FbxConnection& conn : childIt->second)
					{
						const auto videoIt = scene.ObjectsById.find(conn.ChildId);
						if (videoIt == scene.ObjectsById.end() || videoIt->second.Tag != "Video")
							continue;
						const FbxNode* videoNode = videoIt->second.Node;
						if (tex.RelativeFilename.empty())
						{
							if (const FbxNode* vr = videoNode->FindChild("RelativeFilename"))
								tex.RelativeFilename = ExtractNodeStringValue(*vr);
						}
						if (tex.FileName.empty())
						{
							if (const FbxNode* vf = videoNode->FindChild("FileName"))
								tex.FileName = ExtractNodeStringValue(*vf);
						}
						if (const FbxNode* contentNode = videoNode->FindChild("Content"))
						{
							if (!contentNode->Properties.empty()
								&& contentNode->Properties[0].Type == FbxProperty::Kind::Raw
								&& !contentNode->Properties[0].RawVal.empty())
							{
								tex.EmbeddedBytes = contentNode->Properties[0].RawVal;
							}
						}
					}
				}
				parsedTextures[objId] = std::move(tex);
			}
			if (outTextures)
				*outTextures = parsedTextures;

			std::vector<ParsedMaterialOutput> parsedMaterials;
			std::unordered_map<int64_t, int32_t> materialIdToSlot;
			for (int64_t objId : scene.OrderedObjectIds)
			{
				const FbxObjectEntry& entry = scene.ObjectsById[objId];
				if (entry.Tag != "Material")
					continue;

				ParsedMaterialOutput matOut;
				matOut.Desc.Name = entry.Name.empty() ? ("Material_" + std::to_string(parsedMaterials.size())) : entry.Name;
				matOut.SanitizedBaseName = SanitizeFileName(matOut.Desc.Name, "material_" + std::to_string(parsedMaterials.size()));

				std::unordered_map<std::string, FbxPropertyEntry> mProps;
				CollectPropertiesTable(*entry.Node, mProps);

				glm::vec3 diffuseCol(1.0f);
				double diffuseFactor = 1.0;
				if (!TryGetPropVec3(mProps, "DiffuseColor", diffuseCol))
					TryGetPropVec3(mProps, "Diffuse", diffuseCol);
				TryGetPropDouble(mProps, "DiffuseFactor", diffuseFactor);
				diffuseCol = glm::clamp(diffuseCol * static_cast<float>(diffuseFactor), glm::vec3(0.0f), glm::vec3(1.0f));

				float alpha = 1.0f;
				double opacity = 1.0;
				if (TryGetPropDouble(mProps, "Opacity", opacity))
				{
					alpha = std::clamp(static_cast<float>(opacity), 0.0f, 1.0f);
					if (alpha < 0.999f)
						matOut.Desc.BlendMode = MaterialBlendMode::Transparent;
				}
				matOut.Desc.BaseColor = glm::vec4(diffuseCol, alpha);

				double roughness = 0.5;
				double shininess = 32.0;
				if (TryGetPropDouble(mProps, "Roughness", roughness))
				{
					matOut.Desc.Roughness = std::clamp(static_cast<float>(roughness), 0.04f, 1.0f);
				}
				else if (TryGetPropDouble(mProps, "Shininess", shininess)
					|| TryGetPropDouble(mProps, "ShininessExponent", shininess))
				{
					const float approxRough = std::sqrt(2.0f / (std::max(static_cast<float>(shininess), 1.0f) + 2.0f));
					matOut.Desc.Roughness = std::clamp(approxRough, 0.04f, 1.0f);
				}

				double metallic = 0.0;
				if (TryGetPropDouble(mProps, "Metallic", metallic)
					|| TryGetPropDouble(mProps, "Metalness", metallic))
				{
					matOut.Desc.Metallic = std::clamp(static_cast<float>(metallic), 0.0f, 1.0f);
				}
				else if (TryGetPropDouble(mProps, "ReflectionFactor", metallic) && entry.SubType == "Phong")
				{
					matOut.Desc.Metallic = std::clamp(static_cast<float>(metallic) * 0.5f, 0.0f, 1.0f);
				}

				glm::vec3 emissiveCol(0.0f);
				double emissiveFactor = 1.0;
				if (TryGetPropVec3(mProps, "EmissiveColor", emissiveCol)
					|| TryGetPropVec3(mProps, "Emissive", emissiveCol))
				{
					TryGetPropDouble(mProps, "EmissiveFactor", emissiveFactor);
					matOut.Desc.Emissive = glm::max(emissiveCol * static_cast<float>(emissiveFactor), glm::vec3(0.0f));
				}

				if (const auto childIt = scene.ChildrenOf.find(objId); childIt != scene.ChildrenOf.end())
				{
					for (const FbxConnection& conn : childIt->second)
					{
						const auto texIt = parsedTextures.find(conn.ChildId);
						if (texIt == parsedTextures.end())
							continue;
						const std::string propLower = ToLowerAscii(conn.PropertyName);
						const std::string hint = !texIt->second.RelativeFilename.empty()
							? texIt->second.RelativeFilename : texIt->second.FileName;
						if (propLower.find("diffuse") != std::string::npos
							|| propLower.find("basecolor") != std::string::npos
							|| propLower.find("albedo") != std::string::npos)
						{
							matOut.AlbedoTextureId = conn.ChildId;
							matOut.AlbedoSourceHint = hint;
						}
						else if (propLower.find("normal") != std::string::npos || propLower.find("bump") != std::string::npos)
						{
							matOut.NormalTextureId = conn.ChildId;
							matOut.NormalSourceHint = hint;
						}
						else if (propLower.find("emissive") != std::string::npos)
						{
							matOut.EmissiveTextureId = conn.ChildId;
							matOut.EmissiveSourceHint = hint;
						}
						else if (propLower.find("occlusion") != std::string::npos || propLower.find("ambient") != std::string::npos)
						{
							matOut.OcclusionTextureId = conn.ChildId;
							matOut.OcclusionSourceHint = hint;
						}
						else if (propLower.find("roughness") != std::string::npos)
						{
							matOut.RoughnessTextureId = conn.ChildId;
							matOut.RoughnessSourceHint = hint;
						}
						else if (propLower.find("metallic") != std::string::npos || propLower.find("metalness") != std::string::npos)
						{
							matOut.MetallicTextureId = conn.ChildId;
							matOut.MetallicSourceHint = hint;
						}
					}
				}

				const int32_t slotIdx = static_cast<int32_t>(parsedMaterials.size());
				materialIdToSlot[objId] = slotIdx;
				parsedMaterials.push_back(std::move(matOut));
			}

			struct ModelNodeBuild
			{
				int64_t ObjectId = 0;
				std::string Name;
				std::string SubType;
				int32_t ParentNodeIdx = -1;
				int64_t GeometryId = 0;
				FbxTransformProps TransformProps;
				glm::mat4 FbxLocalMat { 1.0f };
				glm::mat4 FbxWorldMat { 1.0f };
				std::vector<int32_t> ConnectedMaterialSlots;
			};

			std::vector<ModelNodeBuild> modelBuilds;
			std::unordered_map<int64_t, int32_t> modelIdToNodeIdx;

			for (int64_t objId : scene.OrderedObjectIds)
			{
				const FbxObjectEntry& entry = scene.ObjectsById[objId];
				if (entry.Tag != "Model")
					continue;
				ModelNodeBuild build;
				build.ObjectId = objId;
				build.Name = entry.Name.empty() ? ("Node_" + std::to_string(modelBuilds.size())) : entry.Name;
				build.SubType = entry.SubType;
				build.TransformProps = ExtractTransformProps(*entry.Node);
				build.FbxLocalMat = build.TransformProps.EvaluateLocalMatrix();

				if (const auto childIt = scene.ChildrenOf.find(objId); childIt != scene.ChildrenOf.end())
				{
					for (const FbxConnection& conn : childIt->second)
					{
						const auto childObjIt = scene.ObjectsById.find(conn.ChildId);
						if (childObjIt == scene.ObjectsById.end())
							continue;
						if (childObjIt->second.Tag == "Geometry" && childObjIt->second.SubType != "Shape")
						{
							if (build.GeometryId == 0)
								build.GeometryId = conn.ChildId;
						}
						else if (childObjIt->second.Tag == "Material")
						{
							const auto slotIt = materialIdToSlot.find(conn.ChildId);
							if (slotIt != materialIdToSlot.end())
								build.ConnectedMaterialSlots.push_back(slotIt->second);
						}
					}
				}

				const int32_t nodeIdx = static_cast<int32_t>(modelBuilds.size());
				modelIdToNodeIdx[objId] = nodeIdx;
				modelBuilds.push_back(std::move(build));
			}

			for (size_t idx = 0; idx < modelBuilds.size(); ++idx)
			{
				const int64_t objId = modelBuilds[idx].ObjectId;
				if (const auto parIt = scene.ParentsOf.find(objId); parIt != scene.ParentsOf.end())
				{
					for (const FbxConnection& conn : parIt->second)
					{
						const auto pNodeIt = modelIdToNodeIdx.find(conn.ParentId);
						if (pNodeIt != modelIdToNodeIdx.end() && pNodeIt->second != static_cast<int32_t>(idx))
						{
							modelBuilds[idx].ParentNodeIdx = pNodeIt->second;
							break;
						}
					}
				}
			}

			for (size_t idx = 0; idx < modelBuilds.size(); ++idx)
			{
				std::unordered_set<int32_t> visited;
				int32_t cur = static_cast<int32_t>(idx);
				while (cur >= 0)
				{
					if (!visited.insert(cur).second)
					{
						modelBuilds[idx].ParentNodeIdx = -1;
						break;
					}
					cur = modelBuilds[static_cast<size_t>(cur)].ParentNodeIdx;
				}
			}

			std::unordered_set<int64_t> boundGeoms;
			for (const ModelNodeBuild& mb : modelBuilds)
				if (mb.GeometryId != 0)
					boundGeoms.insert(mb.GeometryId);

			for (int64_t objId : scene.OrderedObjectIds)
			{
				const FbxObjectEntry& entry = scene.ObjectsById[objId];
				if (entry.Tag == "Geometry" && entry.SubType != "Shape" && boundGeoms.count(objId) == 0)
				{
					ModelNodeBuild synth;
					synth.ObjectId = objId;
					synth.Name = entry.Name.empty() ? ("Mesh_" + std::to_string(modelBuilds.size())) : entry.Name;
					synth.SubType = "Mesh";
					synth.GeometryId = objId;
					modelBuilds.push_back(std::move(synth));
					boundGeoms.insert(objId);
				}
			}

			{
				std::vector<uint8_t> resolved(modelBuilds.size(), 0u);
				std::function<glm::mat4(size_t)> resolveWorld = [&](size_t idx) -> glm::mat4
				{
					if (resolved[idx] == 2u)
						return modelBuilds[idx].FbxWorldMat;
					if (resolved[idx] == 1u)
						return glm::mat4(1.0f);
					resolved[idx] = 1u;
					glm::mat4 parentMat(1.0f);
					const int32_t parentIdx = modelBuilds[idx].ParentNodeIdx;
					if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < modelBuilds.size())
						parentMat = resolveWorld(static_cast<size_t>(parentIdx));
					modelBuilds[idx].FbxWorldMat = parentMat * modelBuilds[idx].FbxLocalMat;
					resolved[idx] = 2u;
					return modelBuilds[idx].FbxWorldMat;
				};
				for (size_t idx = 0; idx < modelBuilds.size(); ++idx)
					resolveWorld(idx);
			}

			outModel.Nodes.reserve(modelBuilds.size());
			for (const ModelNodeBuild& mb : modelBuilds)
			{
				WModelNode node;
				node.Parent = mb.ParentNodeIdx;
				node.MeshIndex = -1;
				node.Name = mb.Name;

				glm::vec3 locT(0.0f), locS(1.0f);
				glm::quat locR(1.0f, 0.0f, 0.0f, 0.0f);
				mb.TransformProps.EvaluateLocalTrs(
					mb.TransformProps.LclTranslation,
					mb.TransformProps.LclRotationDeg,
					mb.TransformProps.LclScaling,
					locT, locR, locS);
				node.Translation = axisRot3 * (locT * totalScale);
				node.Rotation = SafeNormalizeQuat(axisQuat * locR * glm::conjugate(axisQuat));
				node.Scale = TransformAbsAxisScale(axisRot3, locS);
				outModel.Nodes.push_back(std::move(node));
			}

			struct MorphAnimTargetBinding
			{
				uint32_t MeshNodeIndex = 0u;
				uint32_t GlobalMorphIndex = 0u;
			};
			std::unordered_map<int64_t, std::vector<MorphAnimTargetBinding>> blendChannelToMorphTarget;
			std::unordered_map<int64_t, uint32_t> skippedMorphWarnCount;

			bool anyUv1 = false;
			bool anyColors = false;
			bool anySkin8 = false;
			uint32_t meshesMissingNormals = 0u;

			struct ControlPointInfluence
			{
				int32_t JointIdx = 0;
				float Weight = 0.0f;
			};
			for (size_t nodeIdx = 0; nodeIdx < modelBuilds.size(); ++nodeIdx)
			{
				const ModelNodeBuild& mb = modelBuilds[nodeIdx];
				if (mb.GeometryId == 0)
					continue;
				const auto geomIt = scene.ObjectsById.find(mb.GeometryId);
				if (geomIt == scene.ObjectsById.end() || !geomIt->second.Node)
					continue;

				const FbxNode& geomNode = *geomIt->second.Node;
				const FbxNode* vertsNode = geomNode.FindChild("Vertices");
				const FbxNode* polyIdxNode = geomNode.FindChild("PolygonVertexIndex");
				if (!vertsNode || !polyIdxNode)
					continue;

				std::vector<double> rawVerts;
				std::vector<int32_t> rawPolyIndices;
				if (!ExtractDoubleArray(*vertsNode, rawVerts) || rawVerts.size() < 3u)
					continue;
				if (!ExtractInt32Array(*polyIdxNode, rawPolyIndices) || rawPolyIndices.size() < 3u)
					continue;

				const size_t cpCount = rawVerts.size() / 3u;
				const glm::mat4 geoMatrix = mb.TransformProps.ComputeGeometricMatrix();
				const glm::mat3 geoRotScale = glm::mat3(geoMatrix);
				const float geoDet = glm::determinant(geoRotScale);
				const glm::mat3 geoNormalMat = (std::fabs(geoDet) > 1e-8f)
					? glm::transpose(glm::inverse(geoRotScale))
					: glm::mat3(1.0f);

				std::vector<glm::vec3> controlPoints(cpCount);
				for (size_t cp = 0; cp < cpCount; ++cp)
				{
					const glm::vec3 rawPos(
						static_cast<float>(rawVerts[cp * 3u + 0u]),
						static_cast<float>(rawVerts[cp * 3u + 1u]),
						static_cast<float>(rawVerts[cp * 3u + 2u]));
					const glm::vec3 geoPos = glm::vec3(geoMatrix * glm::vec4(rawPos, 1.0f));
					controlPoints[cp] = axisRot3 * (geoPos * totalScale);
				}

				bool hasNormals = false;
				LayerMapping normalMap;
				std::vector<glm::vec3> normalData;
				if (const FbxNode* normLayer = geomNode.FindChild("LayerElementNormal"))
				{
					if (const FbxNode* normVals = normLayer->FindChild("Normals"))
					{
						std::vector<double> rawNorms;
						if (ExtractDoubleArray(*normVals, rawNorms) && rawNorms.size() >= 3u)
						{
							hasNormals = true;
							normalMap = ReadLayerMapping(*normLayer);
							if (const FbxNode* idxNode = normLayer->FindChild("NormalsIndex"))
								ExtractInt32Array(*idxNode, normalMap.Indices);
							const size_t nCount = rawNorms.size() / 3u;
							normalData.resize(nCount);
							for (size_t nIdx = 0; nIdx < nCount; ++nIdx)
							{
								const glm::vec3 rn(
									static_cast<float>(rawNorms[nIdx * 3u + 0u]),
									static_cast<float>(rawNorms[nIdx * 3u + 1u]),
									static_cast<float>(rawNorms[nIdx * 3u + 2u]));
								const glm::vec3 tn = axisRot3 * (geoNormalMat * rn);
								const float len = glm::length(tn);
								normalData[nIdx] = (std::isfinite(len) && len > 1e-6f)
									? (tn / len) : glm::vec3(0.0f, 1.0f, 0.0f);
							}
						}
					}
				}
				if (!hasNormals && !settings.GenerateNormals)
					return fail("FBX import failed: mesh '" + mb.Name + "' has no normals and generateNormals is disabled");
				if (!hasNormals)
					++meshesMissingNormals;

				struct UvChannelData
				{
					bool Present = false;
					LayerMapping Map;
					std::vector<glm::vec2> Uvs;
				};
				UvChannelData uvChannels[2];
				for (const FbxNode& child : geomNode.Children)
				{
					if (child.Name != "LayerElementUV")
						continue;
					int64_t chanIdx = -1;
					if (!child.Properties.empty() && child.Properties[0].IsNumeric())
						chanIdx = child.Properties[0].AsInt64(-1);
					if (chanIdx < 0)
						chanIdx = uvChannels[0].Present ? 1 : 0;
					if (chanIdx < 0 || chanIdx > 1)
						continue;

					const FbxNode* uvNode = child.FindChild("UV");
					if (!uvNode)
						continue;
					std::vector<double> rawUvs;
					if (!ExtractDoubleArray(*uvNode, rawUvs) || rawUvs.size() < 2u)
						continue;

					UvChannelData& dst = uvChannels[chanIdx];
					dst.Present = true;
					dst.Map = ReadLayerMapping(child);
					if (const FbxNode* uvIdxNode = child.FindChild("UVIndex"))
						ExtractInt32Array(*uvIdxNode, dst.Map.Indices);
					const size_t uCount = rawUvs.size() / 2u;
					dst.Uvs.resize(uCount);
					for (size_t uIdx = 0; uIdx < uCount; ++uIdx)
					{
						const float uvX = static_cast<float>(rawUvs[uIdx * 2u + 0u]);
						const float uvY = 1.0f - static_cast<float>(rawUvs[uIdx * 2u + 1u]);
						dst.Uvs[uIdx] = glm::vec2(
							std::isfinite(uvX) ? uvX : 0.0f,
							std::isfinite(uvY) ? uvY : 0.0f);
					}
				}
				if (uvChannels[1].Present)
					anyUv1 = true;

				bool hasColorLayer = false;
				LayerMapping colorMap;
				std::vector<glm::vec4> colorData;
				if (const FbxNode* colorLayer = geomNode.FindChild("LayerElementColor"))
				{
					if (const FbxNode* colNode = colorLayer->FindChild("Colors"))
					{
						std::vector<double> rawCols;
						if (ExtractDoubleArray(*colNode, rawCols) && rawCols.size() >= 4u)
						{
							hasColorLayer = true;
							anyColors = true;
							colorMap = ReadLayerMapping(*colorLayer);
							if (const FbxNode* colIdxNode = colorLayer->FindChild("ColorIndex"))
								ExtractInt32Array(*colIdxNode, colorMap.Indices);
							const size_t cCount = rawCols.size() / 4u;
							colorData.resize(cCount);
							for (size_t cIdx = 0; cIdx < cCount; ++cIdx)
							{
								const glm::vec4 col(
									static_cast<float>(rawCols[cIdx * 4u + 0u]),
									static_cast<float>(rawCols[cIdx * 4u + 1u]),
									static_cast<float>(rawCols[cIdx * 4u + 2u]),
									static_cast<float>(rawCols[cIdx * 4u + 3u]));
								colorData[cIdx] = glm::clamp(col, glm::vec4(0.0f), glm::vec4(1.0f));
							}
						}
					}
				}

				bool hasMatLayer = false;
				LayerMapping matMap;
				std::vector<int32_t> matIndices;
				if (const FbxNode* matLayer = geomNode.FindChild("LayerElementMaterial"))
				{
					if (const FbxNode* mIdxNode = matLayer->FindChild("Materials"))
					{
						if (ExtractInt32Array(*mIdxNode, matIndices) && !matIndices.empty())
						{
							hasMatLayer = true;
							matMap = ReadLayerMapping(*matLayer);
						}
					}
				}

				struct TriCorner
				{
					int32_t CpIdx = 0;
					size_t PvIdx = 0;
					size_t PolyIdx = 0;
				};
				struct PolyCorner
				{
					int32_t CpIdx = 0;
					size_t PvIdx = 0;
				};

				std::map<int32_t, std::vector<TriCorner>> submeshTriangles;
				std::vector<PolyCorner> currentPoly;
				size_t polyIdx = 0u;

				std::vector<int32_t> effectiveMatSlots = mb.ConnectedMaterialSlots;
				if (effectiveMatSlots.empty())
				{
					if (const auto geomChildIt = scene.ChildrenOf.find(mb.GeometryId); geomChildIt != scene.ChildrenOf.end())
					{
						for (const FbxConnection& matConn : geomChildIt->second)
						{
							const auto slotIt = materialIdToSlot.find(matConn.ChildId);
							if (slotIt != materialIdToSlot.end())
								effectiveMatSlots.push_back(slotIt->second);
						}
					}
				}

				const auto emitPolygon = [&]()
				{
					if (currentPoly.size() >= 3u)
					{
						int32_t localMatIdx = 0;
						if (hasMatLayer)
						{
							size_t lookup = 0u;
							if (matMap.MappingType == "ByPolygon")
								lookup = polyIdx;
							else if (matMap.MappingType == "ByPolygonVertex")
								lookup = currentPoly[0].PvIdx;
							else if (matMap.MappingType == "AllSame")
								lookup = 0u;
							if (lookup < matIndices.size())
								localMatIdx = matIndices[lookup];
						}

						int32_t globalSlot = -1;
						if (settings.ExportMaterials && !effectiveMatSlots.empty())
						{
							if (localMatIdx >= 0 && static_cast<size_t>(localMatIdx) < effectiveMatSlots.size())
								globalSlot = effectiveMatSlots[static_cast<size_t>(localMatIdx)];
							else
								globalSlot = effectiveMatSlots[0];
						}

						auto& dstTris = submeshTriangles[globalSlot];
						for (size_t fan = 1u; fan + 1u < currentPoly.size(); ++fan)
						{
							dstTris.push_back({ currentPoly[0].CpIdx, currentPoly[0].PvIdx, polyIdx });
							dstTris.push_back({ currentPoly[fan].CpIdx, currentPoly[fan].PvIdx, polyIdx });
							dstTris.push_back({ currentPoly[fan + 1u].CpIdx, currentPoly[fan + 1u].PvIdx, polyIdx });
						}
					}
					currentPoly.clear();
					++polyIdx;
				};

				for (size_t pvIdx = 0; pvIdx < rawPolyIndices.size(); ++pvIdx)
				{
					const int32_t rawIdx = rawPolyIndices[pvIdx];
					const bool isEnd = (rawIdx < 0);
					const int32_t cpIdx = isEnd ? (~rawIdx) : rawIdx;
					if (cpIdx >= 0 && static_cast<size_t>(cpIdx) < cpCount)
						currentPoly.push_back({ cpIdx, pvIdx });
					if (isEnd)
						emitPolygon();
				}
				if (currentPoly.size() >= 3u)
					emitPolygon();

				if (submeshTriangles.empty())
					continue;

				const uint32_t meshVertexBase = static_cast<uint32_t>(outModel.Vertices.size());
				std::unordered_map<ExpandedVertexKey, uint32_t, ExpandedVertexKeyHash> localDedup;
				std::vector<int32_t> localVertexToControlPoint;

				WModelMeshRange meshRange;
				meshRange.FirstSubmesh = static_cast<uint32_t>(outModel.Submeshes.size());
				meshRange.SkinIndex = -1;

				for (const auto& [globalSlot, corners] : submeshTriangles)
				{
					if (corners.empty())
						continue;

					WModelSubmesh submesh;
					submesh.IndexOffset = static_cast<uint32_t>(outModel.Indices.size());
					submesh.MaterialSlot = globalSlot;
					glm::vec3 sMin(std::numeric_limits<float>::max());
					glm::vec3 sMax(std::numeric_limits<float>::lowest());

					for (const TriCorner& corner : corners)
					{
						glm::vec3 norm(0.0f, 1.0f, 0.0f);
						if (hasNormals)
						{
							const size_t nIdx = ResolveLayerDirectIndex(
								normalMap, static_cast<size_t>(corner.CpIdx), corner.PvIdx, corner.PolyIdx, normalData.size());
							if (nIdx < normalData.size())
								norm = normalData[nIdx];
						}
						else
						{
							norm = glm::vec3(0.0f);
						}

						glm::vec2 uv0(0.0f);
						if (uvChannels[0].Present)
						{
							const size_t uIdx = ResolveLayerDirectIndex(
								uvChannels[0].Map, static_cast<size_t>(corner.CpIdx), corner.PvIdx, corner.PolyIdx, uvChannels[0].Uvs.size());
							if (uIdx < uvChannels[0].Uvs.size())
								uv0 = uvChannels[0].Uvs[uIdx];
						}

						glm::vec2 uv1 = uv0;
						if (uvChannels[1].Present)
						{
							const size_t uIdx = ResolveLayerDirectIndex(
								uvChannels[1].Map, static_cast<size_t>(corner.CpIdx), corner.PvIdx, corner.PolyIdx, uvChannels[1].Uvs.size());
							if (uIdx < uvChannels[1].Uvs.size())
								uv1 = uvChannels[1].Uvs[uIdx];
						}

						glm::vec4 col(1.0f);
						if (hasColorLayer)
						{
							const size_t cIdx = ResolveLayerDirectIndex(
								colorMap, static_cast<size_t>(corner.CpIdx), corner.PvIdx, corner.PolyIdx, colorData.size());
							if (cIdx < colorData.size())
								col = colorData[cIdx];
						}

						ExpandedVertexKey key;
						key.ControlPointIdx = corner.CpIdx;
						key.Nx = ExpandedVertexKey::FloatBits(norm.x);
						key.Ny = ExpandedVertexKey::FloatBits(norm.y);
						key.Nz = ExpandedVertexKey::FloatBits(norm.z);
						key.U0 = ExpandedVertexKey::FloatBits(uv0.x);
						key.V0 = ExpandedVertexKey::FloatBits(uv0.y);
						key.U1 = ExpandedVertexKey::FloatBits(uv1.x);
						key.V1 = ExpandedVertexKey::FloatBits(uv1.y);
						key.Cr = ExpandedVertexKey::FloatBits(col.r);
						key.Cg = ExpandedVertexKey::FloatBits(col.g);
						key.Cb = ExpandedVertexKey::FloatBits(col.b);
						key.Ca = ExpandedVertexKey::FloatBits(col.a);

						uint32_t outVertIdx = 0u;
						const auto dupIt = localDedup.find(key);
						if (dupIt != localDedup.end())
						{
							outVertIdx = dupIt->second;
						}
						else
						{
							outVertIdx = static_cast<uint32_t>(outModel.Vertices.size());
							localDedup.emplace(key, outVertIdx);
							localVertexToControlPoint.push_back(corner.CpIdx);

							WModelVertex vert;
							vert.Position = controlPoints[static_cast<size_t>(corner.CpIdx)];
							vert.Normal = norm;
							vert.TexCoord = uv0;
							outModel.Vertices.push_back(vert);
							outModel.TexCoords1.push_back(uv1);
							outModel.Colors.push_back(col);
						}

						outModel.Indices.push_back(outVertIdx);
						const glm::vec3& pos = outModel.Vertices[outVertIdx].Position;
						sMin = glm::min(sMin, pos);
						sMax = glm::max(sMax, pos);
					}

					submesh.IndexCount = static_cast<uint32_t>(outModel.Indices.size()) - submesh.IndexOffset;
					submesh.Bounds = { sMin, sMax };
					outModel.Submeshes.push_back(submesh);
				}

				const uint32_t meshVertexEnd = static_cast<uint32_t>(outModel.Vertices.size());
				if (!hasNormals)
				{
					const uint32_t firstIndex = outModel.Submeshes[meshRange.FirstSubmesh].IndexOffset;
					for (size_t idx = firstIndex; idx + 2u < outModel.Indices.size(); idx += 3u)
					{
						const uint32_t idx0 = outModel.Indices[idx];
						const uint32_t idx1 = outModel.Indices[idx + 1u];
						const uint32_t idx2 = outModel.Indices[idx + 2u];
						const glm::vec3 faceN = glm::cross(
							outModel.Vertices[idx1].Position - outModel.Vertices[idx0].Position,
							outModel.Vertices[idx2].Position - outModel.Vertices[idx0].Position);
						outModel.Vertices[idx0].Normal += faceN;
						outModel.Vertices[idx1].Normal += faceN;
						outModel.Vertices[idx2].Normal += faceN;
					}
					for (uint32_t vertIdx = meshVertexBase; vertIdx < meshVertexEnd; ++vertIdx)
					{
						const float len = glm::length(outModel.Vertices[vertIdx].Normal);
						outModel.Vertices[vertIdx].Normal = (std::isfinite(len) && len > 1e-6f)
							? (outModel.Vertices[vertIdx].Normal / len) : glm::vec3(0.0f, 1.0f, 0.0f);
					}
				}

				meshRange.SubmeshCount = static_cast<uint32_t>(outModel.Submeshes.size()) - meshRange.FirstSubmesh;

				std::vector<std::vector<uint32_t>> cpToExpandedVerts(cpCount);
				for (size_t localV = 0; localV < localVertexToControlPoint.size(); ++localV)
				{
					const int32_t cpIdx = localVertexToControlPoint[localV];
					if (cpIdx >= 0 && static_cast<size_t>(cpIdx) < cpCount)
						cpToExpandedVerts[static_cast<size_t>(cpIdx)].push_back(meshVertexBase + static_cast<uint32_t>(localV));
				}

				int64_t skinDeformerId = 0;
				std::vector<int64_t> blendShapeIds;
				if (const auto geomChildIt = scene.ChildrenOf.find(mb.GeometryId); geomChildIt != scene.ChildrenOf.end())
				{
					for (const FbxConnection& conn : geomChildIt->second)
					{
						const auto defIt = scene.ObjectsById.find(conn.ChildId);
						if (defIt == scene.ObjectsById.end() || defIt->second.Tag != "Deformer")
							continue;
						if (defIt->second.SubType == "Skin" && skinDeformerId == 0)
							skinDeformerId = conn.ChildId;
						else if (defIt->second.SubType == "BlendShape")
							blendShapeIds.push_back(conn.ChildId);
					}
				}

				if (skinDeformerId != 0 && settings.ImportSkins)
				{
					struct ClusterSource
					{
						int32_t JointNodeIdx = -1;
						const FbxNode* ClusterNode = nullptr;
						bool HasTransform = false;
						bool HasTransformLink = false;
						glm::mat4 TransformFbx { 1.0f };
						glm::mat4 TransformLinkFbx { 1.0f };
					};
					std::vector<ClusterSource> clusterSources;
					std::unordered_map<int32_t, size_t> nodeIdxToClusterPos;

					if (const auto skinChildIt = scene.ChildrenOf.find(skinDeformerId); skinChildIt != scene.ChildrenOf.end())
					{
						for (const FbxConnection& conn : skinChildIt->second)
						{
							const auto clIt = scene.ObjectsById.find(conn.ChildId);
							if (clIt == scene.ObjectsById.end() || clIt->second.Tag != "Deformer" || clIt->second.SubType != "Cluster")
								continue;

							int32_t boneNodeIdx = -1;
							if (const auto clChildIt = scene.ChildrenOf.find(conn.ChildId); clChildIt != scene.ChildrenOf.end())
							{
								for (const FbxConnection& boneConn : clChildIt->second)
								{
									const auto matIt = modelIdToNodeIdx.find(boneConn.ChildId);
									if (matIt != modelIdToNodeIdx.end())
									{
										boneNodeIdx = matIt->second;
										break;
									}
								}
							}
							if (boneNodeIdx < 0)
							{
								Warn(outWarnings, "FBX cluster '" + clIt->second.Name + "' has no linked bone Model node; skipped");
								continue;
							}

							ClusterSource cs;
							cs.JointNodeIdx = boneNodeIdx;
							cs.ClusterNode = clIt->second.Node;

							if (const FbxNode* trNode = cs.ClusterNode->FindChild("Transform"))
							{
								std::vector<double> m16;
								if (ExtractDoubleArray(*trNode, m16) && m16.size() >= 16u)
								{
									float f16[16];
									for (size_t kIdx = 0; kIdx < 16u; ++kIdx) f16[kIdx] = static_cast<float>(m16[kIdx]);
									const glm::mat4 mat = glm::make_mat4(f16);
									if (IsFiniteMat4(mat))
									{
										cs.TransformFbx = mat;
										cs.HasTransform = true;
									}
								}
							}
							if (const FbxNode* tlNode = cs.ClusterNode->FindChild("TransformLink"))
							{
								std::vector<double> m16;
								if (ExtractDoubleArray(*tlNode, m16) && m16.size() >= 16u)
								{
									float f16[16];
									for (size_t kIdx = 0; kIdx < 16u; ++kIdx) f16[kIdx] = static_cast<float>(m16[kIdx]);
									const glm::mat4 mat = glm::make_mat4(f16);
									if (IsFiniteMat4(mat))
									{
										cs.TransformLinkFbx = mat;
										cs.HasTransformLink = true;
									}
								}
							}

							if (nodeIdxToClusterPos.find(boneNodeIdx) == nodeIdxToClusterPos.end())
							{
								nodeIdxToClusterPos[boneNodeIdx] = clusterSources.size();
								clusterSources.push_back(std::move(cs));
							}
						}
					}

					if (!clusterSources.empty())
					{
						std::unordered_set<int32_t> jointNodeSet;
						for (const ClusterSource& cs : clusterSources)
							jointNodeSet.insert(cs.JointNodeIdx);

						std::vector<int32_t> initialJoints(jointNodeSet.begin(), jointNodeSet.end());
						for (int32_t jointNode : initialJoints)
						{
							std::vector<int32_t> chain;
							int32_t cur = modelBuilds[static_cast<size_t>(jointNode)].ParentNodeIdx;
							while (cur >= 0 && static_cast<size_t>(cur) < modelBuilds.size())
							{
								if (jointNodeSet.count(cur))
								{
									for (int32_t bridge : chain)
										jointNodeSet.insert(bridge);
									break;
								}
								chain.push_back(cur);
								cur = modelBuilds[static_cast<size_t>(cur)].ParentNodeIdx;
							}
						}

						std::vector<int32_t> sortedJointNodes;
						sortedJointNodes.reserve(jointNodeSet.size());
						std::vector<uint8_t> added(modelBuilds.size(), 0u);
						std::function<void(int32_t)> addTopo = [&](int32_t nodeIndex)
						{
							if (nodeIndex < 0 || static_cast<size_t>(nodeIndex) >= modelBuilds.size()
								|| added[static_cast<size_t>(nodeIndex)])
							{
								return;
							}
							const int32_t parentNodeIndex = modelBuilds[static_cast<size_t>(nodeIndex)].ParentNodeIdx;
							if (parentNodeIndex >= 0 && jointNodeSet.count(parentNodeIndex))
								addTopo(parentNodeIndex);
							added[static_cast<size_t>(nodeIndex)] = 1u;
							sortedJointNodes.push_back(nodeIndex);
						};
						for (size_t idx = 0; idx < modelBuilds.size(); ++idx)
							if (jointNodeSet.count(static_cast<int32_t>(idx)))
								addTopo(static_cast<int32_t>(idx));

						if (sortedJointNodes.size() > WModelIO::kMaxJointsPerSkin)
						{
							return fail("FBX import failed: skin on '" + mb.Name + "' has "
								+ std::to_string(sortedJointNodes.size()) + " joints, exceeding limit "
								+ std::to_string(WModelIO::kMaxJointsPerSkin));
						}

						WModelSkin skin;
						skin.Name = scene.ObjectsById[skinDeformerId].Name.empty()
							? (mb.Name + "_Skin") : scene.ObjectsById[skinDeformerId].Name;
						const size_t jCount = sortedJointNodes.size();
						skin.JointNames.resize(jCount);
						skin.JointNodes.resize(jCount);
						skin.JointParents.assign(jCount, -1);
						skin.InverseBindMatrices.assign(jCount, glm::mat4(1.0f));
						skin.BindTranslations.resize(jCount);
						skin.BindRotations.resize(jCount);
						skin.BindScales.resize(jCount);

						std::unordered_map<int32_t, int32_t> nodeToSkinJoint;
						for (size_t jIdx = 0; jIdx < jCount; ++jIdx)
							nodeToSkinJoint[sortedJointNodes[jIdx]] = static_cast<int32_t>(jIdx);

						for (size_t jIdx = 0; jIdx < jCount; ++jIdx)
						{
							const int32_t jointNode = sortedJointNodes[jIdx];
							skin.JointNodes[jIdx] = static_cast<uint32_t>(jointNode);
							skin.JointNames[jIdx] = outModel.Nodes[static_cast<size_t>(jointNode)].Name.empty()
								? ("joint_" + std::to_string(jIdx)) : outModel.Nodes[static_cast<size_t>(jointNode)].Name;

							int32_t curParent = modelBuilds[static_cast<size_t>(jointNode)].ParentNodeIdx;
							while (curParent >= 0)
							{
								const auto jpIt = nodeToSkinJoint.find(curParent);
								if (jpIt != nodeToSkinJoint.end())
								{
									skin.JointParents[jIdx] = jpIt->second;
									break;
								}
								curParent = modelBuilds[static_cast<size_t>(curParent)].ParentNodeIdx;
							}

							skin.BindTranslations[jIdx] = outModel.Nodes[static_cast<size_t>(jointNode)].Translation;
							skin.BindRotations[jIdx] = outModel.Nodes[static_cast<size_t>(jointNode)].Rotation;
							skin.BindScales[jIdx] = outModel.Nodes[static_cast<size_t>(jointNode)].Scale;

							glm::mat4 meshWorldFbx = mb.FbxWorldMat;
							glm::mat4 jointWorldFbx = modelBuilds[static_cast<size_t>(jointNode)].FbxWorldMat;
							if (const auto clPosIt = nodeIdxToClusterPos.find(jointNode); clPosIt != nodeIdxToClusterPos.end())
							{
								const ClusterSource& cs = clusterSources[clPosIt->second];
								if (cs.HasTransform)
									meshWorldFbx = cs.TransformFbx;
								if (cs.HasTransformLink)
									jointWorldFbx = cs.TransformLinkFbx;
							}

							glm::mat4 invBindFbx(1.0f);
							if (std::fabs(glm::determinant(jointWorldFbx)) > 1e-12f)
								invBindFbx = glm::inverse(jointWorldFbx) * meshWorldFbx;
							const glm::mat4 invBindWe = axisRot * worldScaleMat * invBindFbx * worldInvScaleMat * axisRotInv;
							skin.InverseBindMatrices[jIdx] = IsFiniteMat4(invBindWe) ? invBindWe : glm::mat4(1.0f);
						}

						std::vector<std::vector<ControlPointInfluence>> cpInfluences(cpCount);
						for (const ClusterSource& cs : clusterSources)
						{
							const auto sjIt = nodeToSkinJoint.find(cs.JointNodeIdx);
							if (sjIt == nodeToSkinJoint.end() || !cs.ClusterNode)
								continue;
							const int32_t skinJointIdx = sjIt->second;
							const FbxNode* idxNode = cs.ClusterNode->FindChild("Indexes");
							const FbxNode* wgtNode = cs.ClusterNode->FindChild("Weights");
							if (!idxNode || !wgtNode)
								continue;
							std::vector<int32_t> idxs;
							std::vector<double> wgts;
							if (!ExtractInt32Array(*idxNode, idxs) || !ExtractDoubleArray(*wgtNode, wgts))
								continue;
							const size_t pairCount = std::min(idxs.size(), wgts.size());
							for (size_t kIdx = 0; kIdx < pairCount; ++kIdx)
							{
								const int32_t cpIdx = idxs[kIdx];
								const float weight = static_cast<float>(wgts[kIdx]);
								if (cpIdx < 0 || static_cast<size_t>(cpIdx) >= cpCount || !std::isfinite(weight) || weight <= 0.0f)
									continue;
								auto& list = cpInfluences[static_cast<size_t>(cpIdx)];
								bool merged = false;
								for (auto& existing : list)
								{
									if (existing.JointIdx == skinJointIdx)
									{
										existing.Weight += weight;
										merged = true;
										break;
									}
								}
								if (!merged)
									list.push_back({ skinJointIdx, weight });
							}
						}

						std::vector<WModelSkinVertex> cpSkin0(cpCount);
						std::vector<WModelSkinVertex> cpSkin1(cpCount);
						bool meshUsesSkin8 = false;

						for (size_t cp = 0; cp < cpCount; ++cp)
						{
							auto& list = cpInfluences[cp];
							list.erase(std::remove_if(list.begin(), list.end(),
								[](const ControlPointInfluence& inf) { return !std::isfinite(inf.Weight) || inf.Weight <= 1e-6f; }),
								list.end());
							std::sort(list.begin(), list.end(),
								[](const ControlPointInfluence& lhs, const ControlPointInfluence& rhs)
								{
									if (lhs.Weight != rhs.Weight)
										return lhs.Weight > rhs.Weight;
									return lhs.JointIdx < rhs.JointIdx;
								});

							if (list.empty())
							{
								cpSkin0[cp].Joints = glm::vec4(0.0f);
								cpSkin0[cp].Weights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
								cpSkin1[cp] = WModelSkinVertex{};
								continue;
							}

							if (list.size() > 8u)
								list.resize(8u);
							if (list.size() > 4u)
								meshUsesSkin8 = true;

							double weightSum = 0.0;
							for (const ControlPointInfluence& inf : list)
								weightSum += static_cast<double>(inf.Weight);

							float normW[8] = { 0.0f };
							float normJ[8] = { 0.0f };
							if (weightSum > 1e-12)
							{
								float runningSum = 0.0f;
								for (size_t infIdx = 0; infIdx < list.size(); ++infIdx)
								{
									normJ[infIdx] = static_cast<float>(list[infIdx].JointIdx);
									normW[infIdx] = static_cast<float>(static_cast<double>(list[infIdx].Weight) / weightSum);
									runningSum += normW[infIdx];
								}
								normW[0] = std::max(0.0f, normW[0] + (1.0f - runningSum));
							}
							else
							{
								normW[0] = 1.0f;
							}

							cpSkin0[cp].Joints = glm::vec4(normJ[0], normJ[1], normJ[2], normJ[3]);
							cpSkin0[cp].Weights = glm::vec4(normW[0], normW[1], normW[2], normW[3]);
							cpSkin1[cp].Joints = glm::vec4(normJ[4], normJ[5], normJ[6], normJ[7]);
							cpSkin1[cp].Weights = glm::vec4(normW[4], normW[5], normW[6], normW[7]);
						}

						if (meshUsesSkin8)
							anySkin8 = true;

						outModel.SkinVertices.resize(meshVertexEnd, WModelSkinVertex{});
						if (anySkin8)
							outModel.SkinVertices1.resize(meshVertexEnd, WModelSkinVertex{});

						for (size_t localV = 0; localV < localVertexToControlPoint.size(); ++localV)
						{
							const int32_t cpIdx = localVertexToControlPoint[localV];
							if (cpIdx >= 0 && static_cast<size_t>(cpIdx) < cpCount)
							{
								const size_t outV = meshVertexBase + localV;
								outModel.SkinVertices[outV] = cpSkin0[static_cast<size_t>(cpIdx)];
								if (anySkin8)
									outModel.SkinVertices1[outV] = cpSkin1[static_cast<size_t>(cpIdx)];
							}
						}

						meshRange.SkinIndex = static_cast<int32_t>(outModel.Skins.size());
						outModel.Skins.push_back(std::move(skin));
					}
				}
				else if (skinDeformerId != 0 && !settings.ImportSkins)
				{
					Warn(outWarnings, "importSkins is disabled: skin deformer on '" + mb.Name + "' was skipped");
				}

				if (!outModel.SkinVertices.empty() && outModel.SkinVertices.size() < meshVertexEnd)
					outModel.SkinVertices.resize(meshVertexEnd, WModelSkinVertex{});
				if (anySkin8 && outModel.SkinVertices1.size() < meshVertexEnd)
					outModel.SkinVertices1.resize(meshVertexEnd, WModelSkinVertex{});

				for (int64_t bsId : blendShapeIds)
				{
					const auto bsChildIt = scene.ChildrenOf.find(bsId);
					if (bsChildIt == scene.ChildrenOf.end())
						continue;
					for (const FbxConnection& chanConn : bsChildIt->second)
					{
						const auto chObjIt = scene.ObjectsById.find(chanConn.ChildId);
						if (chObjIt == scene.ObjectsById.end()
							|| chObjIt->second.Tag != "Deformer"
							|| chObjIt->second.SubType != "BlendShapeChannel")
						{
							continue;
						}
						const FbxObjectEntry& chEntry = chObjIt->second;

						float defaultWeight = 0.0f;
						if (const FbxNode* dpNode = chEntry.Node->FindChild("DeformPercent"))
						{
							if (!dpNode->Properties.empty())
								defaultWeight = std::clamp(static_cast<float>(dpNode->Properties[0].AsDouble(0.0) * 0.01), 0.0f, 1.0f);
						}

						const auto shChildIt = scene.ChildrenOf.find(chEntry.Id);
						if (shChildIt == scene.ChildrenOf.end())
							continue;

						for (const FbxConnection& shConn : shChildIt->second)
						{
							const auto shObjIt = scene.ObjectsById.find(shConn.ChildId);
							if (shObjIt == scene.ObjectsById.end()
								|| shObjIt->second.Tag != "Geometry"
								|| shObjIt->second.SubType != "Shape")
							{
								continue;
							}

							if (outModel.MorphTargets.size() >= WModelIO::kMaxMorphTargets)
							{
								if (skippedMorphWarnCount[chEntry.Id]++ == 0)
								{
									Warn(outWarnings, "FBX morph target count exceeds limit ("
										+ std::to_string(WModelIO::kMaxMorphTargets) + "); extra shapes ignored");
								}
								continue;
							}

							const FbxNode& shapeNode = *shObjIt->second.Node;
							const FbxNode* idxNode = shapeNode.FindChild("Indexes");
							const FbxNode* posNode = shapeNode.FindChild("Vertices");
							if (!idxNode || !posNode)
								continue;

							std::vector<int32_t> shapeIndices;
							std::vector<double> shapeVerts;
							if (!ExtractInt32Array(*idxNode, shapeIndices) || !ExtractDoubleArray(*posNode, shapeVerts))
								continue;

							std::vector<double> shapeNorms;
							bool hasShapeNorms = false;
							if (const FbxNode* normNode = shapeNode.FindChild("Normals"))
								hasShapeNorms = ExtractDoubleArray(*normNode, shapeNorms) && shapeNorms.size() >= 3u;

							WModelMorphTarget mt;
							mt.Name = !chEntry.Name.empty() ? chEntry.Name
								: (!shObjIt->second.Name.empty() ? shObjIt->second.Name : ("Morph_" + std::to_string(outModel.MorphTargets.size())));
							mt.PositionDeltas.assign(meshVertexEnd, glm::vec3(0.0f));
							if (hasShapeNorms)
								mt.NormalDeltas.assign(meshVertexEnd, glm::vec3(0.0f));

							const size_t elemCount = std::min(shapeIndices.size(), shapeVerts.size() / 3u);
							for (size_t kIdx = 0; kIdx < elemCount; ++kIdx)
							{
								const int32_t cpIdx = shapeIndices[kIdx];
								if (cpIdx < 0 || static_cast<size_t>(cpIdx) >= cpCount)
									continue;
								const glm::vec3 rawDelta(
									static_cast<float>(shapeVerts[kIdx * 3u + 0u]),
									static_cast<float>(shapeVerts[kIdx * 3u + 1u]),
									static_cast<float>(shapeVerts[kIdx * 3u + 2u]));
								const glm::vec3 scaledDelta = axisRot3 * ((geoRotScale * rawDelta) * totalScale);

								glm::vec3 nDelta(0.0f);
								if (hasShapeNorms && (kIdx * 3u + 2u) < shapeNorms.size())
								{
									const glm::vec3 rn(
										static_cast<float>(shapeNorms[kIdx * 3u + 0u]),
										static_cast<float>(shapeNorms[kIdx * 3u + 1u]),
										static_cast<float>(shapeNorms[kIdx * 3u + 2u]));
									nDelta = axisRot3 * (geoNormalMat * rn);
								}

								if (IsFiniteVec3(scaledDelta))
								{
									for (uint32_t outVertIdx : cpToExpandedVerts[static_cast<size_t>(cpIdx)])
									{
										mt.PositionDeltas[outVertIdx] = scaledDelta;
										if (hasShapeNorms && IsFiniteVec3(nDelta))
											mt.NormalDeltas[outVertIdx] = nDelta;
									}
								}
							}

							const uint32_t globalMorphIdx = static_cast<uint32_t>(outModel.MorphTargets.size());
							outModel.MorphTargets.push_back(std::move(mt));
							outModel.DefaultMorphWeights.push_back(defaultWeight);
							blendChannelToMorphTarget[chEntry.Id].push_back({ static_cast<uint32_t>(nodeIdx), globalMorphIdx });
						}
					}
				}

				const uint32_t meshIdx = static_cast<uint32_t>(outModel.Meshes.size());
				outModel.Meshes.push_back(meshRange);
				outModel.Nodes[nodeIdx].MeshIndex = static_cast<int32_t>(meshIdx);
			}
			if (outModel.Vertices.empty() || outModel.Indices.empty())
				return fail("FBX import failed: no triangulated mesh geometry found");

			if (meshesMissingNormals > 0u)
				Warn(outWarnings, std::to_string(meshesMissingNormals) + " mesh(es) had no normals; face normals were generated");

			if (settings.ExportMaterials && !parsedMaterials.empty())
			{
				outModel.MaterialSlots.reserve(parsedMaterials.size());
				for (const ParsedMaterialOutput& matOut : parsedMaterials)
					outModel.MaterialSlots.push_back(matOut.Desc.Name);
			}
			else
			{
				outModel.MaterialSlots.clear();
				for (WModelSubmesh& sub : outModel.Submeshes)
					sub.MaterialSlot = -1;
			}

			const size_t totalVerts = outModel.Vertices.size();
			if (anyUv1)
			{
				outModel.HasUv1 = true;
				outModel.TexCoords1.resize(totalVerts, glm::vec2(0.0f));
			}
			else
			{
				outModel.HasUv1 = false;
				outModel.TexCoords1.clear();
			}

			if (anyColors)
			{
				outModel.HasColors = true;
				outModel.Colors.resize(totalVerts, glm::vec4(1.0f));
			}
			else
			{
				outModel.HasColors = false;
				outModel.Colors.clear();
			}

			if (!outModel.SkinVertices.empty())
			{
				outModel.VertexLayoutId = WModelIO::kVertexLayoutSkinned;
				outModel.SkinVertices.resize(totalVerts, WModelSkinVertex{});
				if (anySkin8)
				{
					outModel.HasSkin8 = true;
					outModel.SkinVertices1.resize(totalVerts, WModelSkinVertex{});
				}
				else
				{
					outModel.HasSkin8 = false;
					outModel.SkinVertices1.clear();
				}
			}
			else
			{
				outModel.VertexLayoutId = WModelIO::kVertexLayoutStandard;
				outModel.HasSkin8 = false;
				outModel.SkinVertices1.clear();
			}

			for (WModelMorphTarget& mt : outModel.MorphTargets)
			{
				if (!mt.PositionDeltas.empty())
					mt.PositionDeltas.resize(totalVerts, glm::vec3(0.0f));
				if (!mt.NormalDeltas.empty())
					mt.NormalDeltas.resize(totalVerts, glm::vec3(0.0f));
				if (!mt.TangentDeltas.empty())
					mt.TangentDeltas.resize(totalVerts, glm::vec3(0.0f));
			}

			{
				glm::vec3 minB(std::numeric_limits<float>::max());
				glm::vec3 maxB(std::numeric_limits<float>::lowest());
				for (const WModelVertex& vert : outModel.Vertices)
				{
					minB = glm::min(minB, vert.Position);
					maxB = glm::max(maxB, vert.Position);
				}
				outModel.Bounds = { minB, maxB };
			}
			WModelIO::ComputeTangents(outModel);

			if (settings.ImportAnimations)
			{
				const float sampleRate = (std::isfinite(settings.AnimationSampleRate) && settings.AnimationSampleRate > 0.0f)
					? settings.AnimationSampleRate : 30.0f;

				std::vector<int64_t> animStacks;
				for (int64_t objId : scene.OrderedObjectIds)
					if (scene.ObjectsById[objId].Tag == "AnimationStack")
						animStacks.push_back(objId);

				struct CurveNodeGroup
				{
					FbxScalarCurve X;
					FbxScalarCurve Y;
					FbxScalarCurve Z;
					float DefaultX = 0.0f;
					float DefaultY = 0.0f;
					float DefaultZ = 0.0f;
					float MaxTime = 0.0f;
				};

				const auto readCurveNode = [&](int64_t curveNodeId, const glm::vec3& nodeDefault, CurveNodeGroup& outGroup)
				{
					outGroup.DefaultX = nodeDefault.x;
					outGroup.DefaultY = nodeDefault.y;
					outGroup.DefaultZ = nodeDefault.z;
					if (const auto cnIt = scene.ObjectsById.find(curveNodeId); cnIt != scene.ObjectsById.end() && cnIt->second.Node)
					{
						std::unordered_map<std::string, FbxPropertyEntry> cnProps;
						CollectPropertiesTable(*cnIt->second.Node, cnProps);
						double dx = 0.0, dy = 0.0, dz = 0.0;
						if (TryGetPropDouble(cnProps, "d|X", dx)) outGroup.DefaultX = static_cast<float>(dx);
						if (TryGetPropDouble(cnProps, "d|Y", dy)) outGroup.DefaultY = static_cast<float>(dy);
						if (TryGetPropDouble(cnProps, "d|Z", dz)) outGroup.DefaultZ = static_cast<float>(dz);
						double dp = 0.0;
						if (TryGetPropDouble(cnProps, "d|DeformPercent", dp)) outGroup.DefaultX = static_cast<float>(dp);
					}
					if (const auto childIt = scene.ChildrenOf.find(curveNodeId); childIt != scene.ChildrenOf.end())
					{
						for (const FbxConnection& conn : childIt->second)
						{
							const auto curveIt = scene.ObjectsById.find(conn.ChildId);
							if (curveIt == scene.ObjectsById.end() || curveIt->second.Tag != "AnimationCurve" || !curveIt->second.Node)
								continue;
							FbxScalarCurve curve;
							if (!ReadAnimCurve(*curveIt->second.Node, curve))
								continue;
							const float cMax = curve.Times.empty() ? 0.0f : curve.Times.back();
							outGroup.MaxTime = std::max(outGroup.MaxTime, cMax);

							if (conn.PropertyName == "d|X" || conn.PropertyName == "X" || conn.PropertyName == "d|DeformPercent")
								outGroup.X = std::move(curve);
							else if (conn.PropertyName == "d|Y" || conn.PropertyName == "Y")
								outGroup.Y = std::move(curve);
							else if (conn.PropertyName == "d|Z" || conn.PropertyName == "Z")
								outGroup.Z = std::move(curve);
							else if (outGroup.X.Empty())
								outGroup.X = std::move(curve);
						}
					}
				};

				const auto bakeLayerList = [&](const std::string& stackName, float stackStopSec, const std::vector<int64_t>& layerIds)
				{
					struct NodeAnimChannels
					{
						bool HasT = false;
						bool HasR = false;
						bool HasS = false;
						CurveNodeGroup T;
						CurveNodeGroup R;
						CurveNodeGroup S;
					};
					std::map<uint32_t, NodeAnimChannels> perNodeAnims;
					std::map<int64_t, CurveNodeGroup> perMorphChannelAnims;
					float duration = std::max(0.0f, stackStopSec);

					for (int64_t layerId : layerIds)
					{
						const auto layerChildIt = scene.ChildrenOf.find(layerId);
						if (layerChildIt == scene.ChildrenOf.end())
							continue;
						for (const FbxConnection& cnConn : layerChildIt->second)
						{
							const auto cnIt = scene.ObjectsById.find(cnConn.ChildId);
							if (cnIt == scene.ObjectsById.end() || cnIt->second.Tag != "AnimationCurveNode")
								continue;

							const auto parIt = scene.ParentsOf.find(cnConn.ChildId);
							if (parIt == scene.ParentsOf.end())
								continue;
							for (const FbxConnection& targetConn : parIt->second)
							{
								if (targetConn.ParentId == layerId)
									continue;
								const auto targetObjIt = scene.ObjectsById.find(targetConn.ParentId);
								if (targetObjIt == scene.ObjectsById.end())
									continue;

								if (targetObjIt->second.Tag == "Model")
								{
									const auto nodeIt = modelIdToNodeIdx.find(targetConn.ParentId);
									if (nodeIt == modelIdToNodeIdx.end())
										continue;
									const uint32_t nIdx = static_cast<uint32_t>(nodeIt->second);
									const FbxTransformProps& tp = modelBuilds[nIdx].TransformProps;

									if (targetConn.PropertyName == "Lcl Translation")
									{
										NodeAnimChannels& ch = perNodeAnims[nIdx];
										ch.HasT = true;
										readCurveNode(cnConn.ChildId, tp.LclTranslation, ch.T);
										duration = std::max(duration, ch.T.MaxTime);
									}
									else if (targetConn.PropertyName == "Lcl Rotation")
									{
										NodeAnimChannels& ch = perNodeAnims[nIdx];
										ch.HasR = true;
										readCurveNode(cnConn.ChildId, tp.LclRotationDeg, ch.R);
										duration = std::max(duration, ch.R.MaxTime);
									}
									else if (targetConn.PropertyName == "Lcl Scaling")
									{
										NodeAnimChannels& ch = perNodeAnims[nIdx];
										ch.HasS = true;
										readCurveNode(cnConn.ChildId, tp.LclScaling, ch.S);
										duration = std::max(duration, ch.S.MaxTime);
									}
								}
								else if (targetObjIt->second.Tag == "Deformer"
									&& targetObjIt->second.SubType == "BlendShapeChannel"
									&& targetConn.PropertyName == "DeformPercent")
								{
									CurveNodeGroup& morphGrp = perMorphChannelAnims[targetConn.ParentId];
									readCurveNode(cnConn.ChildId, glm::vec3(0.0f), morphGrp);
									duration = std::max(duration, morphGrp.MaxTime);
								}
							}
						}
					}

					if (perNodeAnims.empty() && perMorphChannelAnims.empty())
						return;

					const uint32_t rawSampleCount = (duration > 1e-6f)
						? (static_cast<uint32_t>(std::ceil(duration * sampleRate)) + 1u)
						: 1u;
					const uint32_t sampleCount = std::clamp(rawSampleCount, 1u, 360000u);

					WModelAnimation anim;
					anim.Name = stackName.empty() ? ("Animation_" + std::to_string(outModel.Animations.size())) : stackName;
					anim.Duration = duration;

					for (const auto& [nIdx, na] : perNodeAnims)
					{
						const FbxTransformProps& tp = modelBuilds[nIdx].TransformProps;
						const bool isRoot = (outModel.Nodes[nIdx].Parent == -1);
						const bool hasPivots = tp.HasPivotsOrOffsets();

						WModelAnimationChannel chT, chR, chS;
						chT.TargetNode = nIdx; chT.Path = WModelIO::WModelAnimationPath::Translation;
						chR.TargetNode = nIdx; chR.Path = WModelIO::WModelAnimationPath::Rotation;
						chS.TargetNode = nIdx; chS.Path = WModelIO::WModelAnimationPath::Scale;

						if (na.HasT) chT.Keys.reserve(sampleCount);
						if (na.HasR || (hasPivots && (na.HasT || na.HasS))) chR.Keys.reserve(sampleCount);
						if (na.HasS) chS.Keys.reserve(sampleCount);

						glm::quat prevQ(1.0f, 0.0f, 0.0f, 0.0f);
						bool hasPrevQ = false;

						for (uint32_t sIdx = 0; sIdx < sampleCount; ++sIdx)
						{
							const float sampleTime = (sampleCount > 1u && sIdx + 1u == sampleCount)
								? duration
								: std::min(static_cast<float>(sIdx) / sampleRate, duration);

							const glm::vec3 rawT = na.HasT ? glm::vec3(
								na.T.X.Evaluate(sampleTime, na.T.DefaultX),
								na.T.Y.Evaluate(sampleTime, na.T.DefaultY),
								na.T.Z.Evaluate(sampleTime, na.T.DefaultZ)) : tp.LclTranslation;

							const glm::vec3 rawR = na.HasR ? glm::vec3(
								na.R.X.Evaluate(sampleTime, na.R.DefaultX),
								na.R.Y.Evaluate(sampleTime, na.R.DefaultY),
								na.R.Z.Evaluate(sampleTime, na.R.DefaultZ)) : tp.LclRotationDeg;

							const glm::vec3 rawS = na.HasS ? glm::vec3(
								na.S.X.Evaluate(sampleTime, na.S.DefaultX),
								na.S.Y.Evaluate(sampleTime, na.S.DefaultY),
								na.S.Z.Evaluate(sampleTime, na.S.DefaultZ)) : tp.LclScaling;

							glm::vec3 evalT(0.0f), evalS(1.0f);
							glm::quat evalR(1.0f, 0.0f, 0.0f, 0.0f);
							tp.EvaluateLocalTrs(rawT, rawR, rawS, evalT, evalR, evalS);

							(void)isRoot;
							evalT = axisRot3 * (evalT * totalScale);
							evalR = SafeNormalizeQuat(axisQuat * evalR * glm::conjugate(axisQuat));
							evalS = TransformAbsAxisScale(axisRot3, evalS);

							if (hasPrevQ && glm::dot(evalR, prevQ) < 0.0f)
								evalR = -evalR;
							prevQ = evalR;
							hasPrevQ = true;

							if (na.HasT || (hasPivots && (na.HasR || na.HasS)))
								chT.Keys.push_back({ sampleTime, glm::vec4(evalT.x, evalT.y, evalT.z, 0.0f) });
							if (na.HasR || (hasPivots && (na.HasT || na.HasS)))
								chR.Keys.push_back({ sampleTime, glm::vec4(evalR.x, evalR.y, evalR.z, evalR.w) });
							if (na.HasS || (hasPivots && (na.HasT || na.HasR)))
								chS.Keys.push_back({ sampleTime, glm::vec4(evalS.x, evalS.y, evalS.z, 0.0f) });
						}

						if (!chT.Keys.empty()) anim.Channels.push_back(std::move(chT));
						if (!chR.Keys.empty()) anim.Channels.push_back(std::move(chR));
						if (!chS.Keys.empty()) anim.Channels.push_back(std::move(chS));
					}

					if (!perMorphChannelAnims.empty() && !outModel.MorphTargets.empty())
					{
						const uint32_t morphCount = static_cast<uint32_t>(
							std::min<size_t>(outModel.MorphTargets.size(), WModelIO::kMaxMorphTargets));
						std::map<uint32_t, std::vector<std::pair<uint32_t, const CurveNodeGroup*>>> nodeMorphCurves;
						for (const auto& [bsChanId, curveGrp] : perMorphChannelAnims)
						{
							const auto bindIt = blendChannelToMorphTarget.find(bsChanId);
							if (bindIt == blendChannelToMorphTarget.end())
								continue;
							for (const MorphAnimTargetBinding& binding : bindIt->second)
							{
								if (binding.GlobalMorphIndex < morphCount)
									nodeMorphCurves[binding.MeshNodeIndex].emplace_back(binding.GlobalMorphIndex, &curveGrp);
							}
						}

						for (const auto& [meshNodeIdx, morphList] : nodeMorphCurves)
						{
							WModelMorphAnimationChannel mc;
							mc.TargetNode = meshNodeIdx;
							mc.TargetCount = morphCount;
							mc.Times.resize(sampleCount, 0.0f);
							mc.Weights.resize(static_cast<size_t>(sampleCount) * morphCount, 0.0f);

							for (uint32_t sIdx = 0; sIdx < sampleCount; ++sIdx)
							{
								const float sampleTime = (sampleCount > 1u && sIdx + 1u == sampleCount)
									? duration
									: std::min(static_cast<float>(sIdx) / sampleRate, duration);
								mc.Times[sIdx] = sampleTime;
								for (uint32_t morphIdx = 0; morphIdx < morphCount; ++morphIdx)
								{
									const float defW = morphIdx < outModel.DefaultMorphWeights.size()
										? outModel.DefaultMorphWeights[morphIdx] : 0.0f;
									mc.Weights[static_cast<size_t>(sIdx) * morphCount + morphIdx] = defW;
								}
								for (const auto& [globalIdx, grp] : morphList)
								{
									const float valPct = grp->X.Evaluate(sampleTime, grp->DefaultX);
									mc.Weights[static_cast<size_t>(sIdx) * morphCount + globalIdx] =
										std::clamp(valPct * 0.01f, 0.0f, 1.0f);
								}
							}
							anim.MorphChannels.push_back(std::move(mc));
						}
					}

					outModel.Animations.push_back(std::move(anim));
				};

				for (int64_t stackId : animStacks)
				{
					const FbxObjectEntry& stackObj = scene.ObjectsById[stackId];
					double stackDur = 0.0;
					if (stackObj.Node)
					{
						std::unordered_map<std::string, FbxPropertyEntry> stProps;
						CollectPropertiesTable(*stackObj.Node, stProps);
						int64_t localStart = 0, localStop = 0;
						if (TryGetPropInt(stProps, "LocalStop", localStop))
						{
							TryGetPropInt(stProps, "LocalStart", localStart);
							if (localStop > localStart)
								stackDur = static_cast<double>(localStop - localStart) / kFbxTimePerSecond;
						}
					}
					std::vector<int64_t> layers;
					if (const auto childIt = scene.ChildrenOf.find(stackId); childIt != scene.ChildrenOf.end())
					{
						for (const FbxConnection& conn : childIt->second)
						{
							const auto layerIt = scene.ObjectsById.find(conn.ChildId);
							if (layerIt != scene.ObjectsById.end() && layerIt->second.Tag == "AnimationLayer")
								layers.push_back(conn.ChildId);
						}
					}
					if (!layers.empty())
						bakeLayerList(stackObj.Name, static_cast<float>(stackDur), layers);
				}

				if (animStacks.empty())
				{
					std::vector<int64_t> orphanLayers;
					for (int64_t objId : scene.OrderedObjectIds)
						if (scene.ObjectsById[objId].Tag == "AnimationLayer")
							orphanLayers.push_back(objId);
					if (!orphanLayers.empty())
						bakeLayerList("Take 001", 0.0f, orphanLayers);
				}
			}

			outModel.Meta.Valid = true;
			outModel.Meta.SourceFingerprint = sourceFingerprint;
			outModel.Meta.ImporterVersion = 1u;
			outModel.Meta.SettingsHash = ModelImportSettings::Hash(settings);
			outModel.Meta.UpAxis = (settings.UpAxis <= 1u) ? settings.UpAxis : 0u;
			outModel.Meta.Scale = userScale;
			outModel.Meta.HasSettings = true;
			outModel.Meta.Settings = settings;
			outModel.Meta.Settings.UpAxis = outModel.Meta.UpAxis;
			outModel.Meta.Settings.Scale = userScale;
			if (!std::isfinite(outModel.Meta.Settings.AnimationSampleRate)
				|| outModel.Meta.Settings.AnimationSampleRate <= 0.0f)
			{
				outModel.Meta.Settings.AnimationSampleRate = 30.0f;
			}
			outModel.Meta.Identity = AssetId{ Fnv1a64AssetIdentity("fbx_memory_model") };

			if (outMaterials)
				*outMaterials = std::move(parsedMaterials);

			if (outSkeleton || outClips)
			{
				WSkeletonData tmpSkel;
				std::vector<WAnimationClipData> tmpClips;
				if (!outModel.Skins.empty())
				{
					std::string extractErr;
					if (!WSkeletonIO::ExtractSkeletonAndClips(outModel, tmpSkel, tmpClips, &extractErr))
					{
						Warn(outWarnings, "Skeleton/clip extraction failed: " + extractErr);
					}
					else
					{
						for (WAnimationClipData& clip : tmpClips)
							clip.SampleRate = outModel.Meta.Settings.AnimationSampleRate;
					}
				}
				else if (!outModel.Animations.empty())
				{
					for (const WModelAnimation& anim : outModel.Animations)
					{
						WAnimationClipData clip;
						clip.Identity = GenerateAssetId();
						clip.Name = anim.Name;
						clip.Duration = anim.Duration;
						clip.SampleRate = outModel.Meta.Settings.AnimationSampleRate;
						clip.Loop = true;
						for (const WModelAnimationChannel& ch : anim.Channels)
						{
							if (ch.TargetNode >= outModel.Nodes.size())
								continue;
							const std::string& boneName = outModel.Nodes[ch.TargetNode].Name;
							if (boneName.empty())
								continue;
							AnimationChannel* dst = nullptr;
							for (AnimationChannel& existing : clip.Channels)
							{
								if (existing.BoneNameStr == boneName)
								{
									dst = &existing;
									break;
								}
							}
							if (!dst)
							{
								clip.Channels.emplace_back();
								dst = &clip.Channels.back();
								dst->BoneNameStr = boneName;
								dst->BoneName = StringPool::Get().InternName(boneName);
							}
							if (ch.Path == WModelIO::WModelAnimationPath::Translation)
							{
								for (const WModelAnimationKey& key : ch.Keys)
									dst->PositionKeys.push_back({ key.Time, glm::vec3(key.Value) });
							}
							else if (ch.Path == WModelIO::WModelAnimationPath::Rotation)
							{
								for (const WModelAnimationKey& key : ch.Keys)
									dst->RotationKeys.push_back({ key.Time, glm::quat(key.Value.w, key.Value.x, key.Value.y, key.Value.z) });
							}
							else if (ch.Path == WModelIO::WModelAnimationPath::Scale)
							{
								for (const WModelAnimationKey& key : ch.Keys)
									dst->ScaleKeys.push_back({ key.Time, glm::vec3(key.Value) });
							}
						}
						if (!clip.Channels.empty())
							tmpClips.push_back(std::move(clip));
					}
				}

				if (outSkeleton) *outSkeleton = std::move(tmpSkel);
				if (outClips) *outClips = std::move(tmpClips);
			}

			if (outError)
				outError->clear();
			return true;
		}
		std::string NormalizeDestinationDir(const std::string& destinationLogicalDir,
			const std::filesystem::path& sourceAbs, const std::filesystem::path& outputRootAbs)
		{
			std::string dir = destinationLogicalDir;
			std::replace(dir.begin(), dir.end(), '\\', '/');
			while (!dir.empty() && dir.front() == '/')
				dir.erase(dir.begin());
			if (dir == ".")
				return std::string();
			if (!dir.empty())
			{
				if (dir.size() >= 7u && dir.compare(dir.size() - 7u, 7u, ".wmodel") == 0)
				{
					const size_t slash = dir.find_last_of('/');
					dir = (slash == std::string::npos) ? std::string() : dir.substr(0, slash + 1u);
				}
				if (!dir.empty() && dir.back() != '/')
					dir.push_back('/');
				return dir;
			}

			std::error_code relEc;
			const std::filesystem::path rel = std::filesystem::relative(sourceAbs, outputRootAbs, relEc);
			if (!relEc && !rel.empty() && !rel.is_absolute())
			{
				const std::string relStr = rel.generic_string();
				if (relStr.rfind("..", 0) != 0)
				{
					std::string parentStr = rel.parent_path().generic_string();
					if (parentStr.empty() || parentStr == ".")
						return std::string();
					if (parentStr.back() != '/')
						parentStr.push_back('/');
					return parentStr;
				}
			}
			return std::string();
		}
	}

	bool FbxImporter::ParseMemoryToModelData(
		const uint8_t* bytes,
		size_t size,
		const ModelImportSettings& settings,
		WModelData& outModel,
		WSkeletonData* outSkeleton,
		std::vector<WAnimationClipData>* outClips,
		std::vector<std::string>* outWarnings,
		std::string* outError)
	{
		return ParseFbxBytesInternal(bytes, size, settings, outModel, nullptr, nullptr,
			outSkeleton, outClips, outWarnings, outError);
	}

	bool FbxImporter::ImportFileWithSettings(
		const std::string& sourcePath,
		const std::string& outputRoot,
		const ModelImportSettings& settings,
		FbxImportResult* result,
		std::string* error,
		const std::string& destinationLogicalDir)
	{
		if (result)
			*result = FbxImportResult{};
		const auto fail = [&](const std::string& msg) -> bool
		{
			if (error) *error = msg;
			return false;
		};

		if (sourcePath.empty())
			return fail("FBX import failed: sourcePath is empty");
		if (outputRoot.empty())
			return fail("FBX import failed: outputRoot is empty");

		std::ifstream stream(sourcePath, std::ios::binary | std::ios::ate);
		if (!stream.is_open())
			return fail("FBX import failed: cannot open '" + sourcePath + "'");
		const std::streamoff fileSize = stream.tellg();
		if (fileSize <= 0)
			return fail("FBX import failed: source file is empty '" + sourcePath + "'");
		stream.seekg(0, std::ios::beg);
		std::vector<uint8_t> sourceBytes(static_cast<size_t>(fileSize));
		if (!stream.read(reinterpret_cast<char*>(sourceBytes.data()), fileSize))
			return fail("FBX import failed: cannot read '" + sourcePath + "'");

		std::error_code ec;
		const std::filesystem::path srcFs = std::filesystem::absolute(std::filesystem::path(sourcePath), ec);
		const std::filesystem::path rootFs = std::filesystem::absolute(std::filesystem::path(outputRoot), ec);
		const std::filesystem::path srcDir = srcFs.parent_path();

		const std::string modelDir = NormalizeDestinationDir(destinationLogicalDir, srcFs, rootFs);
		const std::string modelStem = SanitizeFileName(srcFs.stem().string(), "model");
		const std::string logicalModelPath = modelDir + modelStem + ".wmodel";

		std::string sourceLogical = modelDir + srcFs.filename().generic_string();
		{
			std::error_code relEc;
			const std::filesystem::path rel = std::filesystem::relative(srcFs, rootFs, relEc);
			if (!relEc && !rel.empty() && !rel.is_absolute())
			{
				const std::string relStr = rel.generic_string();
				if (relStr.rfind("..", 0) != 0)
					sourceLogical = relStr;
			}
		}

		WModelData model;
		std::vector<ParsedMaterialOutput> parsedMaterials;
		std::unordered_map<int64_t, ParsedTextureOutput> parsedTextures;
		WSkeletonData skeleton;
		std::vector<WAnimationClipData> clips;
		std::vector<std::string> warnings;
		std::string parseError;

		if (!ParseFbxBytesInternal(sourceBytes.data(), sourceBytes.size(), settings, model,
				&parsedMaterials, &parsedTextures, &skeleton, &clips, &warnings, &parseError))
		{
			return fail(parseError);
		}

		model.Meta.SourcePath = sourceLogical;
		{
			const std::filesystem::path existingModel = rootFs / logicalModelPath;
			WModelData::MetaData prevMeta;
			std::string prevErr;
			if (WModelIO::ReadMeta(existingModel.string(), prevMeta, &prevErr) && prevMeta.Valid && prevMeta.Identity.IsValid())
				model.Meta.Identity = prevMeta.Identity;
			else
				model.Meta.Identity = AssetId{ Fnv1a64AssetIdentity(logicalModelPath) };
		}

		std::vector<std::string> writtenMaterialLogicalPaths;
		model.MaterialSlots.clear();
		if (settings.ExportMaterials && !parsedMaterials.empty())
		{
			std::unordered_map<std::string, std::string> writtenTextureCache;
			uint32_t texCounter = 0u;

			const auto exportTextureByHint = [&](int64_t texObjId, const std::string& hint,
				TextureUsage usage, TextureCompression compression) -> std::string
			{
				if (!settings.ExportTextures)
					return std::string();

				std::vector<uint8_t> payload;
				std::string texNameHint;
				if (const auto texIt = parsedTextures.find(texObjId); texIt != parsedTextures.end())
				{
					payload = texIt->second.EmbeddedBytes;
					texNameHint = !texIt->second.RelativeFilename.empty()
						? texIt->second.RelativeFilename : texIt->second.FileName;
				}
				if (texNameHint.empty())
					texNameHint = hint;

				std::string normHint = texNameHint;
				std::replace(normHint.begin(), normHint.end(), '\\', '/');
				if (payload.empty() && !normHint.empty())
				{
					std::filesystem::path candidate(normHint);
					std::vector<std::filesystem::path> probes;
					if (candidate.is_relative())
						probes.push_back(srcDir / candidate);
					else
						probes.push_back(candidate);
					probes.push_back(srcDir / candidate.filename());
					probes.push_back(srcDir / "textures" / candidate.filename());

					for (const std::filesystem::path& probe : probes)
					{
						std::error_code fEc;
						if (!std::filesystem::is_regular_file(probe, fEc))
							continue;
						std::ifstream tf(probe, std::ios::binary | std::ios::ate);
						if (!tf.is_open())
							continue;
						const std::streamoff tSize = tf.tellg();
						if (tSize <= 0)
							continue;
						tf.seekg(0, std::ios::beg);
						payload.resize(static_cast<size_t>(tSize));
						if (tf.read(reinterpret_cast<char*>(payload.data()), tSize))
							break;
						payload.clear();
					}
				}

				if (payload.empty())
				{
					if (!normHint.empty())
						warnings.push_back("FBX texture not found on disk: '" + normHint + "'");
					return std::string();
				}

				const uint64_t payloadHash = Fnv1a64Bytes(payload.data(), payload.size());
				const std::string cacheKey = std::to_string(payloadHash) + "|" + std::to_string(static_cast<int>(usage));
				if (const auto found = writtenTextureCache.find(cacheKey); found != writtenTextureCache.end())
					return found->second;

				const std::string rawStem = normHint.empty()
					? ("tex_" + std::to_string(texCounter++))
					: SanitizeFileName(std::filesystem::path(normHint).stem().string(), "tex_" + std::to_string(texCounter++));
				std::string texLogical = modelDir + "textures/" + modelStem + "_" + rawStem + ".wtex";
				for (const auto& kv : writtenTextureCache)
				{
					if (kv.second == texLogical)
					{
						texLogical = modelDir + "textures/" + modelStem + "_" + rawStem + "_"
							+ std::to_string(texCounter++) + ".wtex";
						break;
					}
				}

				TextureImportSettings texSettings;
				texSettings.Usage = usage;
				texSettings.Compression = compression;
				texSettings.Identity = AssetId{ Fnv1a64AssetIdentity(texLogical) };
				std::vector<uint8_t> wtexBytes;
				std::string serErr;
				if (!SerializeTextureAssetBytes(texSettings, payload, wtexBytes, serErr, &texSettings.Identity))
				{
					warnings.push_back("FBX texture serialization failed for '" + texLogical + "': " + serErr);
					return std::string();
				}

				const std::filesystem::path texOutPath = rootFs / texLogical;
				std::error_code dirEc;
				std::filesystem::create_directories(texOutPath.parent_path(), dirEc);
				std::ofstream outTexFile(texOutPath, std::ios::binary | std::ios::trunc);
				if (!outTexFile.is_open())
				{
					warnings.push_back("FBX failed writing texture '" + texOutPath.string() + "'");
					return std::string();
				}
				outTexFile.write(reinterpret_cast<const char*>(wtexBytes.data()), static_cast<std::streamsize>(wtexBytes.size()));
				writtenTextureCache.emplace(cacheKey, texLogical);
				return texLogical;
			};

			std::unordered_map<std::string, uint32_t> matNameCounts;
			model.MaterialSlots.reserve(parsedMaterials.size());

			for (ParsedMaterialOutput& matOut : parsedMaterials)
			{
				if (matOut.AlbedoTextureId != 0 || !matOut.AlbedoSourceHint.empty())
					matOut.Desc.AlbedoTexture = exportTextureByHint(matOut.AlbedoTextureId, matOut.AlbedoSourceHint, TextureUsage::Color, TextureCompression::Auto);
				if (matOut.NormalTextureId != 0 || !matOut.NormalSourceHint.empty())
					matOut.Desc.NormalTexture = exportTextureByHint(matOut.NormalTextureId, matOut.NormalSourceHint, TextureUsage::Normal, TextureCompression::Auto);
				if (matOut.EmissiveTextureId != 0 || !matOut.EmissiveSourceHint.empty())
					matOut.Desc.EmissiveTexture = exportTextureByHint(matOut.EmissiveTextureId, matOut.EmissiveSourceHint, TextureUsage::Color, TextureCompression::Auto);
				if (matOut.OcclusionTextureId != 0 || !matOut.OcclusionSourceHint.empty())
					matOut.Desc.OcclusionTexture = exportTextureByHint(matOut.OcclusionTextureId, matOut.OcclusionSourceHint, TextureUsage::Data, TextureCompression::BC7);

				uint32_t& nameCount = matNameCounts[matOut.SanitizedBaseName];
				std::string fileName = modelStem + "_" + matOut.SanitizedBaseName;
				if (nameCount > 0u)
					fileName += "_" + std::to_string(nameCount);
				++nameCount;

				const std::string matLogical = modelDir + "materials/" + fileName + ".wmat";
				const AssetId matId{ Fnv1a64AssetIdentity(matLogical) };
				const std::string matText = MaterialIO::Serialize(matOut.Desc, matId);

				const std::filesystem::path matOutPath = rootFs / matLogical;
				std::error_code matDirEc;
				std::filesystem::create_directories(matOutPath.parent_path(), matDirEc);
				std::string matWriteErr;
				if (!MaterialIO::WriteFileText(matOutPath.string(), matText, &matWriteErr))
					return fail("FBX import failed writing material '" + matLogical + "': " + matWriteErr);

				model.MaterialSlots.push_back(matLogical);
				writtenMaterialLogicalPaths.push_back(matLogical);
			}
		}
		else
		{
			for (WModelSubmesh& sub : model.Submeshes)
				sub.MaterialSlot = -1;
		}

		{
			const std::filesystem::path wmodelOutPath = rootFs / logicalModelPath;
			std::string wmodelErr;
			if (!WModelIO::WriteFile(wmodelOutPath.string(), model, &wmodelErr))
				return fail("FBX import failed writing .wmodel: " + wmodelErr);
		}

		std::string logicalSkelPath;
		if (!skeleton.Bones.empty())
		{
			logicalSkelPath = modelDir + modelStem + ".wskeleton";
			skeleton.SourceModelPath = logicalModelPath;
			skeleton.Identity = AssetId{ Fnv1a64AssetIdentity(logicalSkelPath) };
			const std::filesystem::path skelOutPath = rootFs / logicalSkelPath;
			std::error_code dirEc;
			std::filesystem::create_directories(skelOutPath.parent_path(), dirEc);
			std::string skelErr;
			if (!WSkeletonIO::WriteFile(skelOutPath.string(), skeleton, &skelErr))
				return fail("FBX import failed writing .wskeleton: " + skelErr);
		}

		std::vector<std::string> writtenClipPaths;
		if (!clips.empty())
		{
			std::unordered_map<std::string, uint32_t> clipNameCounts;
			for (size_t cIdx = 0; cIdx < clips.size(); ++cIdx)
			{
				WAnimationClipData& clip = clips[cIdx];
				const std::string clipBase = SanitizeFileName(clip.Name, "anim_" + std::to_string(cIdx));
				uint32_t& count = clipNameCounts[clipBase];
				std::string clipFileName = modelStem + "_" + clipBase;
				if (count > 0u)
					clipFileName += "_" + std::to_string(count);
				++count;

				const std::string logicalClipPath = modelDir + clipFileName + ".wclip";
				clip.Identity = AssetId{ Fnv1a64AssetIdentity(logicalClipPath) };
				if (!logicalSkelPath.empty())
				{
					clip.SkeletonPath = logicalSkelPath;
					clip.Skeleton = AssetRef{ StringPool::Get().InternPath(logicalSkelPath), skeleton.Identity };
				}

				const std::filesystem::path clipOutPath = rootFs / logicalClipPath;
				std::error_code dirEc;
				std::filesystem::create_directories(clipOutPath.parent_path(), dirEc);
				std::string clipErr;
				if (!WAnimationClipIO::WriteFile(clipOutPath.string(), clip, &clipErr))
					return fail("FBX import failed writing .wclip: " + clipErr);

				writtenClipPaths.push_back(logicalClipPath);
			}
		}

		if (result)
		{
			result->WModelPath = logicalModelPath;
			result->WSkeletonPath = logicalSkelPath;
			result->WClipPaths = std::move(writtenClipPaths);
			result->MaterialPaths = std::move(writtenMaterialLogicalPaths);
			result->Warnings = std::move(warnings);
			result->VertexCount = static_cast<uint32_t>(model.Vertices.size());
			result->IndexCount = static_cast<uint32_t>(model.Indices.size());
			result->SubmeshCount = static_cast<uint32_t>(model.Submeshes.size());
			result->BoneCount = static_cast<uint32_t>(skeleton.Bones.size());
			result->MorphTargetCount = static_cast<uint32_t>(model.MorphTargets.size());
			result->AnimationClipCount = static_cast<uint32_t>(clips.size());
		}

		if (error)
			error->clear();
		return true;
	}

	bool FbxImporter::ImportFile(
		const std::string& sourcePath,
		const std::string& outputRoot,
		FbxImportResult* result,
		std::string* error,
		const std::string& destinationLogicalDir)
	{
		const ModelImportSettings settings = ModelImportSettings::ResolveForImport();
		return ImportFileWithSettings(sourcePath, outputRoot, settings, result, error, destinationLogicalDir);
	}
}