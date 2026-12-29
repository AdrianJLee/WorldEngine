#include "wldpch.h"
#include "World/Core/StringPool.h"

#include "App/EditorLayer.h"

#include "World/Core/Log.h"
#include "World/Plugins/PluginManager.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Profiling/Telemetry.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Asset/ModelExporter.h"
#include "World/Renderer/Texture/TextureExporter.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Renderer/SpriteAnimation.h"
#include "World/Renderer/Tilemap.h"
#include "WUI/Panels/SpriteAtlasEditorPanel.h"
#include "WUI/Panels/MaterialEditorPanel.h"
#include "WUI/Panels/SpriteAnimationEditorPanel.h"
#include "WUI/Panels/TilemapEditorPanel.h"
#include "WUI/Panels/TerrainPanel.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Runtime/ComponentPropertyModel.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiInputCollector.h"
#include "World/Utils/Paths.h"
#include "World/Gameplay/Framework/InputRemap.h"
#include "World/Audio/AudioSystem.h"
#include "World/Audio/SoundEvent.h"
#include "World/Audio/AudioNullBackend.h"
#include "World/Ai/CommandRegistry.h"
#include "World/Ai/UiSourceGuard.h"
#include "World/Agent/WeAgentCore.h"
#include "AiControl/UiArtJobs.h"
#include "WUI/UiDocumentSession.h"
#include "WUI/Common/AssetOpenService.h"
#include "World/Ai/ClothCommands.h"
#include "World/Physics/PhysicsMaterial.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <type_traits>
#include <variant>

namespace World
{
	namespace
	{
		std::string JoinLines(const std::vector<std::string>& lines)
		{
			std::ostringstream out;
			for (size_t i = 0; i < lines.size(); ++i)
			{
				if (i)
					out << "\n";
				out << lines[i];
			}
			return out.str();
		}

		void CollectSoundVariations(const std::shared_ptr<Audio::SoundContainerNode>& node,
			std::vector<std::string>& outPaths, size_t depth = 0)
		{
			if (!node || depth > 16)
				return;
			for (const auto& var : node->variations)
			{
				outPaths.push_back(var.soundAssetPath);
			}
			for (const auto& [name, branch] : node->switchBranches)
			{
				CollectSoundVariations(branch, outPaths, depth + 1);
			}
			for (const auto& [point, blendNode] : node->blendPoints)
			{
				CollectSoundVariations(blendNode, outPaths, depth + 1);
			}
		}

		std::vector<float> ComputeSpectrumSummary(Audio::AudioSystem& audio)
		{
			std::vector<float> spectrum(8, 0.0f);
			auto* nullBackend = dynamic_cast<Audio::AudioNullBackend*>(audio.GetBackend());
			if (nullBackend && !nullBackend->GetCapturedLeft().empty())
			{
				const auto& left = nullBackend->GetCapturedLeft();
				const auto& right = nullBackend->GetCapturedRight();
				const size_t totalFrames = left.size();
				const size_t N = std::min<size_t>(256, totalFrames);
				const size_t startIdx = totalFrames - N;

				const std::pair<size_t, size_t> bandBins[8] = {
					{ 1, 1 },    // ~187 Hz (Sub/Bass)
					{ 2, 3 },    // ~375 - 562 Hz
					{ 4, 7 },    // ~750 - 1312 Hz
					{ 8, 15 },   // ~1500 - 2812 Hz
					{ 16, 31 },  // ~3000 - 5812 Hz
					{ 32, 47 },  // ~6000 - 8812 Hz
					{ 48, 79 },  // ~9000 - 14812 Hz
					{ 80, 127 }  // ~15000 - 23812 Hz
				};

				constexpr double kTwoPi = 6.28318530717958647692;
				for (size_t b = 0; b < 8; ++b)
				{
					double bandEnergy = 0.0;
					size_t binCount = 0;
					for (size_t k = bandBins[b].first; k <= bandBins[b].second && k < N / 2; ++k)
					{
						double real = 0.0;
						double imag = 0.0;
						for (size_t n = 0; n < N; ++n)
						{
							const float s = 0.5f * (left[startIdx + n] + right[startIdx + n]);
							const double angle = kTwoPi * static_cast<double>(k * n) / static_cast<double>(N);
							real += static_cast<double>(s) * std::cos(angle);
							imag -= static_cast<double>(s) * std::sin(angle);
						}
						bandEnergy += (real * real + imag * imag) / (static_cast<double>(N) * static_cast<double>(N));
						binCount++;
					}
					if (binCount > 0)
					{
						const float mag = static_cast<float>(std::sqrt(bandEnergy / static_cast<double>(binCount)));
						spectrum[b] = std::clamp(mag * 2.0f, 0.0f, 1.0f);
					}
				}
				return spectrum;
			}

			// Fallback: estimate from Master Bus RMS if no offline capture buffer available
			if (const auto* master = audio.GetMixerGraph().FindBus(Audio::kBusMaster))
			{
				const auto meter = master->GetMeter();
				const float rmsDb = std::max(meter.leftRmsDb, meter.rightRmsDb);
				const float rmsLin = Audio::DbToLinear(rmsDb);
				if (rmsLin > 0.0001f)
				{
					const float rollOff[8] = { 1.0f, 0.85f, 0.70f, 0.55f, 0.40f, 0.30f, 0.20f, 0.10f };
					for (size_t i = 0; i < 8; ++i)
					{
						spectrum[i] = std::clamp(rmsLin * rollOff[i], 0.0f, 1.0f);
					}
				}
			}

			return spectrum;
		}


		std::string JsonEscape(const std::string& text)
		{
			std::string escaped;
			escaped.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
					case '"': escaped += "\\\""; break;
					case '\\': escaped += "\\\\"; break;
					case '\n': escaped += "\\n"; break;
					case '\r': escaped += "\\r"; break;
					case '\t': escaped += "\\t"; break;
					default: escaped += c; break;
				}
			}
			return escaped;
		}

		bool IsUnder(const std::filesystem::path& child, const std::filesystem::path& parent)
		{
			std::error_code ec;
			const std::filesystem::path normalizedChild = std::filesystem::weakly_canonical(child, ec);
			const std::filesystem::path normalizedParent = std::filesystem::weakly_canonical(parent, ec);
			if (normalizedChild.empty() || normalizedParent.empty())
				return false;
			const auto mismatch = std::mismatch(normalizedParent.begin(), normalizedParent.end(),
				normalizedChild.begin(), normalizedChild.end());
			return mismatch.first == normalizedParent.end();
		}


		std::string ScriptValueText(const Schema::Value& value)
		{
			char buffer[192] = {};
			return std::visit([&buffer](const auto& item) -> std::string
			{
				using T = std::decay_t<decltype(item)>;
				if constexpr (std::is_same_v<T, std::monostate>)
					return std::string();
				else if constexpr (std::is_same_v<T, bool>)
					return item ? "true" : "false";
				else if constexpr (std::is_same_v<T, int8_t> || std::is_same_v<T, int16_t>
					|| std::is_same_v<T, int32_t> || std::is_same_v<T, int64_t>)
					return std::to_string(static_cast<int64_t>(item));
				else if constexpr (std::is_same_v<T, uint8_t> || std::is_same_v<T, uint16_t>
					|| std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t>)
					return std::to_string(static_cast<uint64_t>(item));
				else if constexpr (std::is_same_v<T, float>)
				{
					std::snprintf(buffer, sizeof(buffer), "%.6g", static_cast<double>(item));
					return buffer;
				}
				else if constexpr (std::is_same_v<T, double>)
				{
					std::snprintf(buffer, sizeof(buffer), "%.6g", item);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::vec2>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%.4g, %.4g)", item.x, item.y);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::vec3>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%.4g, %.4g, %.4g)", item.x, item.y, item.z);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::vec4>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%.4g, %.4g, %.4g, %.4g)",
						item.x, item.y, item.z, item.w);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::ivec2>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%d, %d)", item.x, item.y);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::ivec3>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%d, %d, %d)", item.x, item.y, item.z);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::ivec4>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%d, %d, %d, %d)",
						item.x, item.y, item.z, item.w);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::uvec2> || std::is_same_v<T, glm::uvec3>
					|| std::is_same_v<T, glm::uvec4>)
				{
					return "(unsigned)";
				}
				else if constexpr (std::is_same_v<T, std::string>)
					return item;
				else
					return "(complex)";
			}, value);
		}

		size_t Utf8CodepointCount(const std::string& text)
		{
			size_t count = 0;
			for (char byte : text)
				if ((static_cast<unsigned char>(byte) & 0xC0u) != 0x80u)
					++count;
			return count;
		}

		std::filesystem::path ResolveCapturePath(const std::string& raw, std::string* error)
		{
			if (raw.empty())
			{
				if (error)
					*error = "capture path is empty";
				return {};
			}
			std::error_code ec;
			std::filesystem::path path(raw);
			if (path.is_absolute())
			{
				const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
				const std::filesystem::path cwd = std::filesystem::current_path(ec);
				if (IsUnder(path, temp) || IsUnder(path, cwd) || IsUnder(path, Paths::AssetRoot()) || IsUnder(path, Paths::ProjectDir()))
				{
					std::filesystem::create_directories(path.parent_path(), ec);
					return path;
				}
				if (error)
					*error = "absolute capture paths must live under the temp dir or the working dir";
				return {};
			}
			std::filesystem::path out = std::filesystem::path(WLD_OUTPUT_DIR) / path;
			std::filesystem::create_directories(out.parent_path(), ec);
			return out;
		}

		bool ParseFloat3(const std::string& text, glm::vec3* out)
		{
			std::stringstream stream(text);
			std::string part;
			glm::vec3 value { 0.0f };
			int index = 0;
			while (std::getline(stream, part, ',') && index < 3)
				value[index++] = std::strtof(part.c_str(), nullptr);
			if (index < 3)
				return false;
			*out = value;
			return true;
		}

// ----------------------------------------------------------------------------
		//
		//
		std::string TrimAscii(const std::string& text)
		{
			const size_t first = text.find_first_not_of(" \t");
			if (first == std::string::npos)
				return {};
			const size_t last = text.find_last_not_of(" \t");
			return text.substr(first, last - first + 1);
		}

		bool ParseSignedNumber(const std::string& text, int64_t* out)
		{
			const std::string trimmed = TrimAscii(text);
			if (trimmed.empty())
				return false;
			errno = 0;
			char* end = nullptr;
			const long long value = std::strtoll(trimmed.c_str(), &end, 10);
			if (end == trimmed.c_str() || *end != '\0' || errno == ERANGE)
				return false;
			*out = static_cast<int64_t>(value);
			return true;
		}

		bool ParseUnsignedNumber(const std::string& text, uint64_t* out)
		{
			const std::string trimmed = TrimAscii(text);
			if (trimmed.empty() || trimmed.front() == '-')
				return false;
			errno = 0;
			char* end = nullptr;
			const unsigned long long value = std::strtoull(trimmed.c_str(), &end, 10);
			if (end == trimmed.c_str() || *end != '\0' || errno == ERANGE)
				return false;
			*out = static_cast<uint64_t>(value);
			return true;
		}

		bool ParseRealNumber(const std::string& text, double* out)
		{
			const std::string trimmed = TrimAscii(text);
			if (trimmed.empty())
				return false;
			errno = 0;
			char* end = nullptr;
			const double value = std::strtod(trimmed.c_str(), &end);
			if (end == trimmed.c_str() || *end != '\0' || errno == ERANGE)
				return false;
			*out = value;
			return true;
		}

		bool ParseNumberList(const std::string& text, size_t count, std::vector<double>* realOut,
			std::vector<int64_t>* signedOut, std::vector<uint64_t>* unsignedOut)
		{
			std::stringstream stream(text);
			std::string part;
			std::vector<std::string> parts;
			while (std::getline(stream, part, ','))
				parts.push_back(part);
			if (parts.size() != count || parts.empty())
				return false;
			if (realOut)
			{
				realOut->clear();
				for (const std::string& item : parts)
				{
					double value = 0.0;
					if (!ParseRealNumber(item, &value))
						return false;
					realOut->push_back(value);
				}
				return true;
			}
			if (signedOut)
			{
				signedOut->clear();
				for (const std::string& item : parts)
				{
					int64_t value = 0;
					if (!ParseSignedNumber(item, &value))
						return false;
					signedOut->push_back(value);
				}
				return true;
			}
			if (unsignedOut)
			{
				unsignedOut->clear();
				for (const std::string& item : parts)
				{
					uint64_t value = 0;
					if (!ParseUnsignedNumber(item, &value))
						return false;
					unsignedOut->push_back(value);
				}
				return true;
			}
			return false;
		}

		std::string SchemaValueToJson(const Schema::Value& value)
		{
			return std::visit([](const auto& item) -> std::string
			{
				using T = std::decay_t<decltype(item)>;
				if constexpr (std::is_same_v<T, std::monostate>)
				{
					return "null";
				}
				else if constexpr (std::is_same_v<T, bool>)
				{
					return item ? "true" : "false";
				}
				else if constexpr (std::is_same_v<T, std::string>)
				{
					return "\"" + JsonEscape(item) + "\"";
				}
				else if constexpr (std::is_integral_v<T>)
				{
					if constexpr (std::is_signed_v<T>)
						return std::to_string(static_cast<int64_t>(item));
					else
						return std::to_string(static_cast<uint64_t>(item));
				}
				else if constexpr (std::is_floating_point_v<T>)
				{
					std::ostringstream stream;
					stream << std::setprecision(std::numeric_limits<T>::max_digits10) << item;
					return stream.str();
				}
				else if constexpr (std::is_same_v<T, glm::vec2> || std::is_same_v<T, glm::vec3>
					|| std::is_same_v<T, glm::vec4> || std::is_same_v<T, glm::ivec2>
					|| std::is_same_v<T, glm::ivec3> || std::is_same_v<T, glm::ivec4>
					|| std::is_same_v<T, glm::uvec2> || std::is_same_v<T, glm::uvec3>
					|| std::is_same_v<T, glm::uvec4>)
				{
					std::string text = "[";
					for (glm::length_t component = 0; component < item.length(); ++component)
					{
						if (component > 0)
							text += ",";
						std::ostringstream stream;
						stream << std::setprecision(std::numeric_limits<float>::max_digits10)
							<< static_cast<double>(item[component]);
						text += stream.str();
					}
					text += "]";
					return text;
				}
				else if constexpr (std::is_same_v<T, glm::quat>)
				{
					std::ostringstream stream;
					stream << "[" << std::setprecision(std::numeric_limits<float>::max_digits10)
						<< item.w << "," << item.x << "," << item.y << "," << item.z << "]";
					return stream.str();
				}
				else if constexpr (std::is_same_v<T, glm::mat3> || std::is_same_v<T, glm::mat4>)
				{
					std::string text = "[";
					const glm::length_t rows = item.length();
					for (glm::length_t column = 0; column < rows; ++column)
					{
						if (column > 0)
							text += ",";
						text += SchemaValueToJson(Schema::Value(item[column]));
					}
					text += "]";
					return text;
				}
				else if constexpr (std::is_same_v<T, Schema::ValueList> || std::is_same_v<T, Schema::ValueMap>)
				{
					if constexpr (std::is_same_v<T, Schema::ValueList>)
					{
						std::string text = "[";
						for (size_t index = 0; index < item.size(); ++index)
						{
							if (index > 0)
								text += ",";
							text += SchemaValueToJson(item[index]);
						}
						text += "]";
						return text;
					}
					else
					{
						std::string text = "{";
						bool first = true;
						for (const auto& [key, entry] : item)
						{
							if (!first)
								text += ",";
							first = false;
							text += "\"" + JsonEscape(key) + "\":" + SchemaValueToJson(entry);
						}
						text += "}";
						return text;
					}
				}
				else
				{
					return "null";
				}
			}, value);
		}

		std::string SchemaTypeShortName(const Schema::TypeSchema& schema)
		{
			const std::string& name = schema.Id.Name;
			const size_t separator = name.rfind("::");
			return separator == std::string::npos ? name : name.substr(separator + 2);
		}

		const Schema::TypeSchema* FindComponentSchema(const Schema::SchemaRegistry& schemas,
			const std::string& requested)
		{
			const std::string name(Ai::ClothCommands::ComponentName(requested));
			if (const Schema::TypeSchema* exact = schemas.Find(name))
				return exact;
			for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
				if (schema && (schema->Id.Name == name || SchemaTypeShortName(*schema) == name
					|| schema->DisplayName == name))
					return schema;
			return nullptr;
		}

		const Schema::FieldSchema* FindComponentField(const Schema::TypeSchema& schema,
			const std::string& name)
		{
			for (const Schema::FieldSchema& field : schema.Fields)
				if (field.Name == name
					|| (!field.Meta.DisplayName.empty() && field.Meta.DisplayName == name))
					return &field;
			return nullptr;
		}

		bool ParseSchemaFieldValue(const Schema::FieldSchema& field, const std::string& text,
			Schema::Value* out, std::string* error)
		{
			const auto fail = [error](const std::string& reason)
			{
				if (error)
					*error = reason;
				return false;
			};
			std::vector<double> real;
			std::vector<int64_t> signedInts;
			std::vector<uint64_t> unsignedInts;
			int64_t signedValue = 0;
			uint64_t unsignedValue = 0;
			double realValue = 0.0;
			switch (field.K)
			{
				case Schema::Kind::Bool:
				{
					std::string lowered = TrimAscii(text);
					std::transform(lowered.begin(), lowered.end(), lowered.begin(),
						[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					if (lowered == "1" || lowered == "true")
					{
						*out = true;
						return true;
					}
					if (lowered == "0" || lowered == "false")
					{
						*out = false;
						return true;
					}
					return fail("value must be 0|1|true|false for Bool field '" + field.Name + "'");
				}
				case Schema::Kind::Int8:
				case Schema::Kind::Int16:
				case Schema::Kind::Int32:
				case Schema::Kind::Int64:
					if (!ParseSignedNumber(text, &signedValue))
						return fail("value must be an integer for field '" + field.Name + "'");
					if (field.K == Schema::Kind::Int8) *out = static_cast<int8_t>(signedValue);
					else if (field.K == Schema::Kind::Int16) *out = static_cast<int16_t>(signedValue);
					else if (field.K == Schema::Kind::Int32) *out = static_cast<int32_t>(signedValue);
					else *out = signedValue;
					return true;
				case Schema::Kind::UInt8:
				case Schema::Kind::UInt16:
				case Schema::Kind::UInt32:
				case Schema::Kind::UInt64:
					if (!ParseUnsignedNumber(text, &unsignedValue))
						return fail("value must be a non-negative integer for field '" + field.Name + "'");
					if (field.K == Schema::Kind::UInt8) *out = static_cast<uint8_t>(unsignedValue);
					else if (field.K == Schema::Kind::UInt16) *out = static_cast<uint16_t>(unsignedValue);
					else if (field.K == Schema::Kind::UInt32) *out = static_cast<uint32_t>(unsignedValue);
					else *out = unsignedValue;
					return true;
				case Schema::Kind::Float:
					if (!ParseRealNumber(text, &realValue))
						return fail("value must be a number for field '" + field.Name + "'");
					*out = static_cast<float>(realValue);
					return true;
				case Schema::Kind::Double:
					if (!ParseRealNumber(text, &realValue))
						return fail("value must be a number for field '" + field.Name + "'");
					*out = realValue;
					return true;
				case Schema::Kind::Vec2:
				case Schema::Kind::Vec3:
				case Schema::Kind::Vec4:
				{
					const size_t count = field.K == Schema::Kind::Vec2 ? 2
						: (field.K == Schema::Kind::Vec3 ? 3 : 4);
					if (!ParseNumberList(text, count, &real, nullptr, nullptr))
						return fail("value must be " + std::to_string(count)
							+ " comma-separated numbers for field '" + field.Name + "'");
					if (count == 2)
						*out = glm::vec2(static_cast<float>(real[0]), static_cast<float>(real[1]));
					else if (count == 3)
						*out = glm::vec3(static_cast<float>(real[0]), static_cast<float>(real[1]),
							static_cast<float>(real[2]));
					else
						*out = glm::vec4(static_cast<float>(real[0]), static_cast<float>(real[1]),
							static_cast<float>(real[2]), static_cast<float>(real[3]));
					return true;
				}
				case Schema::Kind::IVec2:
				case Schema::Kind::IVec3:
				case Schema::Kind::IVec4:
				{
					const size_t count = field.K == Schema::Kind::IVec2 ? 2
						: (field.K == Schema::Kind::IVec3 ? 3 : 4);
					if (!ParseNumberList(text, count, nullptr, &signedInts, nullptr))
						return fail("value must be " + std::to_string(count)
							+ " comma-separated integers for field '" + field.Name + "'");
					if (count == 2)
						*out = glm::ivec2(static_cast<int32_t>(signedInts[0]), static_cast<int32_t>(signedInts[1]));
					else if (count == 3)
						*out = glm::ivec3(static_cast<int32_t>(signedInts[0]), static_cast<int32_t>(signedInts[1]),
							static_cast<int32_t>(signedInts[2]));
					else
						*out = glm::ivec4(static_cast<int32_t>(signedInts[0]), static_cast<int32_t>(signedInts[1]),
							static_cast<int32_t>(signedInts[2]), static_cast<int32_t>(signedInts[3]));
					return true;
				}
				case Schema::Kind::UVec2:
				case Schema::Kind::UVec3:
				case Schema::Kind::UVec4:
				{
					const size_t count = field.K == Schema::Kind::UVec2 ? 2
						: (field.K == Schema::Kind::UVec3 ? 3 : 4);
					if (!ParseNumberList(text, count, nullptr, nullptr, &unsignedInts))
						return fail("value must be " + std::to_string(count)
							+ " comma-separated non-negative integers for field '" + field.Name + "'");
					if (count == 2)
						*out = glm::uvec2(static_cast<uint32_t>(unsignedInts[0]), static_cast<uint32_t>(unsignedInts[1]));
					else if (count == 3)
						*out = glm::uvec3(static_cast<uint32_t>(unsignedInts[0]), static_cast<uint32_t>(unsignedInts[1]),
							static_cast<uint32_t>(unsignedInts[2]));
					else
						*out = glm::uvec4(static_cast<uint32_t>(unsignedInts[0]), static_cast<uint32_t>(unsignedInts[1]),
							static_cast<uint32_t>(unsignedInts[2]), static_cast<uint32_t>(unsignedInts[3]));
					return true;
				}
				case Schema::Kind::Quat:
					if (!ParseNumberList(text, 4, &real, nullptr, nullptr))
						return fail("value must be 4 comma-separated numbers (w,x,y,z) for field '"
							+ field.Name + "'");
					*out = glm::quat(static_cast<float>(real[0]), static_cast<float>(real[1]),
						static_cast<float>(real[2]), static_cast<float>(real[3]));
					return true;
				case Schema::Kind::Mat3:
				case Schema::Kind::Mat4:
				{
					const size_t count = field.K == Schema::Kind::Mat3 ? 9 : 16;
					if (!ParseNumberList(text, count, &real, nullptr, nullptr))
						return fail("value must be " + std::to_string(count)
							+ " comma-separated numbers for field '" + field.Name + "'");
					if (count == 9)
					{
						glm::mat3 matrix { 0.0f };
						for (size_t index = 0; index < count; ++index)
							matrix[index / 3][index % 3] = static_cast<float>(real[index]);
						*out = matrix;
					}
					else
					{
						glm::mat4 matrix { 0.0f };
						for (size_t index = 0; index < count; ++index)
							matrix[index / 4][index % 4] = static_cast<float>(real[index]);
						*out = matrix;
					}
					return true;
				}
				case Schema::Kind::String:
				case Schema::Kind::Asset:
					*out = text;
					return true;
				default:
					return fail("field '" + field.Name
						+ "' has a kind this text channel does not support (Object/Enum/container)");
			}
		}

// ----------------------------------------------------------------------------
		//
		//
		struct ScriptedMouseState
		{
			bool Held[3] = { false, false, false };
			int LastButton = 0;
			glm::vec2 Last { 0.0f, 0.0f };
			std::string Window;
			void* Handle = nullptr;
		};

		ScriptedMouseState& ScriptedMouse()
		{
			static ScriptedMouseState state;
			return state;
		}

		std::wstring Utf8ToWide(const std::string& text)
		{
			if (text.empty())
				return {};
			const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
				static_cast<int>(text.size()), nullptr, 0);
			if (length <= 0)
				return {};
			std::wstring wide(static_cast<size_t>(length), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
				wide.data(), length);
			return wide;
		}

		std::wstring ToLowerWide(std::wstring text)
		{
			std::transform(text.begin(), text.end(), text.begin(),
				[](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
			return text;
		}

		std::string WideToUtf8(const std::wstring& text)
		{
			if (text.empty())
				return {};
			const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
				static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
			if (length <= 0)
				return {};
			std::string utf8(static_cast<size_t>(length), '\0');
			WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
				utf8.data(), length, nullptr, nullptr);
			return utf8;
		}

		std::string TitleHintForPanel(const std::string& panel)
		{
			std::string hint = panel;
			const size_t colon = hint.find(':');
			if (colon != std::string::npos)
				hint = hint.substr(colon + 1);
			const size_t slash = hint.find_last_of("/\\");
			if (slash != std::string::npos)
				hint = hint.substr(slash + 1);
			const size_t dot = hint.find_last_of('.');
			if (dot != std::string::npos && dot > 0)
				hint = hint.substr(0, dot);
			return hint;
		}

		struct ProcessWindow
		{
			HWND Handle = nullptr;
			std::wstring Title;
			int Width = 0;
			int Height = 0;
			bool Decorated = false;
		};

		BOOL CALLBACK CollectProcessWindow(HWND hwnd, LPARAM context)
		{
			auto* windows = reinterpret_cast<std::vector<ProcessWindow>*>(context);
			DWORD pid = 0;
			GetWindowThreadProcessId(hwnd, &pid);
			if (pid != GetCurrentProcessId())
				return TRUE;
			wchar_t className[64] = {};
			if (GetClassNameW(hwnd, className, 64) <= 0 || wcsncmp(className, L"GLFW", 4) != 0)
				return TRUE;
			RECT client {};
			if (!GetClientRect(hwnd, &client))
				return TRUE;
			const int width = client.right - client.left;
			const int height = client.bottom - client.top;
			if (width < 8 || height < 8)
				return TRUE;
			wchar_t title[512] = {};
			GetWindowTextW(hwnd, title, 512);
			const LONG style = GetWindowLongW(hwnd, GWL_STYLE);
			windows->push_back(ProcessWindow { hwnd, title, width, height, (style & WS_CAPTION) != 0 });
			return TRUE;
		}

		std::vector<ProcessWindow> CollectProcessWindows()
		{
			std::vector<ProcessWindow> windows;
			EnumWindows(&CollectProcessWindow, reinterpret_cast<LPARAM>(&windows));
			return windows;
		}

		HWND MainWindowHandle()
		{
			if (!Application::HasInstance())
				return nullptr;
			const std::vector<ProcessWindow> windows = CollectProcessWindows();
			const ProcessWindow* best = nullptr;
			for (const ProcessWindow& window : windows)
			{
				if (!window.Decorated)
					continue;
				if (!best || 1ll * window.Width * window.Height > 1ll * best->Width * best->Height)
					best = &window;
			}
			if (!best)
				for (const ProcessWindow& window : windows)
					if (!best || 1ll * window.Width * window.Height > 1ll * best->Width * best->Height)
						best = &window;
			return best ? best->Handle : nullptr;
		}

		HWND ResolveInjectionWindow(const std::string& windowKey, const std::string& titleOverride,
			std::string* error)
		{
			if (windowKey.empty() || windowKey == "main")
			{
				if (HWND main = MainWindowHandle())
					return main;
				if (error) *error = "main window is not available";
				return nullptr;
			}
			if (windowKey.rfind("float:", 0) != 0)
			{
				if (error) *error = "unknown window '" + windowKey + "' (expected main or float:<panel>)";
				return nullptr;
			}
			const HWND main = MainWindowHandle();
			std::vector<ProcessWindow> candidates;
			for (const ProcessWindow& window : CollectProcessWindows())
				if (window.Handle != main)
					candidates.push_back(window);
			if (candidates.empty())
			{
				if (error)
					*error = "no independent window is open for '" + windowKey
						+ "' ";
				return nullptr;
			}
			const std::wstring hint = ToLowerWide(Utf8ToWide(
				titleOverride.empty() ? TitleHintForPanel(windowKey.substr(6)) : titleOverride));
			std::vector<const ProcessWindow*> matched;
			if (!hint.empty())
				for (const ProcessWindow& candidate : candidates)
					if (ToLowerWide(candidate.Title).find(hint) != std::wstring::npos)
						matched.push_back(&candidate);
			if (matched.size() == 1)
				return matched.front()->Handle;
			if (hint.empty() && candidates.size() == 1)
				return candidates.front().Handle;
			if (error)
			{
				*error = matched.empty()
					? ("no independent window matches '" + windowKey + "'; open windows:")
					: ("cannot tell which independent window '" + windowKey
						+ "' is: pass title=<>; open windows:");
				for (const ProcessWindow& candidate : candidates)
					*error += " [" + WideToUtf8(candidate.Title) + "]";
			}
			return nullptr;
		}

		bool ParseMouseButton(const std::string& text, int fallback, int* out, std::string* error)
		{
			if (text.empty())
			{
				*out = fallback;
				return true;
			}
			if (text == "left" || text == "0") { *out = 0; return true; }
			if (text == "right" || text == "1") { *out = 1; return true; }
			if (text == "middle" || text == "2") { *out = 2; return true; }
			if (error) *error = "unknown button '" + text + "' (expected left/right/middle)";
			return false;
		}

		glm::vec2 ToPhysicalPixels(const glm::vec2& designUnits)
		{
			const float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
			return designUnits * scale;
		}

		//
		bool PostMouseMessage(HWND hwnd, UINT message, WPARAM wparam, const glm::vec2& physical,
			std::string* error = nullptr)
		{
			if (!hwnd || IsWindow(hwnd) == FALSE)
			{
				if (error)
					*error = "injection window is gone (was it closed?)";
				return false;
			}
			const LPARAM lparam = MAKELPARAM(static_cast<int>(physical.x) & 0xFFFF,
				static_cast<int>(physical.y) & 0xFFFF);
			const Wui::WuiScopedMouseInjection injection;
			SendMessageW(hwnd, message, wparam, lparam);
			return true;
		}

		WPARAM ButtonMaskFor(const ScriptedMouseState& state)
		{
			WPARAM mask = 0;
			if (state.Held[0]) mask |= MK_LBUTTON;
			if (state.Held[1]) mask |= MK_RBUTTON;
			if (state.Held[2]) mask |= MK_MBUTTON;
			return mask;
		}

		WPARAM ButtonMaskOf(int button)
		{
			return button == 1 ? MK_RBUTTON : (button == 2 ? MK_MBUTTON : MK_LBUTTON);
		}

		const char* ButtonName(int button)
		{
			return button == 1 ? "right" : (button == 2 ? "middle" : "left");
		}
	}

	void EditorLayer::StartAiRecording(const std::string& path)
	{
		if (Ai::IsUiSourceTarget(std::filesystem::u8path(path)))
		{
			WLD_CORE_WARN("[ai] {0}", Ai::UiSourceWriteDiagnostic);
			return;
		}
		m_AiRecordPath = path;
		m_AiRecordCount = 0;
		std::ofstream file(path, std::ios::trunc);
	}

	size_t EditorLayer::StopAiRecording()
	{
		const size_t count = m_AiRecordCount;
		m_AiRecordPath.clear();
		m_AiRecordCount = 0;
		return count;
	}

	void EditorLayer::AiRecordCommand(const std::string& cmd, const std::map<std::string, std::string>& args)
	{
		if (m_AiRecordPath.empty())
			return;
		if (cmd == "record.start" || cmd == "record.stop" || cmd == "replay" || cmd == "quit")
			return;
		if (Ai::IsUiSourceTarget(std::filesystem::u8path(m_AiRecordPath)))
		{
			m_AiRecordPath.clear();
			return;
		}
		std::ofstream file(m_AiRecordPath, std::ios::app);
		if (!file)
		{
			WLD_CORE_WARN("[ai] cannot append to record file '{0}'", m_AiRecordPath);
			m_AiRecordPath.clear();
			return;
		}
		file << "{\"cmd\":\"" << cmd << "\"";
		for (const auto& entry : args)
		{
			if (entry.first == "seq" || entry.first == "cmd")
				continue;
			file << ",\"" << entry.first << "\":\"" << entry.second << "\"";
		}
		file << "}\n";
		++m_AiRecordCount;
	}

	std::string EditorLayer::DescribeAiScene() const
	{
		std::ostringstream out;
		out << "{";
		out << "\"backend\":\"" << Renderer::GetBackendName() << "\"";
		out << ",\"window\":[" << Application::Get().GetWindow().GetWidth() << ","
			<< Application::Get().GetWindow().GetHeight() << "]";
		const std::filesystem::path scenePath = m_Document.GetPath();
		out << ",\"scene\":\"" << JsonEscape(scenePath.generic_string()) << "\"";
		out << ",\"dirty\":" << (m_Document.IsDirty() ? "true" : "false");
		out << ",\"playState\":" << static_cast<int>(m_SceneState)
			<< ",\"paused\":" << (m_ScenePaused ? "true" : "false");
		out << ",\"entities\":[";
		bool first = true;
		if (m_ActiveScene)
		{
			const Scene& scene = *m_ActiveScene;
			const entt::registry& registry = scene.GetRegistry();
			for (auto handle : registry.view<TagComponent>())
			{
				if (!first)
					out << ",";
				first = false;
				const std::string& tag = StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag);
				const uint32_t id = static_cast<uint32_t>(handle);
				out << "{\"handle\":" << id << ",\"name\":\"" << JsonEscape(tag) << "\"";
				if (handle == static_cast<entt::entity>(m_SelectedEntity))
					out << ",\"selected\":true";
				out << "}";
			}
		}
		out << "],\"renderer\":[" << m_SceneRenderer->GetWidth() << "," << m_SceneRenderer->GetHeight() << "]";
		out << ",\"panels\":" << m_Shell.AiDescribeState();
		out << "}";
		return out.str();
	}

	namespace
	{
		thread_local bool s_InEditorCommandDispatch = false;
		EditorLayer* s_ActiveEditorLayer = nullptr;
	}

	void EditorLayer::EnsureAiCommandsRegistered()
	{
		s_ActiveEditorLayer = this;
		static bool s_Registered = false;
		if (s_Registered)
			return;
		s_Registered = true;

		auto& reg = World::Ai::CommandRegistry::Get();

		auto addCmd = [&](const std::string& name, const std::string& desc,
			World::Ai::CommandEffect effect, World::Ai::CommandScope scope,
			const std::string& paramsSchema = "{\"type\":\"object\",\"properties\":{}}", const std::string& resultSchema = "{\"type\":\"object\"}")
		{
			World::Ai::CommandDescriptor d;
			d.name = name;
			d.description = desc;
			d.effect = effect;
			d.scope = scope;
			d.owner = "engine";
			d.paramsSchema = paramsSchema;
			d.resultSchema = resultSchema;
			d.handler = [name](const std::map<std::string, std::string>& cmdArgs,
				std::string& outResult, std::string& outError) -> bool
			{
				if (!s_ActiveEditorLayer)
				{
					outError = "editor layer is not active";
					return false;
				}
				if (s_InEditorCommandDispatch)
				{
					outError = "re-entrant editor command dispatch blocked for '" + name + "'";
					return false;
				}
				struct ScopedEditorDispatchGuard
				{
					ScopedEditorDispatchGuard() { s_InEditorCommandDispatch = true; }
					~ScopedEditorDispatchGuard() { s_InEditorCommandDispatch = false; }
				} guard;
				return s_ActiveEditorLayer->ExecuteAiCommand(name, cmdArgs, outResult, outError);
			};
			reg.RegisterCommand(std::move(d));
		};

		using World::Ai::CommandEffect;
		using World::Ai::CommandScope;

		UiArtJobs::RegisterCommands([&](const std::string& name, const std::string& help, CommandEffect effect,
			const std::string& schema) {
			addCmd(name, help, effect, CommandScope::EditorOnly, schema);
		});

		Ai::ClothCommands::RegisterAll([&](const char* name, const char* help, CommandEffect effect, const std::string& schema)
		{
			addCmd(name, help, effect, CommandScope::EditorOnly, schema);
		});

		addCmd("ui.open", "Open a panel by id or path.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"}}}");
		addCmd("ui.close", "Close an open panel by id.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"}}}");
		addCmd("ui.invoke", "Invoke a unique visible widget by id or label. Use window, panel and kind to disambiguate.", CommandEffect::Exec, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\"},\"panel\":{\"type\":\"string\"},\"window\":{\"type\":\"string\"},\"id\":{\"type\":\"string\"},\"label\":{\"type\":\"string\"},\"value\":{\"type\":\"string\"}}}");
		addCmd("ui.type", "Type text into an editable UI widget.", CommandEffect::Exec, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\"},\"panel\":{\"type\":\"string\"},\"window\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"}}}");
		addCmd("ui.key", "Inject a virtual key event into UI.", CommandEffect::Exec, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\"},\"panel\":{\"type\":\"string\"},\"window\":{\"type\":\"string\"},\"key\":{\"type\":\"string\"}}}");
		addCmd("ui.tree", "Dump the accessibility tree hierarchy for a window.", CommandEffect::Read, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"window\":{\"type\":\"string\"}}}");
		addCmd("ui.windows", "List all active windows and accessibility roots.", CommandEffect::Read, CommandScope::EditorOnly);
		addCmd("ui.resize", "Resize window or viewport.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"width\":{\"type\":\"number\"},\"height\":{\"type\":\"number\"}}}");
		addCmd("ui.toggle", "Toggle an expandable panel or section.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("ui.detach", "Detach a panel into a floating window.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("ui.focus", "Set focus to a specific panel.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("ui.activate", "Activate a tab or panel in shell.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("viewport.set_tool_mode", "Set editor tool mode (select, landscape, foliage).", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"mode\":{\"type\":\"string\"}}}");
		addCmd("terrain.set_tab", "Set terrain panel active tab (sculpt, paint, settings).", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("viewport.set_camera", "Set viewport 3D camera target, distance, yaw and pitch.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"target\":{\"type\":\"string\"},\"distance\":{\"type\":\"number\"},\"yaw\":{\"type\":\"number\"},\"pitch\":{\"type\":\"number\"}}}");
		addCmd("ui.layout.get", "Get current WUI dock layout json.", CommandEffect::Read, CommandScope::EditorOnly);
		addCmd("ui.popup", "Open a popup by name (e.g. viewport.view.popup, viewport.show.popup).", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}}}");

		addCmd("navmesh.bake", "Bake 3D navigation mesh from active terrain.", CommandEffect::Write, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"max_slope\":{\"type\":\"number\"},\"step_size\":{\"type\":\"number\"}}}");
		addCmd("navmesh.stats", "Get 3D navigation mesh polygon count, vertex count, and area.", CommandEffect::Read, CommandScope::Both);
		addCmd("navmesh.query_path", "Query 3D path between start and end coordinates.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"start_x\":{\"type\":\"number\"},\"start_y\":{\"type\":\"number\"},\"start_z\":{\"type\":\"number\"},\"end_x\":{\"type\":\"number\"},\"end_y\":{\"type\":\"number\"},\"end_z\":{\"type\":\"number\"}}}");
		addCmd("navmesh.bake_scene", "Bake 3D navigation mesh from all scene geometry (whitebox, colliders, terrain).", CommandEffect::Write, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"source\":{\"type\":\"string\"},\"agent_radius\":{\"type\":\"number\"},\"agent_height\":{\"type\":\"number\"},\"max_slope\":{\"type\":\"number\"},\"step_height\":{\"type\":\"number\"},\"voxel_size\":{\"type\":\"number\"}}}");
		addCmd("navmesh.raycast", "Test line-of-sight raycast on 3D NavMesh topology.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"start_x\":{\"type\":\"number\"},\"start_y\":{\"type\":\"number\"},\"start_z\":{\"type\":\"number\"},\"end_x\":{\"type\":\"number\"},\"end_y\":{\"type\":\"number\"},\"end_z\":{\"type\":\"number\"}}}");
		addCmd("navmesh.random_point", "Sample random walkable destination point around center on 3D NavMesh.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"center_x\":{\"type\":\"number\"},\"center_y\":{\"type\":\"number\"},\"center_z\":{\"type\":\"number\"},\"radius\":{\"type\":\"number\"}}}");

		addCmd("scene.list", "List entities in current scene.", CommandEffect::Read, CommandScope::Both);
		addCmd("scene.select", "Select entity by id or name.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"handle\":{\"type\":\"string\"},\"uuid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"}}}");
		addCmd("scene.get", "Get entity component values.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"handle\":{\"type\":\"string\"},\"uuid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"component\":{\"type\":\"string\"},\"property\":{\"type\":\"string\"}}}");
		addCmd("scene.set", "Set component field value on an entity.", CommandEffect::Write, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"handle\":{\"type\":\"string\"},\"uuid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"component\":{\"type\":\"string\"},\"property\":{\"type\":\"string\"},\"value\":{\"type\":\"string\"}},\"required\":[\"property\",\"value\"]}");
		addCmd("scene.open", "Open scene file by path.", CommandEffect::Write, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}");
		addCmd("scene.save", "Save active scene.", CommandEffect::Write, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
		addCmd("scene.query", "Query entities by component predicate.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"component\":{\"type\":\"string\"}},\"required\":[\"component\"]}");
		addCmd("scene.create_entity", "Create a real entity with Tag/UUID/Transform.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"location\":{\"type\":\"string\"},\"rotation\":{\"type\":\"string\"},\"scale\":{\"type\":\"string\"}}}");
		addCmd("scene.delete_entity", "Delete an entity by handle or name.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"handle\":{\"type\":\"string\"},\"uuid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"}}}");
		addCmd("scene.add_component", "Add a schema component to an entity.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"handle\":{\"type\":\"string\"},\"uuid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"component\":{\"type\":\"string\"}},\"required\":[\"component\"]}");
		addCmd("scene.remove_component", "Remove a non-core schema component from an entity.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"handle\":{\"type\":\"string\"},\"uuid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"component\":{\"type\":\"string\"}},\"required\":[\"component\"]}");
		addCmd("scene.create_level", "Create a new .wlevel package and open it.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"id\":{\"type\":\"string\"}},\"required\":[\"path\"]}");

		addCmd("material.get", "Get material parameters by path.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"source\":{\"type\":\"string\",\"enum\":[\"library\",\"draft\"]},\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}");
		addCmd("material.set", "Set material property by path and field name.", CommandEffect::Write, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"source\":{\"type\":\"string\",\"enum\":[\"library\",\"draft\"]},\"path\":{\"type\":\"string\"},\"property\":{\"type\":\"string\"},\"value\":{\"type\":\"string\"}},\"required\":[\"path\",\"property\",\"value\"]}");

		addCmd("asset.create_atlas", "Create sprite atlas asset.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("asset.create_anim", "Create sprite animation asset.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("asset.create_tilemap", "Create tilemap asset.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("asset.create_physmat", "Create a .wphysmat physical material asset.", CommandEffect::Write, CommandScope::Both);
		addCmd("asset.open_material", "Open material in editor.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("asset.open_animgraph", "Open an animation graph in the Anim Graph editor.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
		addCmd("asset.open_physmat", "Open physics material in editor.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("project.cook_preview", "Open the publish confirmation for a project-relative build/<folder> destination.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}");
		addCmd("asset.import_gltf", "Import glTF model into project.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"dest\":{\"type\":\"string\"}},\"required\":[\"path\"]}");
		addCmd("asset.export_texture", "Export a .wtex texture asset to an external image (.png/.tga/.jpg/.bmp).", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"dest\":{\"type\":\"string\"},\"format\":{\"type\":\"string\"},\"quality\":{\"type\":\"integer\"}},\"required\":[\"path\",\"dest\"]}");
		addCmd("asset.export_model", "Export a .wmodel asset to .glb, .gltf, or .obj.", CommandEffect::Write, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"dest\":{\"type\":\"string\"},\"format\":{\"type\":\"string\"},\"include_materials\":{\"type\":\"boolean\"},\"include_textures\":{\"type\":\"boolean\"},\"include_animations\":{\"type\":\"boolean\"},\"include_skins\":{\"type\":\"boolean\"},\"include_morph_targets\":{\"type\":\"boolean\"}},\"required\":[\"path\",\"dest\"]}");
		addCmd("asset.create_prefab", "Create prefab asset from entity selection.", CommandEffect::Write, CommandScope::Both);
		addCmd("asset.open_prefab", "Open prefab asset for inspection.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("asset.edit_prefab", "Edit prefab entity component.", CommandEffect::Write, CommandScope::EditorOnly);
		addCmd("asset.save_prefab", "Save prefab asset.", CommandEffect::Write, CommandScope::Both);
		addCmd("asset.instance_prefab", "Instantiate prefab into active scene.", CommandEffect::Write, CommandScope::Both);

		addCmd("play.enter", "Enter Play/Simulate mode.", CommandEffect::Exec, CommandScope::EditorOnly);
		addCmd("play.exit", "Exit Play/Simulate mode.", CommandEffect::Exec, CommandScope::EditorOnly);
		addCmd("play.pause", "Pause play simulation.", CommandEffect::Exec, CommandScope::EditorOnly);
		addCmd("play.resume", "Resume play simulation.", CommandEffect::Exec, CommandScope::EditorOnly);

		addCmd("audio.post", "Post a sound event by name.", CommandEffect::Exec, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"event\":{\"type\":\"string\"}},\"required\":[\"event\"]}");
		addCmd("audio.post_combo", "Post a sound event with combo pitch escalation.", CommandEffect::Exec, CommandScope::Both);
		addCmd("audio.stop_all", "Stop all active audio voices.", CommandEffect::Exec, CommandScope::Both);
		addCmd("audio.list_events", "List all registered sound events.", CommandEffect::Read, CommandScope::Both);
		addCmd("audio.capture", "Capture active audio buffer for verification.", CommandEffect::Exec, CommandScope::Both);
		addCmd("audio.get_stats", "Get audio subsystem memory and voice stats.", CommandEffect::Read, CommandScope::Both);
		addCmd("audio.validate", "Validate sound events and assets closure.", CommandEffect::Read, CommandScope::Both);


		addCmd("capture.screen", "Capture entire editor window frame.", CommandEffect::Read, CommandScope::EditorOnly, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}");
		addCmd("capture.scene", "Capture viewport scene color buffer.", CommandEffect::Read, CommandScope::Both, "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}");
		addCmd("capture.float", "Capture specific floating window frame.", CommandEffect::Read, CommandScope::EditorOnly);
		addCmd("capture.texture", "Capture asset preview texture buffer.", CommandEffect::Read, CommandScope::EditorOnly);
		addCmd("state.dump", "Dump full editor and scene state JSON.", CommandEffect::Read, CommandScope::Both);
		addCmd("stats.scene", "Get active scene render and entity statistics.", CommandEffect::Read, CommandScope::Both);
		addCmd("prof.stats", "Get frame profiler metrics.", CommandEffect::Read, CommandScope::Both);
		addCmd("prof.memory", "Get memory attribution dump.", CommandEffect::Read, CommandScope::Both);
		addCmd("log.tail", "Tail recent engine logs.", CommandEffect::Read, CommandScope::Both);
		addCmd("ops.tail", "Tail recent user operations.", CommandEffect::Read, CommandScope::Both);
		addCmd("record.start", "Start recording AI commands to script file.", CommandEffect::Exec, CommandScope::Both);
		addCmd("record.stop", "Stop recording AI commands.", CommandEffect::Exec, CommandScope::Both);
		addCmd("replay", "Replay AI script file.", CommandEffect::Exec, CommandScope::Both);
		addCmd("quit", "Exit editor application.", CommandEffect::Exec, CommandScope::Both);
	}

	bool EditorLayer::ExecuteAiCommand(const std::string& cmd, const std::map<std::string, std::string>& args,
		std::string& result, std::string& error)
	{
		EnsureAiCommandsRegistered();

		if (cmd.rfind("ui.art.", 0) == 0 || cmd.rfind("ui.authoring.", 0) == 0)
		{
			if (!s_InEditorCommandDispatch)
				return Ai::CommandRegistry::Get().Dispatch(cmd, args, result, error);
			// Only registry clients inherit the active agent session. A local
			// designer gesture does not act on behalf of a connected agent.
			auto remote = args;
			if (!remote.count("session") || remote["session"].empty())
				remote["session"] = Agent::WeAgentCore::Get().GetActiveSessionToken();
			return UiArtJobs::Execute(cmd, remote, result, error);
		}
		if (cmd.rfind("cloth.", 0) == 0)
		{
			// Route direct socket requests through the same role and stage checks
			// as registry clients before touching transient solver state.
			if (!s_InEditorCommandDispatch)
				return Ai::CommandRegistry::Get().Dispatch(cmd, args, result, error);
			return Ai::ClothCommands::Execute(cmd, args, m_ActiveScene.get(), m_SelectedEntity,
				m_SceneState == SceneState::Edit, false, result, error);
		}
		if (cmd == "ai.capabilities")
		{
			return World::Ai::CommandRegistry::Get().Dispatch(cmd, args, result, error);
		}
		auto arg = [&](const char* key, const std::string& fallback = std::string()) -> std::string
		{
			const auto found = args.find(key);
			return found == args.end() ? fallback : found->second;
		};
		auto normalizePanel = [](std::string panel)
		{
			if (!panel.empty() && panel.rfind("material:", 0) != 0 && panel.find(".wmat") != std::string::npos)
				panel = "material:" + panel;
			return panel;
		};
		const bool genericSave = cmd.rfind("asset.create_", 0) == 0 || cmd == "scene.save" ||
			cmd == "scene.create_level" || cmd == "material.set" || cmd == "asset.save_prefab" ||
			cmd == "asset.atlas_add_sprite" || cmd == "asset.anim_add_frame" || cmd == "asset.tilemap_paint";
		const bool exportFile = cmd == "asset.export_model" || cmd == "asset.export_texture";
		if (genericSave || exportFile || cmd.rfind("capture.", 0) == 0)
		{
			const auto destination = arg(exportFile ? "dest" : "path");
			if (!destination.empty() && Ai::IsUiSourceTarget(std::filesystem::u8path(destination)))
			{
				error = Ai::UiSourceWriteDiagnostic;
				return false;
			}
		}
		auto resolveNode = [&](std::string& message) -> const Wui::WuiAccessNode*
		{
			const Wui::WuiAccessibility& tree = Wui::WuiAccessibility::Get();
			const Wui::WuiAccessNode* node = nullptr;
			const auto id = arg("id");
			const auto window = arg("window"), panel = arg("panel");
			auto kind = arg("kind"), label = arg("label");
			if (id.empty() && kind.empty())
			{
				const auto separator = label.find(':');
				if (separator != std::string::npos)
				{
					kind = label.substr(0, separator);
					label.erase(0, separator + 1);
				}
			}
			if (id.empty() && label.empty())
			{
				message = "specify an accessible id or label";
				return nullptr;
			}
			for (const auto& candidate : tree.Nodes())
			{
				if ((!id.empty() && id != std::to_string(candidate.Id)) ||
					(!label.empty() && label != candidate.Label) || (!kind.empty() && kind != candidate.Kind) ||
					(!window.empty() && window != candidate.Window) || (!panel.empty() && panel != candidate.Panel))
					continue;
				if (node)
				{
					message = "ambiguous UI target. Specify window, panel, kind and id from ui.tree";
					return nullptr;
				}
				node = &candidate;
			}
			if (!node)
			{
				message = "no matching ui node (id/label); call ui.tree first";
				return nullptr;
			}
			if (!node->Visible || !node->Interactive || !node->Enabled)
			{
				message = node->Visible
					? ("ui node is not interactive/enabled: " + node->Kind + " '" + node->Label + "'")
					: ("ui node is off-screen : " + node->Kind
						+ " '" + node->Label + "' — ui.resize");
				return nullptr;
			}
			return node;
		};

		if (cmd == "hello")
		{
			std::ostringstream out;
			out << "{\"app\":\"WorldEngine.Editor\",\"backend\":\"" << Renderer::GetBackendName() << "\""
				<< ",\"window\":[" << Application::Get().GetWindow().GetWidth() << ","
				<< Application::Get().GetWindow().GetHeight() << "]"
				<< ",\"ai\":" << (m_AiServer ? "true" : "false") << "}";
			result = out.str();
			return true;
		}
		if (cmd == "state.dump")
		{
			result = DescribeAiScene();
			return true;
		}
		if (cmd == "stats.scene")
		{
			const Renderer3D::SceneStatistics scene = Renderer3D::GetSceneStatistics();
			std::ostringstream out;
			out << "{\"objects\":" << scene.Objects
				<< ",\"visible\":" << scene.Submitted
				<< ",\"culled\":" << scene.Culled
				<< ",\"shadowCasters\":" << scene.ShadowCasters
				<< ",\"drawCalls\":" << scene.DrawCalls
				<< ",\"triangles\":" << scene.Triangles
				<< ",\"droppedObjects\":" << scene.DroppedObjects
				<< ",\"culling\":" << (scene.CullingEnabled ? "true" : "false")
				<< ",\"instancing\":" << (scene.InstancingEnabled ? "true" : "false")
				<< ",\"instancedBatches\":" << scene.InstancedBatches
				<< ",\"instancedObjects\":" << scene.InstancedObjects
				<< ",\"sceneMs\":" << scene.SceneMilliseconds
				<< ",\"cullMs\":" << scene.CullMilliseconds
				<< ",\"gpuMs\":" << scene.GpuMilliseconds
				<< ",\"fps\":" << m_WuiContext.Input().FPS << "}";
			result = out.str();
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "prof.stats")
		{
			result = World::Profiling::Telemetry::DescribeStatsJson();
			return true;
		}
		if (cmd == "prof.diagnose")
		{
			const auto snapshot = World::Profiling::Telemetry::GetStats();
			const auto sceneStats = World::Renderer3D::GetSceneStatistics();
			std::ostringstream out;
			out << "=== WorldEngine Bottleneck Diagnosis ===\n"
				<< "Frame: " << snapshot.FrameIndex << ", LastMs: " << snapshot.Frame.LastMs
				<< ", p50: " << snapshot.Frame.P50Ms << ", p95: " << snapshot.Frame.P95Ms
				<< ", JankCount: " << snapshot.Frame.JankCount << "\n"
				<< "Render: Draws=" << sceneStats.DrawCalls << ", Triangles=" << sceneStats.Triangles
				<< ", Culled=" << sceneStats.Culled << ", GPU=" << sceneStats.GpuMilliseconds << " ms\n";

			if (sceneStats.GpuMilliseconds > 0.0 && sceneStats.GpuMilliseconds > snapshot.Frame.LastMs * 1.2)
			{
				out << "Classification: [GPU-BOUND]\n"
					<< "Primary Bottleneck: GPU rendering / shader execution (" << sceneStats.GpuMilliseconds << " ms vs CPU " << snapshot.Frame.LastMs << " ms).\n"
					<< "Advice: Optimize shaders, reduce resolution, or tone down shadow cascade passes.\n";
			}
			else if (snapshot.Frame.LastMs > 16.67f)
			{
				out << "Classification: [CPU-BOUND / SLOW FRAME]\n"
					<< "Primary Bottleneck: CPU frame time exceeded 16.67ms (60 FPS) budget.\n";
				if (sceneStats.DrawCalls > 1000)
					out << "Advice: Draw calls are high (" << sceneStats.DrawCalls << "), consider mesh instancing or batching.\n";
				else
					out << "Advice: Draw calls are low (" << sceneStats.DrawCalls << "). Cost is in CPU culling, scene traversal, or game logic.\n";
			}
			else
			{
				out << "Classification: [HEALTHY]\n"
					<< "Status: Frame time is within standard 60 FPS budget. No major bottleneck detected.\n";
			}
			result = out.str();
			return true;
		}
		if (cmd == "prof.capture.start")
		{
			World::Profiling::Telemetry::CaptureDesc desc;
			const std::string frames = arg("frames");
			const long parsed = frames.empty() ? 0 : std::strtol(frames.c_str(), nullptr, 10);
			if (parsed < 0)
			{
				error = "frames must be >= 0";
				return false;
			}
			desc.Frames = static_cast<uint32_t>(parsed);
			const std::string rawPath = arg("path");
			if (!rawPath.empty())
			{
				std::string pathError;
				const std::filesystem::path resolved = ResolveCapturePath(rawPath, &pathError);
				if (resolved.empty())
				{
					error = pathError;
					return false;
				}
				desc.OutputPath = resolved.string();
			}
			if (!World::Profiling::Telemetry::RequestCapture(desc))
			{
				error = "capture already in progress";
				return false;
			}
			result = "capture started (frames=" + std::to_string(desc.Frames) + ")";
			return true;
		}
		if (cmd == "prof.capture.stop")
		{
			World::Profiling::Telemetry::CancelCapture();
			result = "capture cancelled";
			return true;
		}
		if (cmd == "prof.memory")
		{
			const World::Profiling::Telemetry::StatsSnapshot snapshot =
				World::Profiling::Telemetry::GetStats();
			std::ostringstream out;
			out << "{\"collected\":" << (snapshot.Memory.Collected ? "true" : "false")
				<< ",\"cpuTotal\":" << snapshot.Memory.CpuTotalBytes
				<< ",\"cpuPeak\":" << snapshot.Memory.CpuPeakBytes
				<< ",\"gpuResident\":" << snapshot.Memory.GpuResidentBytes << "}";
			result = out.str();
			return true;
		}		if (cmd == "log.tail")
		{
			const size_t count = args.count("count") ? static_cast<size_t>(std::strtoul(arg("count").c_str(), nullptr, 10)) : 40;
			result = JoinLines(Log::RecentLines(count ? count : 40));
			return true;
		}
		if (cmd == "ops.tail")
		{
			const size_t count = args.count("count") ? static_cast<size_t>(std::strtoul(arg("count").c_str(), nullptr, 10)) : 40;
			const std::vector<Wui::WuiOpRecord>& records = m_WuiContext.Ops().Records();
			const size_t begin = records.size() > count ? records.size() - count : 0;
			std::vector<std::string> lines;
			for (size_t i = begin; i < records.size(); ++i)
			{
				const Wui::WuiOpRecord& record = records[i];
				lines.push_back("#" + std::to_string(record.Seq) + " f" + std::to_string(record.Frame) + " "
					+ record.Category + "/" + record.Action + " " + record.Target + " " + record.Detail);
			}
			result = JoinLines(lines);
			return true;
		}
				if (cmd == "input.list_actions")
		{
			std::ostringstream json;
			json << "{\"actions\":[";
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
			{
				const auto& actions = app->Input().GetMap().Actions();
				for (std::size_t i = 0; i < actions.size(); ++i)
				{
					if (i) json << ",";
					json << "{\"name\":\"" << actions[i].Name << "\",\"type\":" << static_cast<int>(actions[i].ValueType) << "}";
				}
			}
			json << "]}";
			result = json.str();
			return true;
		}
		if (cmd == "input.inject")
		{
			const std::string actionName = arg("action");
			const uint32_t player = args.count("player") ? static_cast<uint32_t>(std::atoi(arg("player").c_str())) : 0;
			const float val = args.count("value") ? static_cast<float>(std::atof(arg("value").c_str())) : 1.0f;
			if (actionName.empty())
			{
				error = "missing required 'action' parameter";
				return false;
			}
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
			{
				const World::NameId actionId = World::StringPool::Get().InternName(actionName);
				if (!app->Input().GetMap().FindAction(actionId))
				{
					error = "unknown action '" + actionName + "'";
					return false;
				}
				const uint32_t frames = args.count("frames")
					? static_cast<uint32_t>(std::atoi(arg("frames").c_str())) : 1u;
				app->Input().InjectAction(player, actionId, val, frames == 0 ? 1u : frames);
				result = "{\"injected\":true,\"action\":\"" + actionName + "\"}";
				return true;
			}
			error = "GameApp not active";
			return false;
		}
		if (cmd == "input.record.start")
		{
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError.empty() ? "missing path parameter" : pathError;
				return false;
			}
			if (m_PlayHost.StartRecording(path))
			{
				result = "{\"recording\":true,\"path\":\"" + JsonEscape(path.string()) + "\"}";
				return true;
			}
			error = "failed to start recording";
			return false;
		}
		if (cmd == "input.record.stop")
		{
			std::string saveErr;
			if (m_PlayHost.StopRecording(&saveErr))
			{
				result = "{\"recording\":false}";
				return true;
			}
			error = "failed to stop recording: " + saveErr;
			return false;
		}
		if (cmd == "input.replay")
		{
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError.empty() ? "missing path parameter" : pathError;
				return false;
			}
			std::string repErr;
			if (!m_PlayHost.StartReplay(path, &repErr))
			{
				error = "failed to start replay: " + repErr;
				return false;
			}
			result = "{\"replaying\":true,\"path\":\"" + JsonEscape(path.string()) + "\"}";
			return true;
		}
		if (cmd == "input.validate")
		{
			std::ostringstream json;
			json << "{\"valid\":true,\"conflicts\":[";
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
			{
				const auto& map = app->Input().GetMap();
				bool first = true;
				for (const auto& action : map.Actions())
				{
					for (const auto& binding : action.Bindings)
					{
						Gameplay::RemapConflict conflict;
						if (Gameplay::InputRemapManager::Get().HasConflict(binding, action.Id, &conflict))
						{
							if (!first) json << ",";
							first = false;
							json << "{\"action\":\"" << JsonEscape(action.Name)
								 << "\",\"conflicts_with\":\"" << JsonEscape(conflict.ActionName) << "\"}";
						}
					}
				}
			}
			json << "]}";
			result = json.str();
			return true;
		}
		if (cmd == "ui.tree")
		{
			result = Wui::WuiAccessibility::Get().Serialize();
			return true;
		}
		if (cmd == "ui.windows")
		{
			result = m_Shell.AiWindowRectsJson();
			return true;
		}
		if (cmd == "ui.popup")
		{
			const std::string name = arg("name");
			m_Shell.WuiContextRef().OpenPopup(Wui::HashId(name.c_str()));
			result = "opened popup " + name;
			return true;
		}
		if (cmd == "ui.invoke")
		{
			std::string message;
			const Wui::WuiAccessNode* node = resolveNode(message);
			if (!node)
			{
				error = message;
				return false;
			}
			const glm::vec2 center { node->HitRect.X + node->HitRect.W * 0.5f, node->HitRect.Y + node->HitRect.H * 0.5f };
			int button = 0;
			if (args.count("button"))
				button = std::atoi(arg("button").c_str());
			if (button < 0 || button > 2)
				button = 0;
			const bool ctrl = args.count("ctrl") && arg("ctrl") == "1";
			const bool shift = args.count("shift") && arg("shift") == "1";
			if (!Wui::WuiScriptedInput::Get().QueueInvoke(*node, button, ctrl, shift))
			{
				error = "target is stale, clipped or unavailable. Refresh ui.tree";
				return false;
			}
			result = "queued " + node->Kind + " '" + node->Label + "' at ("
				+ std::to_string(static_cast<int>(center.x)) + "," + std::to_string(static_cast<int>(center.y))
				+ ") window=" + node->Window;
			return true;
		}
		//   {"cmd":"ui.wheel","window":"main","x":640,"y":400,"delta":2}
		if (cmd == "ui.wheel")
		{
			std::string windowKey = args.count("window") ? arg("window") : "main";
			glm::vec2 position { 0.0f, 0.0f };
			if (args.count("x") || args.count("y"))
			{
				position.x = args.count("x") ? std::strtof(arg("x").c_str(), nullptr) : 0.0f;
				position.y = args.count("y") ? std::strtof(arg("y").c_str(), nullptr) : 0.0f;
			}
			else
			{
				std::string message;
				const Wui::WuiAccessNode* node = resolveNode(message);
				if (!node)
				{
					error = message.empty() ? "ui.wheel needs id/label or x/y" : message;
					return false;
				}
				position = { node->HitRect.X + node->HitRect.W * 0.5f, node->HitRect.Y + node->HitRect.H * 0.5f };
				windowKey = node->Window;
			}
			const float delta = args.count("delta") ? std::strtof(arg("delta").c_str(), nullptr) : 1.0f;
			Wui::WuiScriptedInput::Get().QueueWheel(windowKey, position, delta);
			result = "queued wheel " + std::to_string(delta) + " at ("
				+ std::to_string(static_cast<int>(position.x)) + "," + std::to_string(static_cast<int>(position.y))
				+ ") window=" + windowKey;
			return true;
		}
// ----------------------------------------------------------------------------
		//   {"cmd":"ui.mouse.move","x":..,"y":..}
		//   {"cmd":"ui.mouse.release","x":..,"y":..,"button":"left"}
		//
		if (cmd == "ui.mouse.press" || cmd == "ui.mouse.move" || cmd == "ui.mouse.release")
		{
			ScriptedMouseState& mouse = ScriptedMouse();
			const std::string action = cmd.substr(std::string("ui.mouse.").size());
			const std::string windowKey = args.count("window") ? arg("window")
				: (mouse.Window.empty() ? std::string("main") : mouse.Window);
			std::string resolveError;
			HWND hwnd = ResolveInjectionWindow(windowKey, arg("title"), &resolveError);
			if (!hwnd)
			{
				error = resolveError;
				return false;
			}
			const bool anyHeld = mouse.Held[0] || mouse.Held[1] || mouse.Held[2];
			if (anyHeld && (mouse.Window != windowKey || mouse.Handle != hwnd))
			{
				error = "another button is still held on window '" + mouse.Window
					+ "'; release it before injecting into '" + windowKey + "'";
				return false;
			}
			int button = 0;
			if (!ParseMouseButton(arg("button"), mouse.LastButton, &button, &error))
				return false;
			glm::vec2 position = mouse.Last;
			const bool hasCoords = args.count("x") || args.count("y");
			if (hasCoords)
			{
				if (args.count("x")) position.x = std::strtof(arg("x").c_str(), nullptr);
				if (args.count("y")) position.y = std::strtof(arg("y").c_str(), nullptr);
			}
			if (action != "release" && !hasCoords)
			{
				error = "ui.mouse." + action + " needs x/y (design units, window client coords)";
				return false;
			}
			const glm::vec2 physical = ToPhysicalPixels(position);
			const std::string where = "(" + std::to_string(static_cast<int>(position.x)) + ","
				+ std::to_string(static_cast<int>(position.y)) + ") design ≈ ("
				+ std::to_string(static_cast<int>(physical.x)) + ","
				+ std::to_string(static_cast<int>(physical.y)) + ") px window=" + windowKey;
			if (action == "press")
			{
				if (!PostMouseMessage(hwnd, WM_MOUSEMOVE, ButtonMaskFor(mouse), physical, &error))
					return false;
				const WPARAM ownMask = button == 1 ? MK_RBUTTON : (button == 2 ? MK_MBUTTON : MK_LBUTTON);
				const UINT message = button == 1 ? WM_RBUTTONDOWN : (button == 2 ? WM_MBUTTONDOWN : WM_LBUTTONDOWN);
				if (!PostMouseMessage(hwnd, message, ButtonMaskFor(mouse) | ownMask, physical, &error))
					return false;
				mouse.Held[button] = true;
				mouse.LastButton = button;
				mouse.Last = position;
				mouse.Window = windowKey;
				mouse.Handle = hwnd;
				result = "pressed " + std::string(ButtonName(button)) + " at " + where;
				return true;
			}
			if (action == "move")
			{
				if (!PostMouseMessage(hwnd, WM_MOUSEMOVE, ButtonMaskFor(mouse), physical, &error))
					return false;
				mouse.Last = position;
				result = "moved to " + where + (anyHeld ? " (button held)" : " (hover)");
				return true;
			}
			if (!mouse.Held[button])
			{
				result = std::string(ButtonName(button)) + " is not held (no-op) at " + where;
				return true;
			}
			mouse.Held[button] = false;
			const UINT message = button == 1 ? WM_RBUTTONUP : (button == 2 ? WM_MBUTTONUP : WM_LBUTTONUP);
			if (!PostMouseMessage(hwnd, WM_MOUSEMOVE, ButtonMaskFor(mouse) | ButtonMaskOf(button), physical,
				&error))
				return false;
			if (!PostMouseMessage(hwnd, message, ButtonMaskFor(mouse), physical, &error))
				return false;
			mouse.Last = position;
			result = "released " + std::string(ButtonName(button)) + " at " + where;
			if (!(mouse.Held[0] || mouse.Held[1] || mouse.Held[2]))
			{
				mouse.Window.clear();
				mouse.Handle = nullptr;
			}
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "ui.type")
		{
			std::string message;
			const Wui::WuiAccessNode* node = resolveNode(message);
			if (!node)
			{
				error = message;
				return false;
			}
			if (node->Kind != "editor" && node->Kind != "text-field")
			{
				error = "node is not a text input: " + node->Kind;
				return false;
			}
			const std::string text = arg("text");
			if (text.empty())
			{
				error = "ui.type needs text";
				return false;
			}
			if (!Wui::WuiScriptedInput::Get().QueueInvoke(*node))
			{
				error = "text target unavailable. Refresh ui.tree";
				return false;
			}
			Wui::WuiScriptedInput::Get().QueueType(node->Window, text);
			result = "queued type " + std::to_string(Utf8CodepointCount(text)) + " chars into "
				+ node->Kind + " '" + node->Label + "' window=" + node->Window;
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "ui.key")
		{
			std::string message;
			const Wui::WuiAccessNode* node = resolveNode(message);
			if (!node)
			{
				error = message;
				return false;
			}
			const std::string keyName = arg("key");
			uint32_t keyCode = 0;
			if (keyName == "Up") keyCode = KeyCodes::Up;
			else if (keyName == "Down") keyCode = KeyCodes::Down;
			else if (keyName == "Left") keyCode = KeyCodes::Left;
			else if (keyName == "Right") keyCode = KeyCodes::Right;
			else if (keyName == "Home") keyCode = KeyCodes::Home;
			else if (keyName == "End") keyCode = KeyCodes::End;
			else if (keyName == "PageUp") keyCode = KeyCodes::PageUp;
			else if (keyName == "PageDown") keyCode = KeyCodes::PageDown;
			else if (keyName == "Enter") keyCode = KeyCodes::Enter;
			else if (keyName == "Tab") keyCode = KeyCodes::Tab;
			else if (keyName == "Escape") keyCode = KeyCodes::Escape;
			else if (keyName == "Backspace") keyCode = KeyCodes::Backspace;
			else if (keyName == "Delete") keyCode = KeyCodes::Delete;
			else if (keyName == "Space") keyCode = KeyCodes::Space;
			else if (keyName.size() == 1 && keyName[0] >= 'A' && keyName[0] <= 'Z')
				keyCode = static_cast<uint32_t>(KeyCodes::A) + static_cast<uint32_t>(keyName[0] - 'A');
			else if (keyName.size() == 1 && keyName[0] >= '0' && keyName[0] <= '9')
				keyCode = static_cast<uint32_t>(KeyCodes::D0) + static_cast<uint32_t>(keyName[0] - '0');
			else
			{
				error = "unknown key: " + keyName + " (Up/Down/Left/Right/Home/End/PageUp/PageDown/Enter/Tab/Escape/Backspace/Delete/Space/A-Z/0-9)";
				return false;
			}
			const auto flag = [&args](const char* name)
			{
				if (!args.count(name))
					return false;
				const std::string value = args.at(name);
				return value == "1" || value == "true" || value == "yes";
			};
			const bool ctrl = flag("ctrl");
			const bool shift = flag("shift");
			const int holdFrames = args.count("frames") ? std::max(0, std::atoi(arg("frames").c_str())) : 0;
			Wui::WuiScriptedInput::Get().QueueKey(node->Window, keyCode, ctrl, shift, holdFrames);
			result = "queued key " + keyName + (ctrl ? " +Ctrl" : "") + (shift ? " +Shift" : "")
				+ (holdFrames > 0 ? (" (held " + std::to_string(holdFrames) + " frames)") : "")
				+ " to " + node->Kind + " '" + node->Label + "' window=" + node->Window;
			return true;
		}
		if (cmd == "ui.open")
		{
			std::string panel = arg("panel");
			if (panel.empty())
			{
				error = "missing panel";
				return false;
			}
			if (panel.rfind("vfx:", 0) == 0 || panel.find(".wvfx") != std::string::npos || panel.find(".wparticle") != std::string::npos)
			{
				std::string vfxPath = (panel.rfind("vfx:", 0) == 0) ? panel.substr(4) : panel;
				m_Shell.OpenParticleEditor(vfxPath);
				result = "opened " + panel;
				return true;
			}
			panel = normalizePanel(panel);
			if (!m_Shell.AiActivatePanel(panel, &error)) return false;
			error.clear();
			result = "opened " + panel;
			return true;
		}
		if (cmd == "asset.locate")
		{
			std::string p = arg("path");
			if (p.empty())
			{
				error = "missing path";
				return false;
			}
			if (m_Shell.RevealAsset(p))
			{
				result = "located " + p;
				return true;
			}
			error = "failed to locate asset " + p;
			return false;
		}
		if (cmd == "ui.toggle" || cmd == "ui.close")
		{
			const std::string panel = normalizePanel(arg("panel"));
			if (panel.empty())
			{
				error = "missing panel";
				return false;
			}
			const bool close = cmd == "ui.close";
			if (!(close ? m_Shell.AiClosePanel(panel) : m_Shell.AiTogglePanel(panel)))
			{
				error = "cannot " + cmd + " panel '" + panel + "' (unavailable or waiting for confirmation)";
				return false;
			}
			result = (close ? "closed " : "toggled ") + panel;
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "ui.detach" || cmd == "ui.attach")
		{
			const std::string panel = normalizePanel(arg("panel"));
			if (panel.empty())
			{
				error = "missing panel";
				return false;
			}
			std::string message;
			const bool ok = cmd == "ui.detach"
				? m_Shell.AiDetachPanel(panel, &message)
				: m_Shell.AiAttachPanel(panel, &message);
			if (!ok)
			{
				error = message.empty() ? ("cannot " + cmd + " panel '" + panel + "'") : message;
				return false;
			}
			result = message;
			return true;
		}
		if (cmd == "ui.focus")
		{
			const std::string panel = normalizePanel(arg("panel"));
			m_Shell.FocusIndependentWindow(panel);
			result = "focused " + panel;
			return true;
		}
		if (cmd == "ui.activate")
		{
			const std::string panel = normalizePanel(arg("panel"));
			std::string message;
			if (!m_Shell.AiActivatePanel(panel, &message))
			{
				error = message.empty() ? ("cannot activate panel '" + panel + "'") : message;
				return false;
			}
			result = message;
			return true;
		}
		if (cmd == "ui.resize")
		{
			const std::string panel = normalizePanel(arg("panel"));
			const float width = static_cast<float>(std::atof(arg("width", "0").c_str()));
			const float height = static_cast<float>(std::atof(arg("height", "0").c_str()));
			if (panel.empty() || width <= 0.0f || height <= 0.0f)
			{
				error = "ui.resize needs panel, width, height";
				return false;
			}
			if (!m_Shell.AiResizeWindow(panel, width, height))
			{
				error = "no visible independent window for panel '" + panel + "'";
				return false;
			}
			result = "resized " + panel + " to " + std::to_string(static_cast<int>(width)) + "x"
				+ std::to_string(static_cast<int>(height));
			return true;
		}
		if (cmd == "ui.layout.get")
		{
			result = m_Shell.AiLayoutJson();
			return true;
		}
		if (cmd == "capture.screen")
		{
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError;
				return false;
			}
			Renderer::RequestPresentCapture(nullptr, path,
				Application::Get().GetWindow().GetWidth(), Application::Get().GetWindow().GetHeight());
			result = "queued (written at end of frame): " + path.string();
			return true;
		}
		if (cmd == "capture.scene")
		{
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError;
				return false;
			}
			if (!m_SceneRenderer)
			{
				error = "no scene renderer";
				return false;
			}
			m_SceneRenderer->CaptureFrame(path);
			result = path.string();
			return true;
		}
		if (cmd == "capture.float")
		{
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError;
				return false;
			}
			const std::string panel = normalizePanel(arg("panel"));
			if (!m_Shell.AiRequestFloatCapture(panel, path.string()))
			{
				error = "no visible independent window for panel '" + panel + "'";
				return false;
			}
			result = "queued (written next frame): " + path.string();
			return true;
		}
		if (cmd == "capture.texture")
		{
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError;
				return false;
			}
			const std::string kind = arg("kind", "material-preview");
			if (kind != "material-preview" && kind != "model-preview" && kind != "mesh-preview" && kind != "vfx-preview" && kind != "particle-preview")
			{
				error = "unsupported texture kind '" + kind + "' (supported: material-preview, model-preview, vfx-preview)";
				return false;
			}
			std::string panel = arg("panel");
			if (panel.empty())
			{
				if (kind == "vfx-preview" || kind == "particle-preview")
					panel = "particle_editor";
				else
				{
					error = "missing panel (e.g. material:materials/glass_red.wmat)";
					return false;
				}
			}
			else
			{
				panel = normalizePanel(panel);
			}
			if (!m_Shell.AiRequestPreviewCapture(panel, path.string()))
			{
				error = "panel '" + panel + "' has no material preview";
				return false;
			}
			result = "queued (written next frame): " + path.string();
			return true;
		}
		if (cmd == "quit")
		{
			// Interactive exits follow exactly the same guard as File > Exit.
			// A disposable headless harness has no operator to answer a modal.
			const char* headless = std::getenv("WLD_HEADLESS");
			if (!headless || !*headless || std::string(headless) == "0")
			{
				CloseAction();
				result = "close requested";
				return true;
			}
			if (!UiDocumentSession::PendingForProject(Paths::ProjectDir()).empty() ||
				!UiDocumentSession::PendingForProject(Paths::AssetRoot()).empty())
			{
				error = "Save or discard pending UI drafts in the designer before quitting.";
				return false;
			}
			if (m_Shell.InterceptClothExit())
			{
				error = "Resolve the unsaved asset confirmation before quitting.";
				return false;
			}
			result = "closing";
			Application::Get().Close();
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "scene.list")
		{
			std::ostringstream out;
			out << "[";
			bool first = true;
			if (m_ActiveScene)
			{
				const Scene& scene = *m_ActiveScene;
				const entt::registry& registry = scene.GetRegistry();
				for (auto handle : registry.view<TagComponent>())
				{
					if (!first)
						out << ",";
					first = false;
					out << "{\"handle\":" << static_cast<uint32_t>(handle)
						<< ",\"name\":\"" << JsonEscape(StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag)) << "\""
						<< ",\"selected\":" << (handle == static_cast<entt::entity>(m_SelectedEntity) ? "true" : "false")
						<< "}";
				}
			}
			out << "]";
			result = out.str();
			return true;
		}
		if (cmd == "scene.select")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}
			Entity target;
			if (!arg("handle").empty())
			{
				target = Entity(m_ActiveScene.get(),
					static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10)));
			}
			else if (!arg("name").empty())
			{
				auto& registry = m_ActiveScene->GetRegistry();
				for (auto handle : registry.view<TagComponent>())
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
					{
						target = Entity(m_ActiveScene.get(), handle);
						break;
					}
			}
			if (!target.IsValid())
			{
				error = "entity not found (need handle=<id> or name=<tag>); call scene.list first";
				return false;
			}
			m_Shell.SetSelectedEntity(target);
			m_SelectedEntity = target;
			result = "selected handle=" + std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(target)));
			return true;
		}
		if (cmd == "scene.get")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}
			Entity target = m_SelectedEntity;
			if (!arg("handle").empty())
				target = Entity(m_ActiveScene.get(),
					static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10)));
			else if (!arg("name").empty())
			{
				target = Entity {};
				const Scene& scene = *m_ActiveScene;
				const entt::registry& registry = scene.GetRegistry();
				for (auto handle : registry.view<TagComponent>())
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
					{
						target = Entity(m_ActiveScene.get(), handle);
						break;
					}
			}
			if (!target.IsValid())
			{
				error = "entity not found (need handle=/name=, or select one first)";
				return false;
			}
			const Scene& sceneRef = *m_ActiveScene;
			const entt::registry& registry = sceneRef.GetRegistry();
			const entt::entity handle = static_cast<entt::entity>(target);
			std::ostringstream out;
			out << "{\"handle\":" << static_cast<uint32_t>(handle);
			if (const auto* tag = registry.try_get<TagComponent>(handle))
				out << ",\"name\":\"" << JsonEscape(StringPool::Get().NameOf(tag->Tag)) << "\"";
			if (const auto* transform = registry.try_get<TransformComponent>(handle))
			{
				const glm::vec3 location = transform->Location;
				const glm::vec3 rotation = transform->GetEulerAngles();
				const glm::vec3 scale = transform->Scale;
				out << ",\"location\":[" << location.x << "," << location.y << "," << location.z << "]"
					<< ",\"rotation\":[" << rotation.x << "," << rotation.y << "," << rotation.z << "]"
					<< ",\"scale\":[" << scale.x << "," << scale.y << "," << scale.z << "]";
			}
			if (const auto* mesh = registry.try_get<MeshRendererComponent>(handle))
				out << ",\"primitive\":\"" << PrimitiveShapeName(mesh->Primitive) << "\""
					<< ",\"material\":\"" << JsonEscape(StringPool::Get().PathOf(mesh->Material.Path)) << "\""
					<< ",\"color\":[" << mesh->Color.r << "," << mesh->Color.g << ","
					<< mesh->Color.b << "," << mesh->Color.a << "]";
			if (!arg("component").empty())
			{
				const std::string componentName = arg("component");
				const Schema::SchemaRegistry& schemas = sceneRef.GetContext().Schemas();
				const Schema::TypeSchema* schema = FindComponentSchema(schemas, componentName);
				if (!schema)
				{
					error = "no component type '" + componentName
						+ "' (use the full type id, its short name, or its display name)";
					return false;
				}
				if (!schema->Storage)
				{
					error = "component '" + schema->Id.Name
						+ "' is schema-only (no storage) and cannot live on an entity";
					return false;
				}
				const auto* storage = registry.storage(schema->Storage->ComponentId);
				const void* instance = storage && storage->contains(handle)
					? storage->value(handle) : nullptr;
				if (!instance)
				{
					error = "entity does not have component '" + componentName + "'";
					return false;
				}
				const std::string fieldName = arg("property");
				out << ",\"component\":{\"type\":\"" << JsonEscape(schema->Id.Name) << "\"";
				if (fieldName.empty())
				{
					out << ",\"fields\":{";
					bool firstField = true;
					for (const Schema::FieldSchema& field : schema->Fields)
					{
						const Schema::Value value = Schema::ReadSchemaField(field, instance);
						if (std::holds_alternative<std::monostate>(value))
							continue;
						if (!firstField)
							out << ",";
						firstField = false;
						out << "\"" << JsonEscape(field.Name) << "\":" << SchemaValueToJson(value);
					}
					out << "}";
				}
				else
				{
					const Schema::FieldSchema* field = FindComponentField(*schema, fieldName);
					if (!field)
					{
						error = "component '" + schema->Id.Name + "' has no field '" + fieldName + "'";
						return false;
					}
					out << ",\"field\":\"" << JsonEscape(field->Name) << "\",\"value\":"
						<< SchemaValueToJson(Schema::ReadSchemaField(*field, instance));
				}
				out << "}";
			}
			out << "}";
			result = out.str();
			return true;
		}
		if (cmd == "scene.set")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}
			if (m_SceneState != SceneState::Edit)
			{
				error = "scene is read-only in Play/Simulate; exit Play first";
				return false;
			}
			Entity target = m_SelectedEntity;
			if (!arg("handle").empty())
				target = Entity(m_ActiveScene.get(),
					static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10)));
			else if (!arg("name").empty())
			{
				auto& registry = m_ActiveScene->GetRegistry();
				target = Entity {};
				for (auto handle : registry.view<TagComponent>())
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
					{
						target = Entity(m_ActiveScene.get(), handle);
						break;
					}
			}
			if (!target.IsValid())
			{
				error = "entity not found (need handle=/name=, or select one first)";
				return false;
			}
			const std::string property = arg("property");
			const std::string value = arg("value");
			// A cloth bound to a mesh can override its material independently.
			// Explicit cloth fields must never fall through to scene shortcuts.
			const bool clothField = Ai::ClothCommands::IsCloth(arg("component"));
			auto& registry = m_ActiveScene->GetRegistry();
			const entt::entity handle = static_cast<entt::entity>(target);
			if (!clothField && property == "Tag")
			{
				if (auto* tag = registry.try_get<TagComponent>(handle))
				{
					tag->Tag = StringPool::Get().InternName(value);
					MarkDocumentDirty();
					result = "Tag='" + value + "'";
					return true;
				}
			}
			if (auto* transform = registry.try_get<TransformComponent>(handle); transform && !clothField)
			{
				glm::vec3 vector { 0.0f };
				if (property == "Location" || property == "Rotation" || property == "Scale")
				{
					if (!ParseFloat3(value, &vector))
					{
						error = "value must be 'x,y,z'";
						return false;
					}
					if (property == "Location")
						transform->SetLocation(vector);
					else if (property == "Rotation")
						transform->SetRotation(vector);
					else
						transform->SetScale(vector);
					MarkDocumentDirty();
					result = property + "=(" + value + ")";
					return true;
				}
			}
			if (auto* mesh = registry.try_get<MeshRendererComponent>(handle); mesh && !clothField)
			{
				if (property == "Material")
				{
					mesh->Material = AssetRef { value.empty() ? PathId() : StringPool::Get().InternPath(value), AssetId() };
					MarkDocumentDirty();
					result = "Material='" + value + "'";
					return true;
				}
				if (property == "Primitive")
				{
					if (!ParsePrimitiveShape(value, &mesh->Primitive))
					{
						error = "Primitive must be Cube/Sphere/Plane or 0/1/2";
						return false;
					}
					MarkDocumentDirty();
					result = std::string("Primitive='") + PrimitiveShapeName(mesh->Primitive) + "'";
					return true;
				}
				if (property == "Color")
				{
					glm::vec3 rgb { 1.0f };
					if (!ParseFloat3(value, &rgb))
					{
						error = "value must be 'r,g,b'";
						return false;
					}
					mesh->Color = glm::vec4 { rgb, 1.0f };
					MarkDocumentDirty();
					result = "Color=(" + value + ")";
					return true;
				}
			}
			if (!arg("component").empty())
			{
				const std::string componentName = arg("component");
				if (property.empty())
				{
					error = "scene.set with component=<type> needs property=<field> and value=<text>";
					return false;
				}
				Schema::SchemaRegistry& schemas = m_ActiveScene->GetContext().Schemas();
				const Schema::TypeSchema* schema = FindComponentSchema(schemas, componentName);
				if (!schema)
				{
					error = "no component type '" + componentName
						+ "' (use the full type id, its short name, or its display name)";
					return false;
				}
				if (!schema->Storage)
				{
					error = "component '" + schema->Id.Name
						+ "' is schema-only (no storage) and cannot live on an entity";
					return false;
				}
				auto* storage = registry.storage(schema->Storage->ComponentId);
				void* instance = storage && storage->contains(handle) ? storage->value(handle) : nullptr;
				if (!instance)
				{
					error = "entity does not have component '" + componentName
						+ "' (add it first, e.g. from the properties panel)";
					return false;
				}
				const Schema::FieldSchema* field = FindComponentField(*schema, property);
				if (!field)
				{
					error = "component '" + schema->Id.Name + "' has no field '" + property + "'";
					return false;
				}
				Schema::Value parsed;
				std::string parseError;
				const bool parsedOk = Ai::ClothCommands::IsCloth(schema->Id.Name) && field->K != Schema::Kind::Asset
					? Ai::ClothCommands::ParseNumericField(*field, value, parsed, parseError)
					: ParseSchemaFieldValue(*field, value, &parsed, &parseError);
				if (!parsedOk)
				{
					error = parseError.empty()
						? ("field '" + field->Name + "' rejected the value") : parseError;
					return false;
				}
				if (!Schema::WriteSchemaField(*field, instance, parsed))
				{
					error = "field '" + field->Name + "' write rejected by '" + schema->Id.Name + "'";
					return false;
				}
				MarkDocumentDirty();
				result = "component " + schema->Id.Name + "." + field->Name + "=" + value;
				return true;
			}
			error = "unsupported property '" + property
				+ "' (Tag/Location/Rotation/Scale/Material/Primitive/Color; "
				"or pass component=<type> [property=<field>] for any schema component)";
			return false;
		}
// ----------------------------------------------------------------------------
		if (cmd == "project.cook_preview")
		{
			if (!s_InEditorCommandDispatch)
				return Ai::CommandRegistry::Get().Dispatch(cmd, args, result, error);
			namespace fs = std::filesystem;
			const auto project = m_Shell.CurrentProjectRoot();
			if (project.empty() || m_LauncherMode || m_ShowProjectLauncher || m_SceneState != SceneState::Edit ||
				m_Shell.IsReadOnlyMode() || m_WuiContext.Modal() || m_CookPreview.Open || m_ShowCookingProgress)
			{
				error = "Publish preview requires an editable project with no active dialog.";
				return false;
			}
			// Replace only the native folder picker. The normal confirmation and
			// the cooker's final destination and inventory checks are still required.
			try
			{
				const auto relative = fs::u8path(arg("path"));
				error = "Expected a project-relative build/<folder> path without links or traversal.";
				if (relative.empty() || relative.has_root_path() || *relative.begin() != "build" ||
					relative.parent_path().empty() || !relative.has_filename())
					return false;
				auto destination = fs::canonical(project);
				for (const auto& part : relative)
				{
					const auto name = part.u8string();
					if (name.empty() || static_cast<unsigned char>(name.back()) <= ' ' ||
						!Editor::ProjectScaffolder::ValidateProjectName(name).empty())
						return false;
					destination /= part;
#ifdef WLD_PLATFORM_WINDOWS
					const auto flags = ::GetFileAttributesW(destination.c_str());
					if (flags == INVALID_FILE_ATTRIBUTES)
					{
						const auto code = ::GetLastError();
						if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) return false;
					}
					else if ((flags & FILE_ATTRIBUTE_REPARSE_POINT) || !(flags & FILE_ATTRIBUTE_DIRECTORY))
						return false;
#endif
				}
				if (fs::weakly_canonical(destination) != destination || Ai::IsUiSourceTarget(destination))
					return false;
				StartCooking(destination.u8string());
				if (!m_CookPreview.Open)
				{
					error = "A publish operation is already running.";
					return false;
				}
				error.clear();
				result = "{\"path\":\"" + JsonEscape(destination.generic_u8string()) + "\"}";
				return true;
			}
			catch (const std::exception& ex)
			{
				error = std::string("Cannot preview publish destination: ") + ex.what();
				return false;
			}
		}
		if (cmd == "project.new")
		{
			m_Shell.AiPrefillNewProject(args.count("name") ? arg("name") : std::string(),
				args.count("location") ? arg("location") : std::string());
			std::string message;
			if (!m_Shell.AiOpenNewProjectWizard(arg("template"), &message))
			{
				error = message.empty() ? "cannot open the new-project wizard" : message;
				return false;
			}
			if (args.count("create") && arg("create") == "1")
			{
				std::string createMessage;
				if (!m_Shell.AiCreateQueuedProject(&createMessage))
				{
					error = createMessage.empty() ? "project creation failed" : createMessage;
					return false;
				}
				result = createMessage;
				return true;
			}
			result = message;
			return true;
		}

// ----------------------------------------------------------------------------
		if (cmd == "scene.create_entity" || cmd == "scene.create.entity")
		{
			if (!m_ActiveScene) { error = "no active scene"; return false; }
			if (m_SceneState != SceneState::Edit) { error = "scene is read-only in Play/Simulate; exit Play first"; return false; }
			std::string name = arg("name");
			if (name.empty()) name = "Entity";
			glm::vec3 location { 0.0f }, rotation { 0.0f }, scale { 1.0f };
			if (!arg("location").empty() && !ParseFloat3(arg("location"), &location)) { error = "location must be 'x,y,z'"; return false; }
			if (!arg("rotation").empty() && !ParseFloat3(arg("rotation"), &rotation)) { error = "rotation must be 'x,y,z'"; return false; }
			if (!arg("scale").empty() && !ParseFloat3(arg("scale"), &scale)) { error = "scale must be 'x,y,z'"; return false; }

			Entity entity = m_ActiveScene->CreateEntityShell(name);
			entity.AddComponent<TransformComponent>(location, rotation, scale);
			MarkDocumentDirty();
			m_Shell.SetSelectedEntity(entity);
			m_SelectedEntity = entity;

			std::ostringstream out;
			out << "{\"handle\":" << static_cast<uint32_t>(static_cast<entt::entity>(entity))
				<< ",\"name\":\"" << JsonEscape(name) << "\"}";
			result = out.str();
			return true;
		}
		if (cmd == "scene.delete_entity")
		{
			if (!m_ActiveScene) { error = "no active scene"; return false; }
			if (m_SceneState != SceneState::Edit) { error = "scene is read-only in Play/Simulate; exit Play first"; return false; }
			Entity target {};
			if (!arg("handle").empty())
				target = Entity(m_ActiveScene.get(), static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10)));
			else if (!arg("name").empty())
			{
				auto& registry = m_ActiveScene->GetRegistry();
				for (auto handle : registry.view<TagComponent>())
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
					{
						target = Entity(m_ActiveScene.get(), handle);
						break;
					}
			}
			if (!target.IsValid()) { error = "entity not found (need handle= or name=)"; return false; }
			Entity::DestroyEntity(m_ActiveScene.get(), target);
			m_ActiveScene->FlushStructuralChanges();
			m_SelectedEntity = Entity {};
			MarkDocumentDirty();
			result = "deleted entity";
			return true;
		}
		if (cmd == "scene.add_component")
		{
			if (!m_ActiveScene) { error = "no active scene"; return false; }
			if (m_SceneState != SceneState::Edit) { error = "scene is read-only in Play/Simulate; exit Play first"; return false; }
			Entity target {};
			if (!arg("handle").empty())
				target = Entity(m_ActiveScene.get(), static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10)));
			else if (!arg("name").empty())
			{
				auto& registry = m_ActiveScene->GetRegistry();
				for (auto handle : registry.view<TagComponent>())
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
					{
						target = Entity(m_ActiveScene.get(), handle);
						break;
					}
			}
			if (!target.IsValid()) { error = "entity not found (need handle= or name=)"; return false; }

			const std::string componentName = arg("component");
			if (componentName.empty()) { error = "missing component"; return false; }
			const Schema::TypeSchema* schema = FindComponentSchema(m_ActiveScene->GetContext().Schemas(), componentName);
			if (!schema || !schema->Storage) { error = "unknown component type: " + componentName; return false; }
			if (target.HasComponent(schema->Storage->ComponentId))
			{
				result = "already present: " + schema->Id.Name;
				return true;
			}
			target.AddComponent(schema->Storage->ComponentId);
			MarkDocumentDirty();
			result = "added " + schema->Id.Name;
			return true;
		}
		if (cmd == "scene.remove_component")
		{
			if (!m_ActiveScene) { error = "no active scene"; return false; }
			if (m_SceneState != SceneState::Edit) { error = "scene is read-only in Play/Simulate; exit Play first"; return false; }
			Entity target {};
			if (!arg("handle").empty())
				target = Entity(m_ActiveScene.get(), static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10)));
			else if (!arg("name").empty())
			{
				auto& registry = m_ActiveScene->GetRegistry();
				for (auto handle : registry.view<TagComponent>())
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
					{
						target = Entity(m_ActiveScene.get(), handle);
						break;
					}
			}
			if (!target.IsValid()) { error = "entity not found (need handle= or name=)"; return false; }

			const std::string componentName = arg("component");
			const Schema::TypeSchema* schema = FindComponentSchema(m_ActiveScene->GetContext().Schemas(), componentName);
			if (!schema || !schema->Storage) { error = "unknown component type: " + componentName; return false; }
			if (schema->Core) { error = "component '" + schema->Id.Name + "' is core and cannot be removed"; return false; }
			std::string reason;
			if (!target.CanRemoveComponent(schema->Storage->ComponentId, &reason)) { error = "cannot remove component: " + reason; return false; }
			target.RemoveComponent(schema->Storage->ComponentId);
			MarkDocumentDirty();
			result = "removed " + schema->Id.Name;
			return true;
		}
		if (cmd == "scene.create_level")
		{
			if (!m_ActiveScene) { error = "no active scene"; return false; }
			std::string levelId = arg("id").empty() ? arg("name") : arg("id");
			if (levelId.empty()) levelId = "NewLevel";
			std::filesystem::path entry;
			if (arg("path").empty())
				entry = World::Paths::AssetRoot() / "scenes" / (levelId + ".wlevel");
			else
			{
				entry = std::filesystem::u8path(arg("path"));
				if (entry.is_absolute())
				{
					// keep as-is
				}
				else if (entry.parent_path().empty())
				{
					entry = World::Paths::AssetRoot() / "scenes" / entry;
				}
				else
				{
					entry = World::Paths::ProjectDir() / entry;
				}
				if (!entry.has_extension())
					entry += ".wlevel";
			}
			std::error_code ec;
			std::filesystem::create_directories(entry.parent_path(), ec);
			std::string createError;
			if (!World::Level::LevelPackage::CreateEmpty(m_ActiveScene->GetContext(), entry, levelId, &createError))
			{
				error = createError.empty() ? "failed to create level" : createError;
				return false;
			}
			DoOpenScene(entry);
			result = "created " + entry.string();
			return true;
		}

		if (cmd == "scene.open")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			DoOpenScene(std::filesystem::path(path));
			result = "opened " + path;
			return true;
		}
		if (cmd == "scene.save")
		{
			if (arg("path").empty())
			{
				if (!SaveScene())
				{
					error = "save failed (no document path?)";
					return false;
				}
				result = "saved current document";
				return true;
			}
			std::string pathError;
			const std::filesystem::path path = ResolveCapturePath(arg("path"), &pathError);
			if (path.empty())
			{
				error = pathError;
				return false;
			}
			if (!m_Document.SaveTo(path))
			{
				error = "save failed: " + m_Document.GetLastError();
				return false;
			}
			result = "saved " + path.string();
			return true;
		}
		if (cmd == "play.enter" || cmd == "play.exit" || cmd == "play.pause" || cmd == "play.resume")
		{
			const bool playing = m_SceneState == SceneState::Play;
			if (cmd == "play.enter" && !playing)
				m_Shell.TogglePlay();
			else if (cmd == "play.exit" && playing)
				m_Shell.TogglePlay();
			else if (cmd == "play.pause" && playing && !m_ScenePaused)
				m_Shell.TogglePause();
			else if (cmd == "play.resume" && playing && m_ScenePaused)
				m_Shell.TogglePause();
			result = "playState=" + std::to_string(static_cast<int>(m_SceneState))
				+ " paused=" + (m_ScenePaused ? "true" : "false");
			return true;
		}
		if (cmd == "script.status" || cmd == "script.reload")
		{
			error = "script.status and script.reload are deprecated in pure ECS (per-entity script components have been removed; use systems in scripts/systems/*.luau)";
			return false;
		}
// ----------------------------------------------------------------------------
		if (cmd == "module.status")
		{
			result = CppModuleStatusJson();
			return true;
		}
		if (cmd == "module.unload")
		{
			std::string message;
			const bool ok = UnloadCppModule(&message);
			result = CppModuleStatusJson();
			if (!ok)
			{
				error = message.empty() ? "module unload failed" : message;
				return false;
			}
			return true;
		}
		if (cmd == "module.reload")
		{
			std::string message;
			const bool ok = ReloadCppModule(&message);
			result = CppModuleStatusJson();
			if (!ok && !GetCppModuleStatus().RolledBack)
			{
				error = message.empty() ? "module reload failed" : message;
				return false;
			}
			return true;
		}
		if (cmd == "module.build_reload")
		{
			std::string message;
			const bool ok = BuildAndReloadCppModule(&message);
			result = CppModuleStatusJson();
			if (!ok)
			{
				error = message.empty() ? "module build_reload failed" : message;
				return false;
			}
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "plugin.list" || cmd == "plugin.info" || cmd == "plugin.set_enabled")
		{
			Plugins::PluginManager* plugins = m_Shell.GetPluginManager();
			if (!plugins)
			{
				error = "Open a project first";
				return false;
			}
			const auto appendEntry = [this, plugins](std::ostringstream& out,
				const Plugins::PluginEntry& entry)
			{
				const bool disabled = m_Shell.IsPluginDisabled(entry.Manifest.Id);
				out << "{";
				out << "\"id\":\"" << JsonEscape(entry.Manifest.Id) << "\"";
				out << ",\"name\":\"" << JsonEscape(entry.Manifest.Name) << "\"";
				out << ",\"scope\":\"" << Plugins::PluginScopeName(entry.Manifest.Scope) << "\"";
				out << ",\"version\":\"" << JsonEscape(entry.Manifest.Version) << "\"";
				out << ",\"abi\":" << (entry.PluginAbi != 0 ? entry.PluginAbi : entry.Manifest.Abi);
				out << ",\"state\":\"" << Plugins::PluginStateName(entry.State) << "\"";
				out << ",\"order\":" << entry.Order;
				out << ",\"ship\":\"" << Plugins::PluginShipPolicyName(entry.Manifest.Ship) << "\"";
				out << ",\"root\":\"" << JsonEscape(entry.Manifest.Root.generic_string()) << "\"";
				out << ",\"disabled\":" << (disabled ? "true" : "false");
				out << ",\"restartPending\":"
					<< (m_Shell.PluginRestartPending(entry.Manifest.Id) ? "true" : "false");
				out << ",\"diagnostic\":\"" << JsonEscape(entry.Diagnostic) << "\"";
				out << ",\"loadError\":\""
					<< JsonEscape(m_Shell.PluginLoadError(entry.Manifest.Id)) << "\"";
				out << ",\"engineSatisfied\":" << (entry.EngineSatisfied ? "true" : "false");
				out << ",\"pendingReload\":"
					<< (plugins->HasPendingReload(entry.Manifest.Id) ? "true" : "false");
				out << "}";
			};
			if (cmd == "plugin.list")
			{
				const std::vector<Plugins::PluginEntry> entries = plugins->Entries();
				size_t loaded = 0;
				size_t rejected = 0;
				for (const Plugins::PluginEntry& entry : entries)
				{
					if (entry.State == Plugins::PluginState::Loaded)
						++loaded;
					if (entry.State == Plugins::PluginState::Rejected)
						++rejected;
				}
				std::ostringstream out;
				out << "{\"count\":" << entries.size() << ",\"loaded\":" << loaded
					<< ",\"rejected\":" << rejected << ",\"plugins\":[";
				for (size_t index = 0; index < entries.size(); ++index)
				{
					if (index > 0)
						out << ",";
					appendEntry(out, entries[index]);
				}
				out << "]}";
				result = out.str();
				return true;
			}
			if (cmd == "plugin.info")
			{
				const std::string id = arg("id");
				if (id.empty())
				{
					error = "plugin.info needs id";
					return false;
				}
				const Plugins::PluginEntry* entry = plugins->Find(id);
				if (!entry)
				{
					error = "no plugin with id '" + id + "'";
					return false;
				}
				std::ostringstream out;
				out << "{\"plugin\":";
				appendEntry(out, *entry);
				out << ",\"publisher\":\"" << JsonEscape(entry->Manifest.Publisher) << "\"";
				out << ",\"entry\":\"" << JsonEscape(entry->Manifest.Entry) << "\"";
				out << ",\"engine\":\"" << JsonEscape(entry->Manifest.Engine) << "\"";
				out << ",\"hostEngineVersion\":\"" << JsonEscape(Plugins::HostEngineVersion()) << "\"";
				out << ",\"manifest\":\""
					<< JsonEscape(entry->Manifest.ManifestPath.generic_string()) << "\"";
				out << ",\"depends\":[";
				for (size_t index = 0; index < entry->Manifest.Depends.size(); ++index)
					out << (index ? "," : "") << "\"" << JsonEscape(entry->Manifest.Depends[index]) << "\"";
				out << "],\"provides\":[";
				for (size_t index = 0; index < entry->Manifest.Provides.size(); ++index)
					out << (index ? "," : "") << "\"" << JsonEscape(entry->Manifest.Provides[index]) << "\"";
				out << "],\"overrides\":[";
				for (size_t index = 0; index < entry->Manifest.Overrides.size(); ++index)
					out << (index ? "," : "") << "\"" << JsonEscape(entry->Manifest.Overrides[index]) << "\"";
				out << "],\"exports\":[";
				for (size_t index = 0; index < entry->ExportNames.size(); ++index)
					out << (index ? "," : "") << "\"" << JsonEscape(entry->ExportNames[index]) << "\"";
				out << "]";
				const Plugins::PluginLedgerCounts ledgers = plugins->LedgerCounts(id);
				out << ",\"ledgers\":{\"schema_types\":" << ledgers.Components
					<< ",\"asset_types\":" << ledgers.AssetTypes
					<< ",\"importers\":" << ledgers.Importers
					<< ",\"editor_commands\":" << ledgers.EditorCommands
					<< ",\"editor_panels\":" << ledgers.EditorPanels
					<< ",\"script_functions\":" << ledgers.ScriptFunctions
					<< ",\"total\":" << ledgers.Total() << "}";
				out << ",\"liveInstances\":"
					<< plugins->LiveComponentInstances(id, &Application::Get().GetContext());
				out << ",\"hasPendingReload\":"
					<< (plugins->HasPendingReload(id) ? "true" : "false");
				out << ",\"loadedLibrary\":\""
					<< JsonEscape(plugins->LoadedLibraryPath(id)) << "\"";
				const Plugins::PluginManager::PluginBuildProgress progress =
					plugins->PluginBuildState(id);
				out << ",\"building\":" << (progress.Running ? "true" : "false")
					<< ",\"buildExitCode\":" << progress.ExitCode
					<< ",\"buildOutput\":\"" << JsonEscape(progress.Output) << "\"";
				out << "}";
				result = out.str();
				return true;
			}
			// plugin.set_enabled
			const std::string id = arg("id");
			const std::string enabledText = arg("enabled");
			if (id.empty() || (enabledText != "0" && enabledText != "1"))
			{
				error = "plugin.set_enabled needs id and 0|1";
				return false;
			}
			std::string message;
			if (!m_Shell.SetPluginEnabled(id, enabledText == "1", &message))
			{
				error = message.empty() ? "plugin.set_enabled failed" : message;
				return false;
			}
			result = message;
			return true;
		}
// ----------------------------------------------------------------------------
		//   plugin.reload <id> build=1
		if (cmd == "plugin.unload" || cmd == "plugin.reload")
		{
			const std::string id = arg("id");
			if (id.empty())
			{
				error = cmd + " needs id";
				return false;
			}
			Plugins::PluginManager* plugins = m_Shell.GetPluginManager();
			if (!plugins)
			{
				error = "Open a project first";
				return false;
			}
			if (cmd == "plugin.unload")
			{
				std::string message;
				if (!UnloadPlugin(id, &message))
				{
					error = message.empty() ? "plugin.unload failed" : message;
					return false;
				}
				std::ostringstream out;
				out << "{\"id\":\"" << JsonEscape(id) << "\",\"state\":\"unloaded\""
					<< ",\"loaded\":" << plugins->LoadedCount() << "}";
				result = out.str();
				return true;
			}
			if (arg("build") == "1")
			{
				std::string message;
				const bool started = StartPluginBuildAndReload(id, &message);
				std::ostringstream out;
				out << "{\"id\":\"" << JsonEscape(id) << "\""
					<< ",\"building\":" << (started ? "true" : "false")
					<< ",\"message\":\"" << JsonEscape(message) << "\"}";
				result = out.str();
				if (!started)
				{
					error = message.empty() ? "plugin.reload build=1 failed" : message;
					return false;
				}
				return true;
			}
			Plugins::PluginReloadResult reload;
			std::string message;
			const bool ok = ReloadPlugin(id, &reload, &message);
			std::ostringstream out;
			out << "{\"id\":\"" << JsonEscape(id) << "\""
				<< ",\"phase\":\"" << Plugins::PluginReloadPhaseName(reload.ResultPhase) << "\""
				<< ",\"ok\":" << (reload.Ok ? "true" : "false")
				<< ",\"rolledBack\":" << (reload.RolledBack ? "true" : "false")
				<< ",\"unloaded\":" << (reload.Unloaded ? "true" : "false")
				<< ",\"instancesSnapshotted\":" << reload.InstancesSnapshotted
				<< ",\"instancesRestored\":" << reload.InstancesRestored
				<< ",\"instancesSkipped\":" << reload.InstancesSkipped
				<< ",\"message\":\"" << JsonEscape(reload.Message) << "\""
				<< ",\"loadedLibrary\":\"" << JsonEscape(reload.LibraryPath) << "\""
				<< ",\"rollbackPath\":\"" << JsonEscape(reload.RollbackPath) << "\""
				<< ",\"diagnostics\":[";
			for (size_t index = 0; index < reload.Diagnostics.size(); ++index)
				out << (index ? "," : "") << "\"" << JsonEscape(reload.Diagnostics[index]) << "\"";
			out << "]}";
			result = out.str();
			if (!ok && !reload.RolledBack)
			{
				error = message.empty() ? "plugin.reload failed" : message;
				return false;
			}
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "plugin.commands")
		{
			Plugins::PluginManager* plugins = m_Shell.GetPluginManager();
			if (!plugins)
			{
				error = "Open a project first";
				return false;
			}
			const std::vector<Plugins::PluginEditorCommand> commands = plugins->EditorCommands();
			std::ostringstream out;
			out << "{\"count\":" << commands.size() << ",\"commands\":[";
			for (size_t index = 0; index < commands.size(); ++index)
			{
				if (index > 0)
					out << ",";
				out << "{\"plugin\":\"" << JsonEscape(commands[index].PluginId) << "\""
					<< ",\"id\":\"" << JsonEscape(commands[index].Id) << "\""
					<< ",\"name\":\"" << JsonEscape(commands[index].CommandName) << "\""
					<< ",\"label\":\"" << JsonEscape(commands[index].Label) << "\""
					<< ",\"tooltip\":\"" << JsonEscape(commands[index].Tooltip) << "\""
					<< ",\"invokes\":" << commands[index].InvokeCount << "}";
			}
			out << "]}";
			result = out.str();
			return true;
		}
		if (cmd == "plugin.command.run")
		{
			const std::string id = arg("id");
			if (id.empty())
			{
				error = "plugin.command.run needs id";
				return false;
			}
			Plugins::PluginManager* plugins = m_Shell.GetPluginManager();
			if (!plugins)
			{
				error = "Open a project first";
				return false;
			}
			std::string message;
			if (!m_Shell.InvokePluginEditorCommand(id, &message))
			{
				error = message.empty() ? ("plugin.command.run failed: " + id) : message;
				return false;
			}
			result = message;
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "script.open_editor")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "script.open_editor needs path";
				return false;
			}
			m_Shell.OpenScriptEditor(path);
			result = "opened script editor for " + path;
			return true;
		}
// ----------------------------------------------------------------------------
		auto resolveAssetPath = [](const std::string& p) -> std::filesystem::path
		{
			std::filesystem::path r(p);
			if (std::filesystem::exists(r)) return r;
			std::filesystem::path tryProject = World::Paths::ProjectDir() / r;
			if (std::filesystem::exists(tryProject)) return tryProject;
			std::filesystem::path tryAsset = World::Paths::AssetRoot() / r;
			if (std::filesystem::exists(tryAsset)) return tryAsset;
			if (p.rfind("assets/", 0) == 0 || p.rfind("assets\\", 0) == 0)
			{
				std::filesystem::path stripped = World::Paths::AssetRoot() / p.substr(7);
				if (std::filesystem::exists(stripped)) return stripped;
			}
			return r;
		};
		if (cmd == "asset.create_atlas")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			const std::string texture = args.count("texture") ? arg("texture") : "assets/textures/Icon.wtex";
			const uint32_t w = args.count("w") ? static_cast<uint32_t>(std::strtoul(arg("w").c_str(), nullptr, 10)) : 256;
			const uint32_t h = args.count("h") ? static_cast<uint32_t>(std::strtoul(arg("h").c_str(), nullptr, 10)) : 256;
			const float gw = args.count("grid_w") ? std::strtof(arg("grid_w").c_str(), nullptr) : 0.0f;
			const float gh = args.count("grid_h") ? std::strtof(arg("grid_h").c_str(), nullptr) : 0.0f;

			std::filesystem::path outPath(path);
			if (!outPath.is_absolute())
			{
				std::filesystem::path tryAsset = World::Paths::AssetRoot() / outPath;
				if (path.rfind("assets/", 0) == 0 || path.rfind("assets\\", 0) == 0)
					outPath = World::Paths::AssetRoot() / path.substr(7);
				else
					outPath = tryAsset;
			}
			std::filesystem::create_directories(outPath.parent_path());

			World::TextureAtlas atlas(texture, w, h);
			if (gw > 0.0f && gh > 0.0f)
			{
				int cols = static_cast<int>(w / gw);
				int rows = static_cast<int>(h / gh);
				int count = 0;
				for (int r = 0; r < rows; ++r)
				{
					for (int c = 0; c < cols; ++c)
					{
						std::string sname = "slice_" + std::to_string(count++);
						atlas.AddSubTexture(World::SubTexture2D(sname, { c * gw, r * gh, gw, gh }, w, h, { 0.5f, 0.5f }));
					}
				}
			}
			else
			{
				atlas.AddSubTexture(World::SubTexture2D("slice_0", { 0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h) }, w, h, { 0.5f, 0.5f }));
			}

			if (!atlas.SaveToFile(outPath.string()))
			{
				error = "failed to save atlas to " + outPath.string();
				return false;
			}
			World::TextureAtlas::ClearCache();
			m_Shell.OpenAtlasEditor(path);
			result = "created atlas at " + outPath.string();
			return true;
		}
		if (cmd == "asset.open_atlas")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenAtlasEditor(path);
			result = "opened atlas editor for " + path;
			return true;
		}
		if (cmd == "asset.atlas_info")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::filesystem::path resolved = resolveAssetPath(path);
			auto atlas = World::TextureAtlas::LoadFromFile(resolved.string());
			if (!atlas)
			{
				error = "failed to load atlas: " + path;
				return false;
			}
			std::ostringstream json;
			json << "{"
				 << "\"texturePath\":\"" << JsonEscape(atlas->GetTexturePath()) << "\","
				 << "\"width\":" << atlas->GetWidth() << ","
				 << "\"height\":" << atlas->GetHeight() << ","
				 << "\"count\":" << atlas->GetSubTextureCount() << ","
				 << "\"sprites\":[";
			const auto& sprites = atlas->GetAllSubTextures();
			for (size_t i = 0; i < sprites.size(); ++i)
			{
				if (i > 0) json << ",";
				const auto& s = sprites[i];
				json << "{"
					 << "\"name\":\"" << JsonEscape(s.Name) << "\","
					 << "\"rect\":[" << s.PixelRect.x << "," << s.PixelRect.y << "," << s.PixelRect.z << "," << s.PixelRect.w << "],"
					 << "\"pivot\":[" << s.Pivot.x << "," << s.Pivot.y << "],"
					 << "\"border\":[" << s.Border.x << "," << s.Border.y << "," << s.Border.z << "," << s.Border.w << "]"
					 << "}";
			}
			json << "]}";
			result = json.str();
			return true;
		}
		if (cmd == "asset.atlas_add_sprite")
		{
			const std::string path = arg("path");
			const std::string name = arg("name");
			if (path.empty() || name.empty())
			{
				error = "missing path or name";
				return false;
			}
			float x = args.count("x") ? std::strtof(arg("x").c_str(), nullptr) : 0.0f;
			float y = args.count("y") ? std::strtof(arg("y").c_str(), nullptr) : 0.0f;
			float w = args.count("w") ? std::strtof(arg("w").c_str(), nullptr) : 32.0f;
			float h = args.count("h") ? std::strtof(arg("h").c_str(), nullptr) : 32.0f;
			float px = args.count("pivot_x") ? std::strtof(arg("pivot_x").c_str(), nullptr) : 0.5f;
			float py = args.count("pivot_y") ? std::strtof(arg("pivot_y").c_str(), nullptr) : 0.5f;
			float bl = args.count("border_l") ? std::strtof(arg("border_l").c_str(), nullptr) : 0.0f;
			float br = args.count("border_r") ? std::strtof(arg("border_r").c_str(), nullptr) : 0.0f;
			float bt = args.count("border_t") ? std::strtof(arg("border_t").c_str(), nullptr) : 0.0f;
			float bb = args.count("border_b") ? std::strtof(arg("border_b").c_str(), nullptr) : 0.0f;

			if (auto* panel = m_Shell.FindAtlasPanel(path))
			{
				panel->AddSprite(name, { x, y, w, h }, { px, py }, { bl, br, bt, bb });
				panel->Save();
			}
			else
			{
				std::filesystem::path resolved = resolveAssetPath(path);
				auto atlas = World::TextureAtlas::LoadFromFile(resolved.string());
				if (!atlas)
				{
					error = "failed to load atlas: " + path;
					return false;
				}
				World::SubTexture2D sub(name, { x, y, w, h }, atlas->GetWidth(), atlas->GetHeight(), { px, py }, { bl, br, bt, bb });
				atlas->AddSubTexture(sub);
				if (!atlas->SaveToFile(resolved.string()))
				{
					error = "failed to save atlas: " + resolved.string();
					return false;
				}
				World::TextureAtlas::ClearCache();
			}
			result = "added sprite '" + name + "' to " + path;
			return true;
		}
		if (cmd == "asset.create_anim")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::filesystem::path outPath(path);
			if (!outPath.is_absolute())
			{
				std::filesystem::path tryAsset = World::Paths::AssetRoot() / outPath;
				if (path.rfind("assets/", 0) == 0 || path.rfind("assets\\", 0) == 0)
					outPath = World::Paths::AssetRoot() / path.substr(7);
				else
					outPath = tryAsset;
			}
			std::filesystem::create_directories(outPath.parent_path());

			const std::string name = args.count("name") ? arg("name") : outPath.stem().string();
			const std::string atlasPath = args.count("atlas") ? arg("atlas") : "";
			const float fps = args.count("fps") ? std::strtof(arg("fps").c_str(), nullptr) : 12.0f;
			const int loop = args.count("loop") ? std::atoi(arg("loop").c_str()) : 0;
			const bool autoFill = args.count("auto_fill") && (arg("auto_fill") == "true" || arg("auto_fill") == "1");

			World::SpriteAnimation anim(name, fps, static_cast<World::AnimationLoopMode>(loop));
			anim.SetAtlasPath(atlasPath);

			if (autoFill && !atlasPath.empty())
			{
				std::filesystem::path atlasPhys = resolveAssetPath(atlasPath);
				auto atlas = World::TextureAtlas::LoadFromFile(atlasPhys.string());
				if (atlas && atlas->GetSubTextureCount() > 0)
				{
					const float dur = 1.0f / fps;
					for (const auto& sub : atlas->GetAllSubTextures())
						anim.AddFrame(World::SpriteAnimationFrame(sub.Name, dur));
				}
			}
			if (anim.GetFrameCount() == 0)
			{
				anim.AddFrame(World::SpriteAnimationFrame("frame_0", 1.0f / fps));
			}

			if (!anim.SaveToFile(outPath.string()))
			{
				error = "failed to save animation to " + outPath.string();
				return false;
			}
			World::SpriteAnimation::ClearCache();
			m_Shell.OpenAnimationEditor(path);
			result = "created animation at " + outPath.string();
			return true;
		}
		if (cmd == "asset.open_anim")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenAnimationEditor(path);
			result = "opened animation editor for " + path;
			return true;
		}
		if (cmd == "asset.anim_info")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::filesystem::path resolved = resolveAssetPath(path);
			auto anim = World::SpriteAnimation::LoadFromFile(resolved.string());
			if (!anim)
			{
				error = "failed to load animation: " + path;
				return false;
			}
			std::ostringstream json;
			json << "{"
				 << "\"name\":\"" << JsonEscape(anim->GetName()) << "\","
				 << "\"atlasPath\":\"" << JsonEscape(anim->GetAtlasPath()) << "\","
				 << "\"fps\":" << anim->GetFrameRate() << ","
				 << "\"loopMode\":" << static_cast<int>(anim->GetLoopMode()) << ","
				 << "\"duration\":" << anim->GetTotalDuration() << ","
				 << "\"frameCount\":" << anim->GetFrameCount() << ","
				 << "\"frames\":[";
			const auto& frames = anim->GetAllFrames();
			for (size_t i = 0; i < frames.size(); ++i)
			{
				if (i > 0) json << ",";
				const auto& f = frames[i];
				json << "{"
					 << "\"subtexture\":\"" << JsonEscape(f.NameString) << "\","
					 << "\"duration\":" << f.Duration << ","
					 << "\"event\":\"" << JsonEscape(f.EventTag) << "\""
					 << "}";
			}
			json << "]}";
			result = json.str();
			return true;
		}
		if (cmd == "asset.anim_add_frame")
		{
			const std::string path = arg("path");
			const std::string subtexture = arg("subtexture");
			if (path.empty() || subtexture.empty())
			{
				error = "missing path or subtexture";
				return false;
			}
			float duration = args.count("duration") ? std::strtof(arg("duration").c_str(), nullptr) : 0.0833f;
			std::string eventTag = args.count("event") ? arg("event") : "";

			if (auto* panel = m_Shell.FindAnimationPanel(path))
			{
				panel->AddFrame(subtexture, duration, eventTag);
				panel->Save();
			}
			else
			{
				std::filesystem::path resolved = resolveAssetPath(path);
				auto anim = World::SpriteAnimation::LoadFromFile(resolved.string());
				if (!anim)
				{
					error = "failed to load animation: " + path;
					return false;
				}
				anim->AddFrame(World::SpriteAnimationFrame(subtexture, duration, eventTag));
				if (!anim->SaveToFile(resolved.string()))
				{
					error = "failed to save animation: " + resolved.string();
					return false;
				}
				World::SpriteAnimation::ClearCache();
			}
			result = "added frame '" + subtexture + "' to " + path;
			return true;
		}
		if (cmd == "asset.anim_play")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenAnimationEditor(path);
			if (auto* panel = m_Shell.FindAnimationPanel(path))
			{
				panel->Play();
			}
			result = "animation playing: " + path;
			return true;
		}
		if (cmd == "asset.anim_stop")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			if (auto* panel = m_Shell.FindAnimationPanel(path))
			{
				panel->Stop();
			}
			result = "animation stopped: " + path;
			return true;
		}
		if (cmd == "asset.create_physmat")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path (e.g. assets/materials/Ice.wphysmat)";
				return false;
			}
			const float friction = args.count("friction") ? std::strtof(arg("friction").c_str(), nullptr) : 0.5f;
			const float restitution = args.count("restitution") ? std::strtof(arg("restitution").c_str(), nullptr) : 0.0f;
			const std::string fCombStr = args.count("friction_combine") ? arg("friction_combine") : "Average";
			const std::string rCombStr = args.count("restitution_combine") ? arg("restitution_combine") : "Average";

			std::filesystem::path outPath(path);
			if (!outPath.is_absolute())
			{
				if (path.rfind("assets/", 0) == 0 || path.rfind("assets\\", 0) == 0)
					outPath = World::Paths::AssetRoot() / path.substr(7);
				else
					outPath = World::Paths::AssetRoot() / outPath;
			}
			std::filesystem::create_directories(outPath.parent_path());

			World::PhysicsMaterial mat;
			mat.Friction = friction;
			mat.Restitution = restitution;
			auto parseMode = [](const std::string& s) {
				if (s == "Minimum" || s == "min") return World::PhysMatCombineMode::Minimum;
				if (s == "Multiply" || s == "mul") return World::PhysMatCombineMode::Multiply;
				if (s == "Maximum" || s == "max") return World::PhysMatCombineMode::Maximum;
				return World::PhysMatCombineMode::Average;
			};
			mat.FrictionCombine = parseMode(fCombStr);
			mat.RestitutionCombine = parseMode(rCombStr);

			if (!mat.SaveToFile(outPath.string()))
			{
				error = "failed to save physics material to " + outPath.string();
				return false;
			}
			result = "created physics material asset: " + outPath.string();
			return true;
		}
		if (cmd == "asset.create_tilemap")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::filesystem::path outPath(path);
			if (!outPath.is_absolute())
			{
				if (path.rfind("assets/", 0) == 0 || path.rfind("assets\\", 0) == 0)
					outPath = World::Paths::AssetRoot() / path.substr(7);
				else
					outPath = World::Paths::AssetRoot() / outPath;
			}
			std::filesystem::create_directories(outPath.parent_path());

			const std::string name = args.count("name") ? arg("name") : outPath.stem().string();
			const std::string atlasPath = args.count("atlas") ? arg("atlas") : "";
			const uint32_t width = args.count("width") ? static_cast<uint32_t>(std::max(1, std::atoi(arg("width").c_str()))) : 16u;
			const uint32_t height = args.count("height") ? static_cast<uint32_t>(std::max(1, std::atoi(arg("height").c_str()))) : 12u;

			World::Tilemap tm(name, width, height, atlasPath);
			if (!tm.SaveToFile(outPath.string()))
			{
				error = "failed to save tilemap to " + outPath.string();
				return false;
			}
			World::Tilemap::ClearCache();
			m_Shell.OpenTilemapEditor(path);
			result = "created tilemap at " + outPath.string();
			return true;
		}
		if (cmd == "asset.open_tilemap")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenTilemapEditor(path);
			result = "opened tilemap editor for " + path;
			return true;
		}
		if (cmd == "asset.tilemap_info")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::shared_ptr<World::Tilemap> tm;
			if (auto* panel = m_Shell.FindTilemapPanel(path))
				tm = panel->GetTilemap();
			if (!tm)
			{
				std::filesystem::path resolved = resolveAssetPath(path);
				tm = World::Tilemap::LoadFromFile(resolved.string());
			}
			if (!tm)
			{
				error = "failed to load tilemap: " + path;
				return false;
			}
			const auto merged = tm->ComputeMergedColliderRects();
			std::ostringstream json;
			json << "{"
				 << "\"name\":\"" << JsonEscape(tm->GetName()) << "\","
				 << "\"atlas\":\"" << JsonEscape(tm->GetAtlasPath()) << "\","
				 << "\"width\":" << tm->GetWidth() << ","
				 << "\"height\":" << tm->GetHeight() << ","
				 << "\"paintedCount\":" << tm->CountPaintedTiles() << ","
				 << "\"solidCount\":" << tm->CountSolidTiles() << ","
				 << "\"mergedColliderCount\":" << merged.size()
				 << "}";
			result = json.str();
			return true;
		}
		if (cmd == "asset.tilemap_paint")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			const uint32_t x = args.count("x") ? static_cast<uint32_t>(std::max(0, std::atoi(arg("x").c_str()))) : 0u;
			const uint32_t y = args.count("y") ? static_cast<uint32_t>(std::max(0, std::atoi(arg("y").c_str()))) : 0u;
			const uint32_t w = args.count("w") ? static_cast<uint32_t>(std::max(1, std::atoi(arg("w").c_str()))) : 1u;
			const uint32_t h = args.count("h") ? static_cast<uint32_t>(std::max(1, std::atoi(arg("h").c_str()))) : 1u;
			const uint16_t tile = args.count("tile") ? static_cast<uint16_t>(std::max(0, std::atoi(arg("tile").c_str()))) : 1u;
			const bool solid = args.count("solid") && (arg("solid") == "true" || arg("solid") == "1");
			const bool flood = args.count("flood") && (arg("flood") == "true" || arg("flood") == "1");

			if (auto* panel = m_Shell.FindTilemapPanel(path))
			{
				if (flood)
					panel->FloodFillCells(x, y, tile, solid);
				else if (w > 1u || h > 1u)
					panel->FillRectCells(x, y, x + w - 1u, y + h - 1u, tile, solid);
				else
					panel->PaintCell(x, y, tile, solid);
				panel->Save();
			}
			else
			{
				std::filesystem::path resolved = resolveAssetPath(path);
				auto tm = World::Tilemap::LoadFromFile(resolved.string());
				if (!tm)
				{
					error = "failed to load tilemap: " + path;
					return false;
				}
				if (flood)
					tm->FloodFill(x, y, tile, solid);
				else if (w > 1u || h > 1u)
					tm->FillRect(x, y, x + w - 1u, y + h - 1u, tile, solid);
				else
				{
					tm->SetTile(x, y, tile);
					tm->SetSolid(x, y, tile == 0 ? false : solid);
				}
				if (!tm->SaveToFile(resolved.string()))
				{
					error = "failed to save tilemap: " + resolved.string();
					return false;
				}
				World::Tilemap::ClearCache();
			}
			result = "painted tilemap " + path;
			return true;
		}
		if (cmd == "terrain.set_tab")
		{
			const std::string t = arg("tab");
			if (auto* panel = m_Shell.GetTerrainPanel())
			{
				if (t == "paint" || t == "1") panel->SetToolTab(TerrainToolTab::Paint);
				else if (t == "settings" || t == "2") panel->SetToolTab(TerrainToolTab::Settings);
				else panel->SetToolTab(TerrainToolTab::Sculpt);
			}
			result = "tab=" + t;
			return true;
		}
		if (cmd == "viewport.set_tool_mode")
		{
			const std::string m = arg("mode");
			if (m == "foliage" || m == "2")
				m_Shell.SetEditorToolMode(EditorToolMode::Foliage);
			else if (m == "landscape" || m == "terrain" || m == "1")
				m_Shell.SetEditorToolMode(EditorToolMode::Landscape);
			else
				m_Shell.SetEditorToolMode(EditorToolMode::Select);
			result = "tool_mode=" + m;
			return true;
		}
		if (cmd == "viewport.set_2d_mode")
		{
			const bool enabled = !args.count("enabled") || (arg("enabled") == "true" || arg("enabled") == "1");
			Set2DMode(enabled);
			result = enabled ? "2d_mode=on" : "2d_mode=off";
			return true;
		}
		if (cmd == "viewport.get_2d_mode")
		{
			std::ostringstream ss;
			ss << "{\"is2d\":" << (Is2DMode() ? "true" : "false")
			   << ",\"editCollider\":" << (IsEditingCollider() ? "true" : "false")
			   << ",\"gizmoOp\":" << static_cast<int>(GetGizmoOperation()) << "}";
			result = ss.str();
			return true;
		}
		if (cmd == "navmesh.bake_scene")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}

			if (m_ActiveScene->GetScenePath().empty())
			{
				error = "Save the untitled level before baking a navigation mesh.";
				return false;
			}
			const auto destination = std::filesystem::path(m_ActiveScene->GetScenePath()).replace_extension(".wnavmesh");
			auto navMesh = std::make_shared<NavMesh>();

			NavMeshBakeSettings settings;
			if (!arg("agent_radius").empty()) settings.AgentRadius = std::stof(arg("agent_radius"));
			if (!arg("agent_height").empty()) settings.AgentHeight = std::stof(arg("agent_height"));
			if (!arg("max_slope").empty()) settings.MaxClimbSlopeDeg = std::stof(arg("max_slope"));
			if (!arg("step_height").empty()) settings.StepHeight = std::stof(arg("step_height"));
			if (!arg("voxel_size").empty()) settings.VoxelSize = std::stof(arg("voxel_size"));

			const std::string source = arg("source");
			if (source == "whitebox")
			{
				settings.IncludeMeshes = false;
				settings.IncludeTerrain = false;
				settings.IncludeWhitebox = true;
				settings.IncludeColliders = true;
			}
			else if (source == "terrain")
			{
				settings.IncludeMeshes = false;
				settings.IncludeTerrain = true;
				settings.IncludeWhitebox = false;
				settings.IncludeColliders = false;
			}
			else
			{
				settings.IncludeMeshes = true;
				settings.IncludeTerrain = true;
				settings.IncludeWhitebox = true;
				settings.IncludeColliders = true;
			}

			navMesh->BakeFromScene(*m_ActiveScene, settings);
			if (!navMesh->GetPolygonCount())
			{
				error = "No walkable geometry. Previous mesh kept.";
				return false;
			}
			if (!navMesh->SaveToFile(destination.string()))
			{
				error = "Cannot write " + destination.u8string() + ". Previous mesh kept. Check permissions and free space.";
				return false;
			}
			m_ActiveScene->SetNavMesh(navMesh);

			const size_t polyCount = navMesh->GetPolygonCount();
			const size_t vertCount = navMesh->GetVertexCount();
			float walkableArea = 0.0f;
			size_t blockedCount = 0;
			for (size_t i = 0; i < polyCount; ++i)
			{
				const auto& p = navMesh->GetPolygon(static_cast<uint32_t>(i));
				if (p.Blocked) ++blockedCount;
				else walkableArea += p.Area;
			}

			std::ostringstream ss;
			ss << "{\"baked\":true,\"polygons\":" << polyCount
			   << ",\"vertices\":" << vertCount
			   << ",\"area\":" << walkableArea
			   << ",\"blocked\":" << blockedCount << "}";
			result = ss.str();
			return true;
		}
		if (cmd == "navmesh.raycast")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}

			std::shared_ptr<NavMesh> navMesh = m_ActiveScene->GetNavMesh();
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				error = "navmesh is empty or not baked";
				return false;
			}

			if (arg("start_x").empty() || arg("end_x").empty())
			{
				error = "missing start_x or end_x coordinates";
				return false;
			}

			const glm::vec3 start {
				std::stof(arg("start_x")),
				arg("start_y").empty() ? 0.0f : std::stof(arg("start_y")),
				arg("start_z").empty() ? 0.0f : std::stof(arg("start_z"))
			};
			const glm::vec3 end {
				std::stof(arg("end_x")),
				arg("end_y").empty() ? 0.0f : std::stof(arg("end_y")),
				arg("end_z").empty() ? 0.0f : std::stof(arg("end_z"))
			};

			glm::vec3 hitPoint { 0.0f };
			const bool visible = navMesh->Raycast(start, end, &hitPoint);

			std::ostringstream ss;
			ss << "{\"visible\":" << (visible ? "true" : "false")
			   << ",\"hit_x\":" << hitPoint.x
			   << ",\"hit_y\":" << hitPoint.y
			   << ",\"hit_z\":" << hitPoint.z << "}";
			result = ss.str();
			return true;
		}
		if (cmd == "navmesh.random_point")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}

			std::shared_ptr<NavMesh> navMesh = m_ActiveScene->GetNavMesh();
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				error = "navmesh is empty or not baked";
				return false;
			}

			const glm::vec3 center {
				arg("center_x").empty() ? 0.0f : std::stof(arg("center_x")),
				arg("center_y").empty() ? 0.0f : std::stof(arg("center_y")),
				arg("center_z").empty() ? 0.0f : std::stof(arg("center_z"))
			};
			const float radius = arg("radius").empty() ? 10.0f : std::stof(arg("radius"));

			glm::vec3 outPoint { 0.0f };
			const bool ok = navMesh->GetRandomPointAround(center, radius, outPoint);

			std::ostringstream ss;
			ss << "{\"success\":" << (ok ? "true" : "false")
			   << ",\"point_x\":" << outPoint.x
			   << ",\"point_y\":" << outPoint.y
			   << ",\"point_z\":" << outPoint.z << "}";
			result = ss.str();
			return true;
		}
		if (cmd == "navmesh.bake")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}

			const float maxSlope = arg("max_slope").empty() ? 45.0f : std::stof(arg("max_slope"));
			const float stepSize = arg("step_size").empty() ? 2.0f : std::stof(arg("step_size"));

			const TerrainData* terrainData = nullptr;
			std::shared_ptr<TerrainData> loadedTerrain;
			const auto& registry = std::as_const(*m_ActiveScene).GetRegistry();
			for (auto [handle, comp] : registry.view<TerrainComponent>().each())
			{
				loadedTerrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
				if (loadedTerrain && loadedTerrain->GetWidth() > 0)
				{
					terrainData = loadedTerrain.get();
					break;
				}
			}

			if (!terrainData)
			{
				error = "no TerrainComponent found in active scene to bake from";
				return false;
			}

			std::shared_ptr<NavMesh> navMesh = m_ActiveScene->GetOrCreateNavMesh();
			if (!navMesh)
			{
				error = "failed to get or create NavMesh on active scene";
				return false;
			}

			navMesh->BakeFromTerrain(*terrainData, maxSlope, stepSize);
			std::ostringstream ss;
			ss << "{\"baked\":true,\"polygons\":" << navMesh->GetPolygonCount()
			   << ",\"vertices\":" << navMesh->GetVertexCount() << "}";
			result = ss.str();
			return true;
		}
		if (cmd == "navmesh.stats")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}

			std::shared_ptr<NavMesh> navMesh = m_ActiveScene->GetNavMesh();
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				result = "{\"baked\":false,\"polygons\":0,\"vertices\":0,\"area\":0.0,\"blocked\":0}";
				return true;
			}

			const size_t polyCount = navMesh->GetPolygonCount();
			const size_t vertCount = navMesh->GetVertexCount();
			float walkableArea = 0.0f;
			size_t blockedCount = 0;
			for (size_t i = 0; i < polyCount; ++i)
			{
				const auto& p = navMesh->GetPolygon(static_cast<uint32_t>(i));
				if (p.Blocked) ++blockedCount;
				else walkableArea += p.Area;
			}

			std::ostringstream ss;
			ss << "{\"baked\":true,\"polygons\":" << polyCount
			   << ",\"vertices\":" << vertCount
			   << ",\"area\":" << walkableArea
			   << ",\"blocked\":" << blockedCount << "}";
			result = ss.str();
			return true;
		}
		if (cmd == "navmesh.query_path")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}

			std::shared_ptr<NavMesh> navMesh = m_ActiveScene->GetNavMesh();
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				error = "navmesh is empty or not baked";
				return false;
			}

			if (arg("start_x").empty() || arg("end_x").empty())
			{
				error = "missing start_x or end_x coordinates";
				return false;
			}

			const glm::vec3 start {
				std::stof(arg("start_x")),
				arg("start_y").empty() ? 0.0f : std::stof(arg("start_y")),
				arg("start_z").empty() ? 0.0f : std::stof(arg("start_z"))
			};
			const glm::vec3 end {
				std::stof(arg("end_x")),
				arg("end_y").empty() ? 0.0f : std::stof(arg("end_y")),
				arg("end_z").empty() ? 0.0f : std::stof(arg("end_z"))
			};

			std::vector<glm::vec3> path;
			const bool found = navMesh->FindPath(start, end, path);

			float totalDist = 0.0f;
			for (size_t i = 0; i + 1 < path.size(); ++i)
				totalDist += glm::length(path[i + 1] - path[i]);

			std::ostringstream ss;
			ss << "{\"found\":" << (found ? "true" : "false")
			   << ",\"waypoints\":" << path.size()
			   << ",\"distance\":" << totalDist
			   << ",\"path\":[";
			for (size_t i = 0; i < path.size(); ++i)
			{
				if (i > 0) ss << ",";
				ss << "[" << path[i].x << "," << path[i].y << "," << path[i].z << "]";
			}
			ss << "]}";
			result = ss.str();
			return true;
		}
		if (cmd == "viewport.set_camera")
		{
			if (args.count("target_x") && args.count("target_y") && args.count("target_z"))
			{
				glm::vec3 target(std::stof(arg("target_x")), std::stof(arg("target_y")), std::stof(arg("target_z")));
				float dist = args.count("dist") ? std::stof(arg("dist")) : m_EditorCamera3D.GetDistance();
				m_EditorCamera3D.FocusOn(target, dist);
			}
			if (args.count("yaw") && args.count("pitch"))
			{
				m_EditorCamera3D.SetYawPitch(std::stof(arg("yaw")), std::stof(arg("pitch")));
			}
			if (args.count("dist"))
			{
				m_EditorCamera3D.SetDistance(std::stof(arg("dist")));
			}
			result = "camera updated";
			return true;
		}
		if (cmd == "viewport.set_gizmo_op")
		{
			const std::string op = arg("op");
			if (op == "none" || op == "q") SetGizmoOperation(Wui::GizmoOperation::None);
			else if (op == "translate" || op == "move" || op == "w") SetGizmoOperation(Wui::GizmoOperation::Translate);
			else if (op == "rotate" || op == "e") SetGizmoOperation(Wui::GizmoOperation::Rotate);
			else if (op == "scale" || op == "r") SetGizmoOperation(Wui::GizmoOperation::Scale);
			else if (op == "rect" || op == "t") SetGizmoOperation(Wui::GizmoOperation::Rect);
			else
			{
				error = "invalid gizmo op: " + op;
				return false;
			}
			result = "gizmo_op=" + op;
			return true;
		}
		if (cmd == "viewport.set_edit_collider")
		{
			const bool enabled = !args.count("enabled") || (arg("enabled") == "true" || arg("enabled") == "1");
			SetEditingCollider(enabled);
			result = enabled ? "edit_collider=on" : "edit_collider=off";
			return true;
		}
		if (cmd == "asset.open")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			Editor::AssetOpenTarget target;
			if (!Editor::AssetOpenService::Resolve(path, target, error)) return false;
			m_Shell.OpenAsset(path);
			result = "requested asset " + path;
			return true;
		}
		if (cmd == "asset.open_physmat")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenPhysicsMaterialEditor(path);
			result = "opened physics material editor for " + path;
			return true;
		}
		if (cmd == "asset.open_material")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenMaterialEditor(path);
			result = "opened material editor for " + path;
			return true;
		}
		if (cmd == "asset.open_animgraph")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenAnimGraph(path);
			result = "opened animation graph " + path;
			return true;
		}
		if (cmd == "asset.export_texture")
		{
			const std::string path = arg("path");
			const std::string dest = arg("dest");
			if (path.empty() || dest.empty())
			{
				error = "asset.export_texture requires path and dest";
				return false;
			}
			std::string pathErr;
			const std::filesystem::path resolvedDest = ResolveCapturePath(dest, &pathErr);
			if (resolvedDest.empty())
			{
				error = pathErr.empty() ? "invalid export dest path" : pathErr;
				return false;
			}
			std::filesystem::path resolvedSrc = resolveAssetPath(path);
			std::error_code existsEc;
			const std::string sourceKey = std::filesystem::exists(resolvedSrc, existsEc)
				? resolvedSrc.string() : path;
			TextureExportOptions opts;
			const std::string fmtArg = arg("format");
			if (fmtArg == "png") opts.Format = TextureExportFormat::Png;
			else if (fmtArg == "tga") opts.Format = TextureExportFormat::Tga;
			else if (fmtArg == "jpg" || fmtArg == "jpeg") opts.Format = TextureExportFormat::Jpg;
			else if (fmtArg == "bmp") opts.Format = TextureExportFormat::Bmp;
			else if (!fmtArg.empty() && fmtArg != "auto")
			{
				error = "unsupported texture export format: " + fmtArg;
				return false;
			}
			if (args.count("quality"))
				opts.JpegQuality = std::clamp(std::atoi(arg("quality").c_str()), 1, 100);
			opts.SearchRoots = { World::Paths::AssetRoot(), World::Paths::EngineContentRoot() };
			TextureExportResult exportRes;
			std::string exportErr;
			if (!ExportTextureFile(sourceKey, resolvedDest, opts, &exportRes, &exportErr))
			{
				error = exportErr.empty() ? "texture export failed" : exportErr;
				return false;
			}
			std::ostringstream out;
			out << "{\"output\":\"" << JsonEscape(exportRes.OutputPath.generic_string())
				<< "\",\"format\":\"" << (TextureExportFormatExtension(exportRes.Format) + 1)
				<< "\",\"width\":" << exportRes.Width
				<< ",\"height\":" << exportRes.Height
				<< ",\"channels\":" << exportRes.Channels
				<< ",\"preserved_original\":" << (exportRes.PreservedOriginalBytes ? "true" : "false")
				<< ",\"from_artifact\":" << (exportRes.FromArtifactFallback ? "true" : "false") << "}";
			result = out.str();
			return true;
		}
		if (cmd == "asset.export_model")
		{
			const std::string path = arg("path");
			const std::string dest = arg("dest");
			if (path.empty() || dest.empty())
			{
				error = "asset.export_model requires path and dest";
				return false;
			}
			std::string pathErr;
			const std::filesystem::path resolvedDest = ResolveCapturePath(dest, &pathErr);
			if (resolvedDest.empty())
			{
				error = pathErr.empty() ? "invalid export dest path" : pathErr;
				return false;
			}
			std::filesystem::path resolvedSrc = resolveAssetPath(path);
			std::error_code existsEc;
			const std::string sourceKey = std::filesystem::exists(resolvedSrc, existsEc)
				? resolvedSrc.string() : path;
			Asset::ModelExportOptions opts;
			const std::string fmtArg = arg("format");
			if (fmtArg == "glb") opts.Format = Asset::ModelExportFormat::Glb;
			else if (fmtArg == "gltf") opts.Format = Asset::ModelExportFormat::Gltf;
			else if (fmtArg == "obj") opts.Format = Asset::ModelExportFormat::Obj;
			else if (!fmtArg.empty() && fmtArg != "auto")
			{
				error = "unsupported model export format: " + fmtArg;
				return false;
			}
			auto parseBoolOpt = [&args](const char* key, bool fallback) -> bool
			{
				if (!args.count(key)) return fallback;
				const std::string& val = args.at(key);
				if (val == "0" || val == "false" || val == "no") return false;
				if (val == "1" || val == "true" || val == "yes") return true;
				return fallback;
			};
			opts.IncludeMaterials = parseBoolOpt("include_materials", true);
			opts.IncludeTextures = parseBoolOpt("include_textures", true);
			opts.IncludeAnimations = parseBoolOpt("include_animations", true);
			opts.IncludeSkins = parseBoolOpt("include_skins", true);
			opts.IncludeMorphTargets = parseBoolOpt("include_morph_targets", true);
			opts.SearchRoots = { World::Paths::AssetRoot(), World::Paths::EngineContentRoot() };
			Asset::ModelExportResult exportRes;
			std::string exportErr;
			if (!Asset::ExportModelFile(sourceKey, resolvedDest, opts, &exportRes, &exportErr))
			{
				error = exportErr.empty() ? "model export failed" : exportErr;
				return false;
			}
			std::ostringstream out;
			out << "{\"output\":\"" << JsonEscape(exportRes.OutputPath.generic_string())
				<< "\",\"format\":\"" << (Asset::ModelExportFormatExtension(exportRes.Format) + 1)
				<< "\",\"meshes\":" << exportRes.MeshCount
				<< ",\"submeshes\":" << exportRes.SubmeshCount
				<< ",\"vertices\":" << exportRes.VertexCount
				<< ",\"triangles\":" << exportRes.TriangleCount
				<< ",\"materials\":" << exportRes.MaterialCount
				<< ",\"textures\":" << exportRes.TextureCount
				<< ",\"skins\":" << exportRes.SkinCount
				<< ",\"animations\":" << exportRes.AnimationCount
				<< ",\"warnings\":[";
			for (size_t idx = 0; idx < exportRes.Warnings.size(); ++idx)
			{
				if (idx > 0u) out << ",";
				out << "\"" << JsonEscape(exportRes.Warnings[idx]) << "\"";
			}
			out << "]}";
			result = out.str();
			return true;
		}
		if (cmd == "asset.import_gltf")
		{
			std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::filesystem::path resolved = resolveAssetPath(path);
			std::string message;
			std::string logicalModel;
			const std::string destination = arg("dest");
			if (!ImportModelFile(resolved.string(), &message, &logicalModel, destination))
			{
				error = message.empty() ? "glTF import failed" : message;
				return false;
			}
			if (!logicalModel.empty())
				m_Shell.OpenModelPreview(logicalModel);
			result = "{\"wmodel\":\"" + JsonEscape(logicalModel) + "\",\"message\":\"" + JsonEscape(message) + "\"}";
			return true;
		}
		if (cmd == "asset.instance_model")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::string message;
			if (!InstantiateModelFile(path, &message))
			{
				error = message.empty() ? "instantiate model failed" : message;
				return false;
			}
			result = message;
			return true;
		}
		if (cmd == "asset.open_prefab")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::string message;
			if (!m_Shell.OpenPrefabWindowChecked(path, &message))
			{
				error = message.empty() ? ("cannot open prefab window: " + path) : message;
				return false;
			}
			result = "opened prefab window for " + path;
			return true;
		}
		if (cmd == "asset.edit_prefab")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			m_Shell.OpenPrefabEditor(path);
			result = "opened prefab editor for " + path;
			return true;
		}
		if (cmd == "asset.save_prefab")
		{
			std::string message;
			if (!m_Shell.SavePrefabDocument(&message))
			{
				error = message.empty() ? "save prefab failed" : message;
				return false;
			}
			result = message;
			return true;
		}
		if (cmd == "asset.close_prefab")
		{
			if (!m_Shell.ClosePrefabDocument())
			{
				error = "not editing a prefab";
				return false;
			}
			result = "left prefab edit session";
			return true;
		}
		if (cmd == "asset.prefab_set_field")
		{
			std::string panel = arg("panel");
			const std::string path = arg("path");
			if (panel.empty() && !path.empty())
			{
				std::string normalized = path;
				std::replace(normalized.begin(), normalized.end(), '\\', '/');
				panel = "prefab:" + normalized;
			}
			if (panel.empty())
			{
				error = "asset.prefab_set_field needs panel=<prefab:…> or path=<logical path>";
				return false;
			}
			const std::string component = arg("component");
			const std::string field = arg("field");
			if (component.empty() || field.empty())
			{
				error = "asset.prefab_set_field needs component and field";
				return false;
			}
			std::string message;
			if (!m_Shell.SetPrefabPanelField(panel, component, field, arg("value"), arg("axis"), &message))
			{
				error = message.empty() ? "prefab field write failed" : message;
				return false;
			}
			result = message;
			return true;
		}
		if (cmd == "asset.instance_prefab")
		{
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "missing path";
				return false;
			}
			std::string message;
			if (!m_Shell.InstantiatePrefabAsset(path, &message))
			{
				error = message.empty() ? "prefab instantiate failed" : message;
				return false;
			}
			result = message;
			return true;
		}
		if (cmd == "asset.create_prefab")
		{
			if (!m_ActiveScene)
			{
				error = "no active scene";
				return false;
			}
			Entity root = m_SelectedEntity;
			if (!arg("entity").empty())
				root = Entity(m_ActiveScene.get(),
					static_cast<entt::entity>(std::strtoul(arg("entity").c_str(), nullptr, 10)));
			if (!root.IsValid() || root.GetScene() != m_ActiveScene.get())
			{
				error = "no entity to export (pass entity=<handle> or select one first)";
				return false;
			}
			const std::string path = arg("path");
			if (path.empty())
			{
				error = "asset.create_prefab needs path=<logical path> (e.g. prefabs/MyCube.wprefab)";
				return false;
			}
			const bool overwrite = arg("overwrite") == "1" || arg("overwrite") == "true";
			std::string message;
			PrefabCreateResult created;
			if (!CreatePrefabFromSelection(root, path, overwrite, &message, &created))
			{
				error = message.empty() ? "create prefab failed" : message;
				return false;
			}
			std::ostringstream out;
			out << "{\"path\":\"" << JsonEscape(created.LogicalPath) << "\""
				<< ",\"entities\":" << created.EntityCount
				<< ",\"overwrote\":" << (created.Overwrote ? "true" : "false") << "}";
			result = out.str();
			return true;
		}
		if (cmd == "renderer.reload_shaders")
		{
			const ShaderReloadResult reload = Renderer::ReloadShaders();
			std::ostringstream out;
			out << "{\"owners\":" << reload.Owners
				<< ",\"pipelines\":" << reload.Pipelines
				<< ",\"failed\":" << reload.Failed
				<< ",\"error\":\"" << JsonEscape(reload.Error) << "\"}";
			result = out.str();
			return true;
		}
		if (cmd == "material.get")
		{
			const std::string path = arg("path");
			const bool draft = arg("source") == "draft";
			auto* panel = draft ? dynamic_cast<MaterialEditorPanel*>(
				m_Shell.FindEditorPanel("material:" + MaterialLibrary::NormalizePath(path))) : nullptr;
			const Ref<Material> material = draft
				? (panel && !panel->IsShaderDocument() ? panel->GetMaterial() : nullptr)
				: (path.empty() ? nullptr : MaterialLibrary::Get().Load(path));
			if (!material)
			{
				error = "material not found: " + path;
				return false;
			}
			const MaterialDesc& desc = material->GetDesc();
			std::ostringstream out;
			out << "{\"path\":\"" << JsonEscape(material->GetPath()) << "\""
				<< ",\"source\":\"" << (draft ? "draft" : "library") << "\""
				<< ",\"dirty\":" << (material->IsDirty() ? "true" : "false")
				<< ",\"albedo\":\"" << JsonEscape(desc.AlbedoTexture) << "\""
				<< ",\"normal\":\"" << JsonEscape(desc.NormalTexture) << "\""
				<< ",\"baseColor\":[" << desc.BaseColor.r << "," << desc.BaseColor.g << ","
				<< desc.BaseColor.b << "," << desc.BaseColor.a << "]"
				<< ",\"metallic\":" << desc.Metallic << ",\"roughness\":" << desc.Roughness
				<< ",\"blendMode\":" << static_cast<int>(desc.BlendMode)
				<< ",\"shadingModel\":" << static_cast<int>(desc.ShadingModel)
				<< ",\"doubleSided\":" << (desc.DoubleSided ? "true" : "false")
				<< ",\"revision\":" << material->GetRevision() << "}";
			result = out.str();
			return true;
		}
		if (cmd == "material.set")
		{
			const std::string path = arg("path");
			const bool draft = arg("source") == "draft";
			auto* panel = draft ? dynamic_cast<MaterialEditorPanel*>(
				m_Shell.FindEditorPanel("material:" + MaterialLibrary::NormalizePath(path))) : nullptr;
			const Ref<Material> material = draft
				? (panel && !panel->IsShaderDocument() ? panel->GetMaterial() : nullptr)
				: (path.empty() ? nullptr : MaterialLibrary::Get().Load(path));
			if (!material)
			{
				error = "material not found: " + path;
				return false;
			}
			if (draft && (arg("save") == "1" || arg("save") == "true"))
			{
				error = "Save the draft through the material panel to validate the file version.";
				return false;
			}
			std::vector<std::string> applied;
			if (args.count("albedo")) { material->SetAlbedoTexture(arg("albedo")); applied.push_back("albedo"); }
			if (args.count("normal")) { material->SetNormalTexture(arg("normal")); applied.push_back("normal"); }
			if (args.count("baseColor"))
			{
				float rgba[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
				std::stringstream stream(arg("baseColor"));
				std::string part;
				int index = 0;
				while (std::getline(stream, part, ',') && index < 4)
					rgba[index++] = std::strtof(part.c_str(), nullptr);
				material->SetBaseColor(glm::vec4 { rgba[0], rgba[1], rgba[2], rgba[3] });
				applied.push_back("baseColor");
			}
			if (args.count("metallic")) { material->SetMetallic(std::strtof(arg("metallic").c_str(), nullptr)); applied.push_back("metallic"); }
			if (args.count("roughness")) { material->SetRoughness(std::strtof(arg("roughness").c_str(), nullptr)); applied.push_back("roughness"); }
			if (args.count("template"))
			{
				const std::string tplId = arg("template");
				const bool preserve = !args.count("preserve") || (arg("preserve") != "0" && arg("preserve") != "false");
				if (!MaterialLibrary::ApplyTemplate(*material, tplId, preserve))
				{
					error = "unknown material template: " + tplId;
					return false;
				}
				applied.push_back("template");
			}
			if (args.count("blendMode"))
			{
				const int bm = std::clamp(std::atoi(arg("blendMode").c_str()), 0, 3);
				material->SetBlendMode(static_cast<MaterialBlendMode>(bm));
				applied.push_back("blendMode");
			}
			if (args.count("shadingModel"))
			{
				const int sm = std::clamp(std::atoi(arg("shadingModel").c_str()), 0, 4);
				material->SetShadingModel(static_cast<MaterialShadingModel>(sm));
				applied.push_back("shadingModel");
			}
			if (args.count("doubleSided"))
			{
				material->SetDoubleSided(arg("doubleSided") == "1" || arg("doubleSided") == "true");
				applied.push_back("doubleSided");
			}
			if (applied.empty())
			{
				error = "nothing to set (albedo/normal/baseColor/metallic/roughness/blendMode/shadingModel/doubleSided/template)";
				return false;
			}
			if (draft) material->MarkDirty();
			bool saved = false;
			if (arg("save") == "1" || arg("save") == "true")
				saved = MaterialLibrary::Get().Save(material, path, nullptr);
			result = "revision=" + std::to_string(material->GetRevision()) + " saved=" + (saved ? "true" : "false");
			return true;
		}
// ----------------------------------------------------------------------------
		if (cmd == "audio.post")
		{
			std::string eventName = arg("event");
			if (eventName.empty())
				eventName = arg("name", "ui_click");

			const float x = args.count("x") ? std::strtof(arg("x").c_str(), nullptr) : 0.0f;
			const float y = args.count("y") ? std::strtof(arg("y").c_str(), nullptr) : 0.0f;
			const float z = args.count("z") ? std::strtof(arg("z").c_str(), nullptr) : 0.0f;
			const float volume = args.count("volume") ? std::strtof(arg("volume").c_str(), nullptr) : 1.0f;
			const float pitch = args.count("pitch") ? std::strtof(arg("pitch").c_str(), nullptr) : 1.0f;
			const bool loop = (arg("loop") == "1" || arg("loop") == "true");
			const bool is3D = (arg("is3D") == "1" || arg("is3D") == "true" || arg("is_3d") == "1" || arg("is_3d") == "true");

			const bool hasScreenX = (args.count("screen_x") || args.count("screenX"));
			const bool hasScreenY = (args.count("screen_y") || args.count("screenY"));
			const bool spatial2D = (arg("spatial2d") == "1" || arg("spatial2d") == "true" ||
			                        arg("spatial_2d") == "1" || arg("spatial_2d") == "true" ||
			                        hasScreenX || hasScreenY);

			float screenX = 0.0f;
			if (args.count("screen_x"))
				screenX = std::strtof(arg("screen_x").c_str(), nullptr);
			else if (args.count("screenX"))
				screenX = std::strtof(arg("screenX").c_str(), nullptr);
			else if (args.count("x"))
				screenX = std::strtof(arg("x").c_str(), nullptr);

			float screenY = 0.0f;
			if (args.count("screen_y"))
				screenY = std::strtof(arg("screen_y").c_str(), nullptr);
			else if (args.count("screenY"))
				screenY = std::strtof(arg("screenY").c_str(), nullptr);
			else if (args.count("y"))
				screenY = std::strtof(arg("y").c_str(), nullptr);

			auto& audio = Audio::AudioSystem::Get();
			Audio::VoiceHandle handle = Audio::kInvalidVoiceHandle;
			if (spatial2D)
			{
				handle = audio.PostEvent2D(eventName, glm::vec2(screenX, screenY), volume, pitch, loop);
			}
			else if (is3D || x != 0.0f || y != 0.0f || z != 0.0f)
			{
				handle = audio.PostEvent(eventName, glm::vec3(x, y, z), volume, pitch, loop);
			}
			else
			{
				handle = audio.PostEvent2D(eventName, volume, pitch, loop);
			}

			std::ostringstream out;
			out << "{\"voice_handle\":" << handle << ",\"event\":\"" << JsonEscape(eventName) << "\"}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.post_combo" || cmd == "audio.postCombo")
		{
			std::string eventName = arg("event");
			if (eventName.empty())
				eventName = arg("name", "ui_click");

			std::string comboGroup = arg("combo_group");
			if (comboGroup.empty())
				comboGroup = arg("comboGroup", "default");

			const float x = args.count("x") ? std::strtof(arg("x").c_str(), nullptr) :
				(args.count("screen_x") ? std::strtof(arg("screen_x").c_str(), nullptr) :
				(args.count("screenX") ? std::strtof(arg("screenX").c_str(), nullptr) : 0.0f));
			const float y = args.count("y") ? std::strtof(arg("y").c_str(), nullptr) :
				(args.count("screen_y") ? std::strtof(arg("screen_y").c_str(), nullptr) :
				(args.count("screenY") ? std::strtof(arg("screenY").c_str(), nullptr) : 0.0f));
			const float volume = args.count("volume") ? std::strtof(arg("volume").c_str(), nullptr) : 1.0f;

			auto& audio = Audio::AudioSystem::Get();
			const Audio::VoiceHandle handle = audio.PostComboEvent(eventName, comboGroup, glm::vec2(x, y), volume);

			std::ostringstream out;
			out << "{\"voice_handle\":" << handle
				<< ",\"combo_group\":\"" << JsonEscape(comboGroup) << "\""
				<< ",\"event\":\"" << JsonEscape(eventName) << "\"}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.stop_all")
		{
			const float fade = args.count("fade") ? std::strtof(arg("fade").c_str(), nullptr) : 0.05f;
			Audio::AudioSystem::Get().StopAll(fade);
			result = "{\"success\":true}";
			return true;
		}
		if (cmd == "audio.set_occlusion" || cmd == "audio.setOcclusion")
		{
			std::string handleStr = arg("voice_handle");
			if (handleStr.empty())
				handleStr = arg("handle");
			if (handleStr.empty())
				handleStr = arg("voiceHandle", "0");

			const Audio::VoiceHandle voiceHandle = static_cast<Audio::VoiceHandle>(std::strtoul(handleStr.c_str(), nullptr, 10));

			float occlusion = 0.0f;
			if (args.count("occlusion"))
				occlusion = std::clamp(std::strtof(arg("occlusion").c_str(), nullptr), 0.0f, 1.0f);
			else if (args.count("val"))
				occlusion = std::clamp(std::strtof(arg("val").c_str(), nullptr), 0.0f, 1.0f);
			else if (args.count("value"))
				occlusion = std::clamp(std::strtof(arg("value").c_str(), nullptr), 0.0f, 1.0f);

			auto& audio = Audio::AudioSystem::Get();
			Audio::AudioCommand cmdMsg;
			cmdMsg.type = Audio::AudioCommandType::SetVoiceOcclusion;
			cmdMsg.voiceHandle = voiceHandle;
			cmdMsg.floatParam0 = occlusion;
			audio.EnqueueCommand(cmdMsg);

			if (auto* v = audio.GetVoicePool().FindVoice(voiceHandle))
			{
				v->SetOcclusion(occlusion);
			}

			std::ostringstream out;
			out << "{\"voice_handle\":" << voiceHandle << ",\"occlusion\":" << occlusion << "}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.set_param" || cmd == "audio.setParam")
		{
			std::string name = arg("name");
			if (name.empty())
				name = arg("param");
			if (name.empty())
			{
				result = "{\"error\":\"Missing parameter name\"}";
				return false;
			}
			float val = 0.0f;
			if (args.count("value"))
				val = std::strtof(arg("value").c_str(), nullptr);
			else if (args.count("val"))
				val = std::strtof(arg("val").c_str(), nullptr);

			Audio::AudioSystem::Get().SetGlobalParameter(name, val);

			std::ostringstream out;
			out << "{\"name\":\"" << JsonEscape(name) << "\",\"value\":" << val << "}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.get_param" || cmd == "audio.getParam")
		{
			std::string name = arg("name");
			if (name.empty())
				name = arg("param");
			if (name.empty())
			{
				result = "{\"error\":\"Missing parameter name\"}";
				return false;
			}

			const float val = Audio::AudioSystem::Get().GetGlobalParameter(name);

			std::ostringstream out;
			out << "{\"name\":\"" << JsonEscape(name) << "\",\"value\":" << val << "}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.list_events" || cmd == "audio.listEvents")
		{
			auto& audio = Audio::AudioSystem::Get();
			const std::vector<std::string> eventIds = audio.GetRegisteredSoundEventIds();

			std::ostringstream out;
			out << "{\"count\":" << eventIds.size() << ",\"events\":[";
			bool first = true;
			for (const auto& eventId : eventIds)
			{
				const Audio::SoundEvent* evt = audio.FindSoundEvent(eventId);
				if (!evt)
					continue;

				if (!first)
					out << ",";
				first = false;

				const auto& sp = evt->GetSpatial();
				const bool is3D = (sp.is3D || sp.mode == Audio::SpatialMode::Spatial3D);

				out << "{"
					<< "\"id\":\"" << JsonEscape(eventId) << "\","
					<< "\"bus\":" << evt->GetBusId() << ","
					<< "\"is_3d\":" << (is3D ? "true" : "false") << ","
					<< "\"min_dist\":" << sp.minDistance << ","
					<< "\"max_dist\":" << sp.maxDistance
					<< "}";
			}
			out << "]}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.capture")
		{
			uint32_t durationMs = 1000;
			if (args.count("duration_ms"))
				durationMs = static_cast<uint32_t>(std::strtoul(arg("duration_ms").c_str(), nullptr, 10));
			else if (args.count("durationMs"))
				durationMs = static_cast<uint32_t>(std::strtoul(arg("durationMs").c_str(), nullptr, 10));
			else if (args.count("duration"))
				durationMs = static_cast<uint32_t>(std::strtoul(arg("duration").c_str(), nullptr, 10));

			if (durationMs == 0)
				durationMs = 1000;

			auto& audio = Audio::AudioSystem::Get();
			auto* nullBackend = dynamic_cast<Audio::AudioNullBackend*>(audio.GetBackend());

			float peakDb = -96.0f;
			float rmsDb = -96.0f;
			float lufs = -96.0f;
			bool clipping = false;

			if (nullBackend)
			{
				nullBackend->ClearCapture();
				const float seconds = static_cast<float>(durationMs) / 1000.0f;
				nullBackend->StepSeconds(seconds);

				Audio::AudioBuffer captured = nullBackend->ExportCapturedBuffer();
				const float peakLinear = captured.CalculatePeak();
				const float rmsLinear = captured.CalculateRms();
				peakDb = Audio::LinearToDb(peakLinear);
				rmsDb = Audio::LinearToDb(rmsLinear);
				lufs = captured.EstimateLufs();
				clipping = (peakLinear >= 1.0f || peakDb >= 0.0f);
			}
			else
			{
				if (const auto* master = audio.GetMixerGraph().FindBus(Audio::kBusMaster))
				{
					const auto meter = master->GetMeter();
					peakDb = std::max(meter.leftPeakDb, meter.rightPeakDb);
					rmsDb = std::max(meter.leftRmsDb, meter.rightRmsDb);
					lufs = (rmsDb > -96.0f) ? (rmsDb - 0.691f) : -96.0f;
					clipping = (peakDb >= 0.0f);
				}
			}

			std::ostringstream out;
			out << "{"
				<< "\"duration_ms\":" << durationMs
				<< ",\"peak_db\":" << peakDb
				<< ",\"rms_db\":" << rmsDb
				<< ",\"lufs\":" << lufs
				<< ",\"clipping\":" << (clipping ? "true" : "false")
				<< "}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.get_stats")
		{
			auto& audio = Audio::AudioSystem::Get();
			const bool initialized = audio.IsInitialized();
			const uint32_t physical = audio.GetVoicePool().GetActivePhysicalVoiceCount();
			const uint32_t virtualVoices = audio.GetVoicePool().GetActiveVirtualVoiceCount();
			const size_t registeredEvents = audio.GetRegisteredSoundEventIds().size();

			const double dspFramesSec = static_cast<double>(audio.GetMusic().GetDspClockFrames()) / static_cast<double>(Audio::kDefaultSampleRate);
			const double dspTime = (dspFramesSec > 0.0) ? dspFramesSec : static_cast<double>(audio.GetTotalTimeSeconds());

			glm::vec3 listenerPos(0.0f);
			bool foundListener = false;
			if (m_ActiveScene)
			{
				const auto& reg = m_ActiveScene->GetRegistry();
				auto listenerView = reg.view<AudioListenerComponent, TransformComponent>();
				for (auto entity : listenerView)
				{
					const auto& listener = listenerView.get<AudioListenerComponent>(entity);
					if (listener.Active)
					{
						const auto& transform = listenerView.get<TransformComponent>(entity);
						listenerPos = transform.Location;
						foundListener = true;
						break;
					}
				}
			}
			if (!foundListener)
			{
				listenerPos = m_EditorCamera3D.GetPosition();
			}

			const bool isBeat = audio.IsBeatDetected();

			bool clipping = false;
			if (const auto* master = audio.GetMixerGraph().FindBus(Audio::kBusMaster))
			{
				const auto meter = master->GetMeter();
				const float peakDb = std::max(meter.leftPeakDb, meter.rightPeakDb);
				clipping = (peakDb >= 0.0f);
			}
			if (!clipping && audio.GetProfiler().IsMasterClipping())
			{
				clipping = true;
			}
			auto* nullBackend = dynamic_cast<Audio::AudioNullBackend*>(audio.GetBackend());
			if (!clipping && nullBackend && !nullBackend->GetCapturedLeft().empty())
			{
				const auto& left = nullBackend->GetCapturedLeft();
				const auto& right = nullBackend->GetCapturedRight();
				const size_t checkCount = std::min<size_t>(256, left.size());
				for (size_t i = left.size() - checkCount; i < left.size(); ++i)
				{
					if (std::abs(left[i]) >= 1.0f || std::abs(right[i]) >= 1.0f)
					{
						clipping = true;
						break;
					}
				}
			}

			std::vector<float> spectrum;
			audio.GetSpectrum(spectrum, 8);
			if (spectrum.size() < 8)
			{
				spectrum.resize(8, 0.0f);
			}
			bool allZero = true;
			for (float s : spectrum)
			{
				if (s > 0.0001f) { allZero = false; break; }
			}
			if (allZero)
			{
				const auto fallbackSpectrum = ComputeSpectrumSummary(audio);
				if (!fallbackSpectrum.empty())
				{
					spectrum = fallbackSpectrum;
				}
			}

			std::ostringstream out;
			out << "{"
				<< "\"initialized\":" << (initialized ? "true" : "false")
				<< ",\"physical_voices\":" << physical
				<< ",\"virtual_voices\":" << virtualVoices
				<< ",\"registered_events\":" << registeredEvents
				<< ",\"dsp_time\":" << dspTime
				<< ",\"is_beat\":" << (isBeat ? "true" : "false")
				<< ",\"clipping\":" << (clipping ? "true" : "false")
				<< ",\"spectrum_summary\":[";
			for (size_t i = 0; i < spectrum.size(); ++i)
			{
				if (i > 0)
					out << ",";
				out << spectrum[i];
			}
			out << "]"
				<< ",\"listener_pos\":{\"x\":" << listenerPos.x << ",\"y\":" << listenerPos.y << ",\"z\":" << listenerPos.z << "}"
				<< "}";
			result = out.str();
			return true;
		}
		if (cmd == "audio.validate")
		{
			auto& audio = Audio::AudioSystem::Get();
			const std::vector<std::string> eventIds = audio.GetRegisteredSoundEventIds();
			std::vector<std::string> errors;

			for (const auto& eventId : eventIds)
			{
				const Audio::SoundEvent* evt = audio.FindSoundEvent(eventId);
				if (!evt)
				{
					errors.push_back("Event not found: " + eventId);
					continue;
				}

				const auto& root = evt->GetRootContainer();
				if (!root)
				{
					errors.push_back("Event '" + eventId + "' has null root container");
					continue;
				}

				std::vector<std::string> assetPaths;
				CollectSoundVariations(root, assetPaths);
				for (const auto& assetPath : assetPaths)
				{
					if (assetPath.empty())
					{
						errors.push_back("Event '" + eventId + "' has empty asset path");
						continue;
					}
					if (!audio.FindAudioBuffer(assetPath))
					{
						errors.push_back("Event '" + eventId + "' missing audio buffer for asset: " + assetPath);
					}
				}
			}

			std::ostringstream out;
			out << "{"
				<< "\"valid\":" << (errors.empty() ? "true" : "false")
				<< ",\"events_checked\":" << eventIds.size()
				<< ",\"errors\":[";
			for (size_t i = 0; i < errors.size(); ++i)
			{
				if (i > 0)
					out << ",";
				out << "\"" << JsonEscape(errors[i]) << "\"";
			}
			out << "]}";
			result = out.str();
			return true;
		}

// ----------------------------------------------------------------------------
		if (cmd == "record.start" || cmd == "record.stop" || cmd == "replay")
		{
			if (cmd == "record.start")
			{
				const std::string path = arg("path");
				if (path.empty())
				{
					error = "missing path";
					return false;
				}
				if (Ai::IsUiSourceTarget(std::filesystem::u8path(path)))
				{
					error = Ai::UiSourceWriteDiagnostic;
					return false;
				}
				StartAiRecording(path);
				result = "recording to " + path;
				return true;
			}
			if (cmd == "record.stop")
			{
				const size_t count = StopAiRecording();
				result = "recorded " + std::to_string(count) + " commands";
				return true;
			}
			const std::string path = arg("path");
			std::ifstream file(path);
			if (!file)
			{
				error = "cannot open script: " + path;
				return false;
			}
			size_t executed = 0;
			size_t skipped = 0;
			std::string line;
			while (std::getline(file, line))
			{
				const auto objectStart = line.find('{');
				if (objectStart == std::string::npos)
					continue;
				std::map<std::string, std::string> fields;
				if (!Editor::AiControlServer::ParseFlatJson(line.substr(objectStart), &fields, nullptr))
				{
					++skipped;
					continue;
				}
				const std::string nested = fields.count("cmd") ? fields["cmd"] : std::string();
				if (nested.empty() || nested == "record.start" || nested == "record.stop"
					|| nested == "replay" || nested == "quit")
				{
					++skipped;
					continue;
				}
				std::string nestedResult;
				std::string nestedError;
				if (ExecuteAiCommand(nested, fields, nestedResult, nestedError))
					++executed;
				else
					++skipped;
			}
			result = "replayed executed=" + std::to_string(executed) + " skipped=" + std::to_string(skipped);
			return true;
		}
		if (cmd == "scene.query")
		{
			const std::string filterName = arg("name");
			const std::string filterComp = arg("component");
			std::ostringstream out;
			out << "[";
			bool first = true;
			if (m_ActiveScene)
			{
				const Scene& scene = *m_ActiveScene;
				const entt::registry& registry = scene.GetRegistry();
				for (auto handle : registry.view<TagComponent>())
				{
					const std::string& tag = StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag);
					if (!filterName.empty() && tag.find(filterName) == std::string::npos)
						continue;
					if (!filterComp.empty())
					{
						bool hasComp = false;
						if (filterComp == "TagComponent" || filterComp == "Tag")
							hasComp = registry.all_of<TagComponent>(handle);
						else if (filterComp == "TransformComponent" || filterComp == "Transform")
							hasComp = registry.all_of<TransformComponent>(handle);
						else if (filterComp == "MeshRendererComponent" || filterComp == "MeshRenderer")
							hasComp = registry.all_of<MeshRendererComponent>(handle);
						else if (filterComp == "CameraComponent" || filterComp == "Camera")
							hasComp = registry.all_of<CameraComponent>(handle);
						else
							hasComp = true;
						if (!hasComp)
							continue;
					}
					if (!first)
						out << ",";
					first = false;
					out << "{\"handle\":" << static_cast<uint32_t>(handle)
						<< ",\"name\":\"" << JsonEscape(tag) << "\"";
					if (const auto* tr = registry.try_get<TransformComponent>(handle))
					{
						out << ",\"location\":[" << tr->Location.x << "," << tr->Location.y << "," << tr->Location.z << "]";
					}
					out << "}";
				}
			}
			out << "]";
			result = out.str();
			return true;
		}
		if (!s_InEditorCommandDispatch && World::Ai::CommandRegistry::Get().HasCommand(cmd))
		{
			return World::Ai::CommandRegistry::Get().Dispatch(cmd, args, result, error);
		}
		error = "unknown command '" + cmd + "'";
		return false;
	}
}


