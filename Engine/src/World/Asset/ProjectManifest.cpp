#include "wldpch.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>

#include <charconv>
#include <fstream>
#include <sstream>
#include <string_view>

namespace World::Asset
{
	CollisionResponseContainer::CollisionResponseContainer(CollisionResponse defaultResponse)
	{
		SetAll(defaultResponse);
	}

	CollisionResponse CollisionResponseContainer::GetResponse(uint8_t channel) const
	{
		if (channel >= 64) return CollisionResponse::Ignore;
		if (channel < 32)
		{
			uint64_t val = (Low >> (channel * 2)) & 0x3ull;
			return static_cast<CollisionResponse>(val);
		}
		else
		{
			uint8_t ch = channel - 32;
			uint64_t val = (High >> (ch * 2)) & 0x3ull;
			return static_cast<CollisionResponse>(val);
		}
	}

	void CollisionResponseContainer::SetResponse(uint8_t channel, CollisionResponse response)
	{
		if (channel >= 64) return;
		uint64_t respVal = static_cast<uint64_t>(response) & 0x3ull;
		if (channel < 32)
		{
			uint64_t shift = channel * 2;
			Low &= ~(0x3ull << shift);
			Low |= (respVal << shift);
		}
		else
		{
			uint64_t shift = (channel - 32) * 2;
			High &= ~(0x3ull << shift);
			High |= (respVal << shift);
		}
	}

	void CollisionResponseContainer::SetAll(CollisionResponse response)
	{
		uint64_t respVal = static_cast<uint64_t>(response) & 0x3ull;
		uint64_t pattern = 0;
		for (size_t i = 0; i < 32; ++i)
		{
			pattern |= (respVal << (i * 2));
		}
		Low = pattern;
		High = pattern;
	}

	CollisionChannelConfig::CollisionChannelConfig()
	{
		ChannelNames[0] = "Default";      ChannelTypes[0] = CollisionChannelType::Object;
		ChannelNames[1] = "Static";       ChannelTypes[1] = CollisionChannelType::Object;
		ChannelNames[2] = "Pawn";         ChannelTypes[2] = CollisionChannelType::Object;
		ChannelNames[3] = "Dynamic";      ChannelTypes[3] = CollisionChannelType::Object;
		ChannelNames[4] = "TriggerZone";  ChannelTypes[4] = CollisionChannelType::Object;
		ChannelNames[5] = "Water";        ChannelTypes[5] = CollisionChannelType::Object;
		ChannelNames[6] = "Destructible"; ChannelTypes[6] = CollisionChannelType::Object;
		ChannelNames[7] = "Vehicle";      ChannelTypes[7] = CollisionChannelType::Object;
		ChannelNames[8] = "Ragdoll";      ChannelTypes[8] = CollisionChannelType::Object;
		ChannelNames[9] = "Foliage";      ChannelTypes[9] = CollisionChannelType::Object;
		ChannelNames[10] = "Debris";      ChannelTypes[10] = CollisionChannelType::Object;
		ChannelNames[11] = "Shield";      ChannelTypes[11] = CollisionChannelType::Object;

		ChannelNames[48] = "Visibility";      ChannelTypes[48] = CollisionChannelType::Trace;
		ChannelNames[49] = "Camera";          ChannelTypes[49] = CollisionChannelType::Trace;
		ChannelNames[50] = "WeaponBullet";    ChannelTypes[50] = CollisionChannelType::Trace;
		ChannelNames[51] = "WeaponLaser";     ChannelTypes[51] = CollisionChannelType::Trace;
		ChannelNames[52] = "Interact";        ChannelTypes[52] = CollisionChannelType::Trace;
		ChannelNames[53] = "AiSight";         ChannelTypes[53] = CollisionChannelType::Trace;
		ChannelNames[54] = "AudioOcclusion";  ChannelTypes[54] = CollisionChannelType::Trace;
		ChannelNames[55] = "GroundSnap";      ChannelTypes[55] = CollisionChannelType::Trace;

		for (size_t i = 0; i < kMaxChannels; ++i)
		{
			Matrix[i].SetAll(CollisionResponse::Block);
		}

		SetCollisionResponse(4, 1, CollisionResponse::Ignore);
		SetCollisionResponse(4, 2, CollisionResponse::Overlap);
		SetCollisionResponse(4, 7, CollisionResponse::Overlap);

		SetCollisionResponse(9, 2, CollisionResponse::Overlap);

		SetCollisionResponse(5, 2, CollisionResponse::Overlap);
		SetCollisionResponse(5, 7, CollisionResponse::Overlap);

		SetCollisionResponse(10, 2, CollisionResponse::Ignore);

		SetCollisionResponse(48, 4, CollisionResponse::Ignore);
		SetCollisionResponse(48, 5, CollisionResponse::Ignore);
		SetCollisionResponse(48, 9, CollisionResponse::Ignore);
		SetCollisionResponse(48, 10, CollisionResponse::Ignore);

		SetCollisionResponse(49, 2, CollisionResponse::Ignore);
		SetCollisionResponse(49, 7, CollisionResponse::Ignore);
		SetCollisionResponse(49, 4, CollisionResponse::Ignore);
		SetCollisionResponse(49, 5, CollisionResponse::Ignore);
		SetCollisionResponse(49, 9, CollisionResponse::Ignore);
		SetCollisionResponse(49, 10, CollisionResponse::Ignore);

		SetCollisionResponse(50, 4, CollisionResponse::Ignore);
		SetCollisionResponse(50, 5, CollisionResponse::Ignore);
		SetCollisionResponse(50, 10, CollisionResponse::Ignore);

		CollisionProfile blockAll;
		blockAll.Name = "BlockAll";
		blockAll.ObjectType = 0;
		blockAll.Responses.SetAll(CollisionResponse::Block);
		Profiles.push_back(blockAll);

		CollisionProfile overlapAll;
		overlapAll.Name = "OverlapAll";
		overlapAll.ObjectType = 0;
		overlapAll.Responses.SetAll(CollisionResponse::Overlap);
		Profiles.push_back(overlapAll);

		CollisionProfile pawnProfile;
		pawnProfile.Name = "Pawn";
		pawnProfile.ObjectType = 2; // Pawn
		pawnProfile.Responses.SetAll(CollisionResponse::Block);
		pawnProfile.Responses.SetResponse(4, CollisionResponse::Overlap); // TriggerZone
		pawnProfile.Responses.SetResponse(9, CollisionResponse::Overlap); // Foliage
		pawnProfile.Responses.SetResponse(49, CollisionResponse::Ignore); // Camera
		Profiles.push_back(pawnProfile);

		CollisionProfile glass;
		glass.Name = "Glass";
		glass.ObjectType = 1; // Static
		glass.Responses.SetAll(CollisionResponse::Block);
		glass.Responses.SetResponse(48, CollisionResponse::Ignore);
		glass.Responses.SetResponse(49, CollisionResponse::Ignore);
		Profiles.push_back(glass);

		CollisionProfile invisibleWall;
		invisibleWall.Name = "InvisibleWall";
		invisibleWall.ObjectType = 1; // Static
		invisibleWall.Responses.SetAll(CollisionResponse::Ignore);
		invisibleWall.Responses.SetResponse(2, CollisionResponse::Block);
		invisibleWall.Responses.SetResponse(7, CollisionResponse::Block);
		Profiles.push_back(invisibleWall);

		CollisionProfile triggerOnly;
		triggerOnly.Name = "TriggerOnly";
		triggerOnly.ObjectType = 4; // TriggerZone
		triggerOnly.Responses.SetAll(CollisionResponse::Ignore);
		triggerOnly.Responses.SetResponse(2, CollisionResponse::Overlap); // Pawn Overlap
		triggerOnly.Responses.SetResponse(7, CollisionResponse::Overlap); // Vehicle Overlap
		Profiles.push_back(triggerOnly);

		CollisionProfile noCollision;
		noCollision.Name = "NoCollision";
		noCollision.ObjectType = 0;
		noCollision.Responses.SetAll(CollisionResponse::Ignore);
		Profiles.push_back(noCollision);
	}

	CollisionChannelConfig CollisionChannelConfig::Default()
	{
		return CollisionChannelConfig();
	}

	bool CollisionChannelConfig::IsDefault() const
	{
		const CollisionChannelConfig def = Default();
		return ChannelNames == def.ChannelNames && ChannelTypes == def.ChannelTypes &&
		       Matrix == def.Matrix && Profiles == def.Profiles;
	}

	bool CollisionChannelConfig::SetChannelName(uint8_t index, std::string_view name)
	{
		if (index >= kMaxChannels) return false;
		ChannelNames[index] = std::string(name);
		return true;
	}

	std::string_view CollisionChannelConfig::GetChannelName(uint8_t index) const
	{
		if (index >= kMaxChannels) return "";
		return ChannelNames[index];
	}

	bool CollisionChannelConfig::SetChannelType(uint8_t index, CollisionChannelType type)
	{
		if (index >= kMaxChannels) return false;
		ChannelTypes[index] = type;
		return true;
	}

	CollisionChannelType CollisionChannelConfig::GetChannelType(uint8_t index) const
	{
		if (index >= kMaxChannels) return CollisionChannelType::Object;
		return ChannelTypes[index];
	}

	void CollisionChannelConfig::SetCollisionResponse(uint8_t channelA, uint8_t channelB, CollisionResponse response)
	{
		if (channelA >= kMaxChannels || channelB >= kMaxChannels) return;
		Matrix[channelA].SetResponse(channelB, response);
		Matrix[channelB].SetResponse(channelA, response);
	}

	CollisionResponse CollisionChannelConfig::GetCollisionResponse(uint8_t channelA, uint8_t channelB) const
	{
		if (channelA >= kMaxChannels || channelB >= kMaxChannels) return CollisionResponse::Ignore;
		return Matrix[channelA].GetResponse(channelB);
	}

	CollisionResponse CollisionChannelConfig::EvaluateInteraction(uint8_t channelA, uint8_t channelB) const
	{
		if (channelA >= kMaxChannels || channelB >= kMaxChannels) return CollisionResponse::Ignore;
		CollisionResponse a_to_b = Matrix[channelA].GetResponse(channelB);
		CollisionResponse b_to_a = Matrix[channelB].GetResponse(channelA);
		return CollisionResponseContainer::Combine(a_to_b, b_to_a);
	}

	void CollisionChannelConfig::SetCollision(uint8_t channelA, uint8_t channelB, bool collide)
	{
		SetCollisionResponse(channelA, channelB, collide ? CollisionResponse::Block : CollisionResponse::Ignore);
	}

	bool CollisionChannelConfig::GetCollision(uint8_t channelA, uint8_t channelB) const
	{
		return EvaluateInteraction(channelA, channelB) == CollisionResponse::Block;
	}

	uint32_t CollisionChannelConfig::GetMask(uint8_t channel) const
	{
		return static_cast<uint32_t>(GetMask64(channel) & 0xFFFFFFFFull);
	}

	uint64_t CollisionChannelConfig::GetMask64(uint8_t channel) const
	{
		if (channel >= kMaxChannels) return 0xFFFFFFFFFFFFFFFFull;
		uint64_t mask = 0;
		for (size_t i = 0; i < kMaxChannels; ++i)
		{
			if (EvaluateInteraction(channel, static_cast<uint8_t>(i)) == CollisionResponse::Block)
			{
				mask |= (1ull << i);
			}
		}
		return mask;
	}

	int CollisionChannelConfig::FindChannelIndex(std::string_view name) const
	{
		if (name.empty()) return -1;
		for (size_t i = 0; i < kMaxChannels; ++i)
		{
			if (ChannelNames[i] == name)
				return static_cast<int>(i);
		}
		return -1;
	}

	const CollisionProfile* CollisionChannelConfig::FindProfile(std::string_view name) const
	{
		if (name.empty()) return nullptr;
		for (const auto& profile : Profiles)
		{
			if (profile.Name == name)
				return &profile;
		}
		return nullptr;
	}

	namespace
	{
		bool ValidateRelativePath(const std::string& raw, std::string* normalized, std::string* error)
		{
			if (raw.empty())
			{
				if (error) *error = "path must not be empty";
				return false;
			}
			if (raw.find('\\') != std::string::npos)
			{
				if (error) *error = "path must use '/' separators: " + raw;
				return false;
			}
			const std::filesystem::path path(raw);
			if (path.is_absolute() || path.has_root_name())
			{
				if (error) *error = "path must be relative: " + raw;
				return false;
			}
			for (const auto& part : path)
				if (part == "..")
				{
					if (error) *error = "path must not contain '..': " + raw;
					return false;
				}
			std::string cleaned;
			for (const auto& part : path)
			{
				if (!cleaned.empty() && cleaned.back() != '/')
					cleaned += '/';
				cleaned += part.string();
			}
			if (normalized)
				*normalized = cleaned.empty() ? raw : cleaned;
			return true;
		}

		bool ValidateManifest(ProjectManifest& manifest, std::string* error)
		{
			if (manifest.Id.empty())
			{
				if (error) *error = "manifest 'id' must not be empty";
				return false;
			}
			std::string contentRoot;
			if (!ValidateRelativePath(manifest.ContentRoot.generic_string(), &contentRoot, error))
				return false;
			manifest.ContentRoot = contentRoot;
			if (manifest.StartScene.empty() ||
				!ValidateRelativePath(manifest.StartScene, &manifest.StartScene, error))
				return false;
			if (manifest.Renderer != "opengl" && manifest.Renderer != "vulkan")
			{
				if (error) *error = "renderer must be 'opengl' or 'vulkan': " + manifest.Renderer;
				return false;
			}
			const RenderingSettings& rendering = manifest.Rendering;
			const uint32_t shadowSize = rendering.ShadowMapSize;
			if (shadowSize < 256 || shadowSize > 4096 || (shadowSize & (shadowSize - 1)) != 0)
			{
				if (error) *error = "rendering.shadow_map_size must be a power of two in [256, 4096]: "
					+ std::to_string(shadowSize);
				return false;
			}
			if (rendering.MaxDirectionalLights < 1 || rendering.MaxDirectionalLights > 2)
			{
				if (error) *error = "rendering.max_directional_lights must be in [1, 2]: "
					+ std::to_string(rendering.MaxDirectionalLights);
				return false;
			}
			if (rendering.MaxPointLights > 7)
			{
				if (error) *error = "rendering.max_point_lights must be in [0, 7]: "
					+ std::to_string(rendering.MaxPointLights);
				return false;
			}
			if (rendering.MaxDirectionalLights + rendering.MaxPointLights > 8)
			{
				if (error) *error = "rendering light limits exceed the 8-light UBO capacity";
				return false;
			}
			if (rendering.Anisotropy < 1 || rendering.Anisotropy > 16)
			{
				if (error) *error = "rendering.anisotropy must be in [1, 16]: "
					+ std::to_string(rendering.Anisotropy);
				return false;
			}
			if (!RenderingSettings::IsValidMsaa(rendering.Msaa))
			{
				if (error) *error = "rendering.msaa must be 1, 2, 4 or 8: "
					+ std::to_string(rendering.Msaa);
				return false;
			}
			if (!std::isfinite(rendering.RenderScale) ||
				rendering.RenderScale < RenderingSettings::MinRenderScale ||
				rendering.RenderScale > RenderingSettings::MaxRenderScale)
			{
				if (error) *error = "rendering.render_scale must be in [0.25, 2.0]: "
					+ std::to_string(rendering.RenderScale);
				return false;
			}
			if (manifest.Physics.FixedStepHz < 1 || manifest.Physics.FixedStepHz > 240)
			{
				if (error) *error = "physics.fixed_step_hz must be in [1, 240]: "
					+ std::to_string(manifest.Physics.FixedStepHz);
				return false;
			}
			if (!std::isfinite(manifest.Physics.Gravity))
			{
				if (error) *error = "physics.gravity must be a finite number";
				return false;
			}
			if (!std::isfinite(manifest.ImportDefaults.Scale) || manifest.ImportDefaults.Scale <= 0.0f)
			{
				if (error) *error = "imports.scale must be a positive finite number: "
					+ std::to_string(manifest.ImportDefaults.Scale);
				return false;
			}
			if (manifest.ImportDefaults.UpAxis > 1)
			{
				if (error) *error = "imports.up_axis must be 'Y' or 'Z'";
				return false;
			}
			if (!std::isfinite(manifest.ImportDefaults.AnimationSampleRate)
				|| manifest.ImportDefaults.AnimationSampleRate < 1.0f
				|| manifest.ImportDefaults.AnimationSampleRate > 120.0f)
			{
				if (error) *error = "imports.animation_sample_rate must be in [1, 120]: "
					+ std::to_string(manifest.ImportDefaults.AnimationSampleRate);
				return false;
			}
			for (std::string& package : manifest.Packages)
				if (!ValidateRelativePath(package, &package, error))
					return false;
			const auto validatePluginIds = [error](const char* key, const std::vector<std::string>& ids)
			{
				for (const std::string& id : ids)
				{
					if (id.empty())
					{
						if (error) *error = std::string("plugins.") + key + " must not contain empty ids";
						return false;
					}
				}
				return true;
			};
			if (!validatePluginIds("enabled", manifest.Plugins.Enabled)
				|| !validatePluginIds("tolerate_missing", manifest.Plugins.TolerateMissing)
				|| !validatePluginIds("shipped", manifest.Plugins.Shipped))
				return false;
			return true;
		}

		//

		constexpr size_t kNoLine = static_cast<size_t>(-1);

		bool IsBlankOrComment(const std::string& text)
		{
			size_t offset = 0;
			while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t'))
				++offset;
			return offset >= text.size() || text[offset] == '#';
		}

		struct TextLine
		{
			std::string Text;
			std::string Eol;
		};

		std::vector<TextLine> SplitLines(const std::string& text)
		{
			std::vector<TextLine> lines;
			size_t offset = 0;
			while (offset < text.size())
			{
				const size_t newline = text.find('\n', offset);
				if (newline == std::string::npos)
				{
					lines.push_back({ text.substr(offset), std::string() });
					break;
				}
				size_t end = newline;
				std::string eol = "\n";
				if (end > offset && text[end - 1] == '\r')
				{
					--end;
					eol = "\r\n";
				}
				lines.push_back({ text.substr(offset, end - offset), eol });
				offset = newline + 1;
			}
			return lines;
		}

		std::string JoinLines(const std::vector<TextLine>& lines)
		{
			std::string text;
			for (const TextLine& line : lines)
			{
				text += line.Text;
				text += line.Eol;
			}
			return text;
		}

		std::string FileEol(const std::vector<TextLine>& lines)
		{
			for (const TextLine& line : lines)
				if (!line.Eol.empty())
					return line.Eol;
			return "\n";
		}

		bool MatchKeyLine(const std::string& text, std::string_view key, size_t* indent,
			size_t* valueStart, size_t* commentStart)
		{
			size_t offset = 0;
			while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t'))
				++offset;
			if (text.compare(offset, key.size(), key) != 0)
				return false;
			const size_t colon = offset + key.size();
			if (colon >= text.size() || text[colon] != ':')
				return false;
			size_t value = colon + 1;
			while (value < text.size() && (text[value] == ' ' || text[value] == '\t'))
				++value;
			size_t comment = text.size();
			bool inSingle = false;
			bool inDouble = false;
			for (size_t i = value; i < text.size(); ++i)
			{
				const char c = text[i];
				if (c == '\'' && !inDouble)
					inSingle = !inSingle;
				else if (c == '"' && !inSingle)
					inDouble = !inDouble;
				else if (c == '#' && !inSingle && !inDouble &&
					(i == value || text[i - 1] == ' ' || text[i - 1] == '\t'))
				{
					comment = i;
					break;
				}
			}
			if (indent) *indent = offset;
			if (valueStart) *valueStart = value;
			if (commentStart) *commentStart = comment;
			return true;
		}

		std::string ReplaceKeyLineValue(const std::string& text, std::string_view key, const std::string& value)
		{
			size_t valueStart = 0;
			size_t commentStart = 0;
			if (!MatchKeyLine(text, key, nullptr, &valueStart, &commentStart))
				return text;
			size_t valueEnd = commentStart;
			while (valueEnd > valueStart && (text[valueEnd - 1] == ' ' || text[valueEnd - 1] == '\t'))
				--valueEnd;
			std::string updated = text.substr(0, valueStart);
			if (updated.empty() || (updated.back() != ' ' && updated.back() != '\t'))
				updated += ' ';
			updated += value;
			const std::string tail = text.substr(valueEnd);
			if (!tail.empty() && tail[0] == '#')
				updated += ' ';
			updated += tail;
			return updated;
		}

		std::string FormatBoolValue(bool value)
		{
			return value ? "true" : "false";
		}

		std::string FormatFloatValue(float value)
		{
			char buffer[64];
			const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
			std::string text;
			if (result.ec == std::errc())
				text.assign(buffer, result.ptr);
			else
				text = std::to_string(value);
			if (text.find_first_of(".eE") == std::string::npos &&
				text.find("inf") == std::string::npos && text.find("nan") == std::string::npos)
				text += ".0";
			return text;
		}

		size_t FindTopLevelKey(const std::vector<TextLine>& lines, std::string_view key)
		{
			for (size_t i = 0; i < lines.size(); ++i)
			{
				size_t indent = 0;
				if (MatchKeyLine(lines[i].Text, key, &indent, nullptr, nullptr) && indent == 0)
					return i;
			}
			return kNoLine;
		}

		size_t FindBlockKey(const std::vector<TextLine>& lines, size_t blockStart, size_t blockEnd,
			std::string_view key)
		{
			for (size_t i = blockStart + 1; i < blockEnd; ++i)
			{
				size_t indent = 0;
				if (MatchKeyLine(lines[i].Text, key, &indent, nullptr, nullptr) && indent > 0)
					return i;
			}
			return kNoLine;
		}

		size_t BlockEnd(const std::vector<TextLine>& lines, size_t blockStart)
		{
			for (size_t i = blockStart + 1; i < lines.size(); ++i)
				if (!IsBlankOrComment(lines[i].Text) && lines[i].Text[0] != ' ' && lines[i].Text[0] != '\t')
					return i;
			return lines.size();
		}

		size_t BlockContentEnd(const std::vector<TextLine>& lines, size_t blockStart, size_t blockEnd)
		{
			size_t end = blockStart + 1;
			for (size_t i = blockStart + 1; i < blockEnd; ++i)
				if (!IsBlankOrComment(lines[i].Text))
					end = i + 1;
			return end;
		}

		std::string BlockIndent(const std::vector<TextLine>& lines, size_t blockStart, size_t blockEnd)
		{
			for (size_t i = blockStart + 1; i < blockEnd; ++i)
			{
				const std::string& text = lines[i].Text;
				if (IsBlankOrComment(text))
					continue;
				size_t indent = 0;
				while (indent < text.size() && (text[indent] == ' ' || text[indent] == '\t'))
					++indent;
				if (indent > 0)
					return text.substr(0, indent);
				break;
			}
			return "  ";
		}

		struct ManifestKeyValue
		{
			const char* Key;
			std::string Value;
		};

		std::vector<ManifestKeyValue> TopLevelKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "id", manifest.Id },
				{ "version", manifest.Version },
				{ "content_root", manifest.ContentRoot.generic_string() },
				{ "start_scene", manifest.StartScene },
				{ "renderer", manifest.Renderer },
			};
		}

		std::vector<ManifestKeyValue> RenderingKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "culling", FormatBoolValue(manifest.Rendering.Culling) },
				{ "shadows", FormatBoolValue(manifest.Rendering.Shadows) },
				{ "shadow_map_size", std::to_string(manifest.Rendering.ShadowMapSize) },
				{ "max_directional_lights", std::to_string(manifest.Rendering.MaxDirectionalLights) },
				{ "max_point_lights", std::to_string(manifest.Rendering.MaxPointLights) },
				{ "gpu_timing", FormatBoolValue(manifest.Rendering.GpuTiming) },
				{ "vsync", FormatBoolValue(manifest.Rendering.Vsync) },
				{ "instancing", FormatBoolValue(manifest.Rendering.Instancing) },
				{ "anisotropy", std::to_string(manifest.Rendering.Anisotropy) },
				{ "msaa", std::to_string(manifest.Rendering.Msaa) },
				{ "render_scale", FormatFloatValue(manifest.Rendering.RenderScale) },
			};
		}

		std::vector<ManifestKeyValue> PhysicsKeyValues(const ProjectManifest& manifest, bool includeMultithreaded)
		{
			std::vector<ManifestKeyValue> values = {
				{ "fixed_step_hz", std::to_string(manifest.Physics.FixedStepHz) },
				{ "gravity", FormatFloatValue(manifest.Physics.Gravity) },
			};
			if (includeMultithreaded)
				values.push_back({ "multithreaded", FormatBoolValue(manifest.Physics.Multithreaded) });
			return values;
		}

		std::vector<ManifestKeyValue> StreamingKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "cell_size", std::to_string(manifest.Streaming.CellSize) },
				{ "plane", "\"" + manifest.Streaming.Plane + "\"" },
				{ "view_distance", FormatFloatValue(manifest.Streaming.ViewDistance) },
				{ "unload_distance", FormatFloatValue(manifest.Streaming.UnloadDistance) },
				{ "time_budget_ms", FormatFloatValue(manifest.Streaming.TimeBudgetMs) },
				{ "async_io", FormatBoolValue(manifest.Streaming.AsyncIO) },
			};
		}

		std::vector<ManifestKeyValue> ImportsKeyValues(const ProjectManifest& manifest)
		{
			const ModelImportSettings& imports = manifest.ImportDefaults;
			return {
				{ "model.scale", FormatFloatValue(imports.Scale) },
				{ "model.up_axis", imports.UpAxis == 1 ? "\"Z\"" : "\"Y\"" },
				{ "model.export_materials", FormatBoolValue(imports.ExportMaterials) },
				{ "model.export_textures", FormatBoolValue(imports.ExportTextures) },
				{ "model.import_animations", FormatBoolValue(imports.ImportAnimations) },
				{ "model.import_skins", FormatBoolValue(imports.ImportSkins) },
				{ "model.generate_normals", FormatBoolValue(imports.GenerateNormals) },
				{ "model.reuse_materials", FormatBoolValue(imports.ReuseMaterials) },
				{ "model.reuse_textures", FormatBoolValue(imports.ReuseTextures) },
				{ "model.animation_sample_rate", FormatFloatValue(imports.AnimationSampleRate) },
				{ "model.shared_material_folder", "\"" + imports.SharedMaterialFolder + "\"" },
			};
		}

		struct TextEdit
		{
			size_t Start = 0;
			size_t Count = 0;
			std::vector<TextLine> Replacement;
		};

		std::vector<std::string> BlockComments(std::string_view blockKey)
		{
			if (blockKey == "rendering")
				return {
					"Rendering settings: MSAA, shadows, and anisotropy.",
					"Read/written by Project Settings > Project; manual edits also take effect.",
				};
		if (blockKey == "physics")
			return {
					"Physics settings: fixed_step_hz (Hz) and gravity (m/s^2).",
					"multithreaded: true uses the Jolt JobSystem; false runs single-threaded.",
				};
			if (blockKey == "imports")
				return {
					"Import defaults: keys follow model.<field>.",
					"Model import metadata and defaults.",
					"Read/written by Project Settings > Import Defaults.",
				};
			if (blockKey == "streaming")
				return {
					"Level streaming: chunk size, load radius, and async reads.",
					"Main-thread per-frame instantiation time slice (ms) and whether chunks are read asynchronously on background threads.",
					"Default = engine defaults (256/320m, 2ms, async on); read/written by Project Settings > Level Streaming.",
				};
			if (blockKey == "plugins")
				return {
					"Project plugins: enabled, shipped (cook), tolerate_missing.",
					"Controls which plugins load and cook for this project.",
				};
			return {};
		}

		void MergeManifestBlock(std::vector<TextLine>& lines, std::vector<TextEdit>& edits,
			std::vector<TextLine>& appended, std::string_view blockKey,
			const std::vector<ManifestKeyValue>& entries, const std::string& eol)
		{
			const size_t blockStart = FindTopLevelKey(lines, blockKey);
			if (blockStart == kNoLine)
			{
				for (const std::string& comment : BlockComments(blockKey))
					appended.push_back({ "# " + comment, eol });
				appended.push_back({ std::string(blockKey) + ":", eol });
				for (const ManifestKeyValue& entry : entries)
					appended.push_back({ "  " + std::string(entry.Key) + ": " + entry.Value, eol });
				return;
			}

			size_t headerValue = 0;
			size_t headerComment = 0;
			if (MatchKeyLine(lines[blockStart].Text, blockKey, nullptr, &headerValue, &headerComment))
			{
				size_t headerEnd = headerComment;
				while (headerEnd > headerValue &&
					(lines[blockStart].Text[headerEnd - 1] == ' ' || lines[blockStart].Text[headerEnd - 1] == '\t'))
					--headerEnd;
				if (headerEnd > headerValue)
					lines[blockStart].Text = std::string(blockKey) + ":" +
						(headerComment < lines[blockStart].Text.size()
							? " " + lines[blockStart].Text.substr(headerComment)
							: std::string());
			}

			const size_t blockEnd = BlockEnd(lines, blockStart);
			const size_t insertAt = BlockContentEnd(lines, blockStart, blockEnd);
			const std::string indent = BlockIndent(lines, blockStart, blockEnd);
			std::vector<TextLine> missing;
			for (const ManifestKeyValue& entry : entries)
			{
				const size_t index = FindBlockKey(lines, blockStart, blockEnd, entry.Key);
				if (index == kNoLine)
					missing.push_back({ indent + std::string(entry.Key) + ": " + entry.Value, eol });
				else
					lines[index].Text = ReplaceKeyLineValue(lines[index].Text, entry.Key, entry.Value);
			}
			if (!missing.empty())
				edits.push_back({ insertAt, 0, std::move(missing) });
		}

		std::string MergeManifestText(const std::string& original, const ProjectManifest& manifest)
		{
			std::vector<TextLine> lines = SplitLines(original);
			const std::string eol = FileEol(lines);
			std::vector<TextEdit> edits;
			std::vector<TextLine> appended;

			for (const ManifestKeyValue& entry : TopLevelKeyValues(manifest))
			{
				const size_t index = FindTopLevelKey(lines, entry.Key);
				if (index == kNoLine)
					appended.push_back({ std::string(entry.Key) + ": " + entry.Value, eol });
				else
					lines[index].Text = ReplaceKeyLineValue(lines[index].Text, entry.Key, entry.Value);
			}

			MergeManifestBlock(lines, edits, appended, "rendering", RenderingKeyValues(manifest), eol);
			const size_t physicsBlockStart = FindTopLevelKey(lines, "physics");
			const bool multithreadedPresent = physicsBlockStart != kNoLine &&
				FindBlockKey(lines, physicsBlockStart, BlockEnd(lines, physicsBlockStart), "multithreaded") != kNoLine;
			MergeManifestBlock(lines, edits, appended, "physics",
				PhysicsKeyValues(manifest, multithreadedPresent || manifest.Physics.Multithreaded), eol);
			const bool streamingPresent = FindTopLevelKey(lines, "streaming") != kNoLine;
			if (streamingPresent || !manifest.Streaming.IsDefault())
				MergeManifestBlock(lines, edits, appended, "streaming", StreamingKeyValues(manifest), eol);

			const bool importsPresent = FindTopLevelKey(lines, "imports") != kNoLine;
			if (importsPresent || ModelImportSettings::Hash(manifest.ImportDefaults)
				!= ModelImportSettings::Hash(ModelImportSettings::Default()))
				MergeManifestBlock(lines, edits, appended, "imports", ImportsKeyValues(manifest), eol);

			std::vector<TextLine> packages;
			packages.push_back({ "packages:", eol });
			for (const std::string& package : manifest.Packages)
				packages.push_back({ "  - " + package, eol });
			const size_t packagesIndex = FindTopLevelKey(lines, "packages");
			if (packagesIndex == kNoLine)
				appended.insert(appended.end(), packages.begin(), packages.end());
			else
			{
				const size_t contentEnd = BlockContentEnd(lines, packagesIndex, BlockEnd(lines, packagesIndex));
				edits.push_back({ packagesIndex, contentEnd - packagesIndex, std::move(packages) });
			}

			const size_t pluginsIndex = FindTopLevelKey(lines, "plugins");
			if (pluginsIndex != kNoLine || !manifest.Plugins.IsDefault())
			{
				std::vector<TextLine> pluginLines;
				pluginLines.push_back({ "plugins:", eol });
				const auto appendIdList = [&pluginLines, &eol](const char* key,
					const std::vector<std::string>& ids)
				{
					if (ids.empty())
						return;
					pluginLines.push_back({ "  " + std::string(key) + ":", eol });
					for (const std::string& id : ids)
						pluginLines.push_back({ "    - " + id, eol });
				};
				appendIdList("enabled", manifest.Plugins.Enabled);
				appendIdList("shipped", manifest.Plugins.Shipped);
				appendIdList("tolerate_missing", manifest.Plugins.TolerateMissing);

				if (pluginsIndex == kNoLine)
					appended.insert(appended.end(), pluginLines.begin(), pluginLines.end());
				else
				{
					const size_t contentEnd = BlockContentEnd(lines, pluginsIndex, BlockEnd(lines, pluginsIndex));
					edits.push_back({ pluginsIndex, contentEnd - pluginsIndex, std::move(pluginLines) });
				}
			}

			std::sort(edits.begin(), edits.end(), [](const TextEdit& left, const TextEdit& right)
			{
				if (left.Start != right.Start)
					return left.Start > right.Start;
				return left.Count > right.Count;
			});
			for (const TextEdit& edit : edits)
			{
				const auto begin = lines.begin() + static_cast<std::ptrdiff_t>(edit.Start);
				lines.erase(begin, begin + static_cast<std::ptrdiff_t>(edit.Count));
				lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(edit.Start),
					edit.Replacement.begin(), edit.Replacement.end());
			}

			if (!appended.empty())
			{
				if (!lines.empty() && lines.back().Eol.empty())
					lines.back().Eol = eol;
				lines.insert(lines.end(), appended.begin(), appended.end());
			}
			return JoinLines(lines);
		}

		bool ReadTextFile(const std::filesystem::path& path, std::string* out)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
				return false;
			std::ostringstream buffer;
			buffer << stream.rdbuf();
			*out = buffer.str();
			return true;
		}

		bool IsYamlMapText(const std::string& text)
		{
			try
			{
				return YAML::Load(text).IsMap();
			}
			catch (const std::exception&)
			{
				return false;
			}
		}

		bool WriteTextFile(const std::filesystem::path& path, const std::string& text, std::string* error)
		{
			if (!path.parent_path().empty())
			{
				std::error_code ec;
				std::filesystem::create_directories(path.parent_path(), ec);
				if (ec)
				{
					if (error) *error = ec.message();
					return false;
				}
			}
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				if (error) *error = "cannot open manifest for writing: " + path.string();
				return false;
			}
			stream << text;
			return static_cast<bool>(stream);
		}
	}

	bool ProjectManifest::Load(const std::filesystem::path& path, ProjectManifest* out, std::string* error)
	{
		if (!out)
		{
			if (error) *error = "null output manifest";
			return false;
		}
		try
		{
			const YAML::Node root = YAML::LoadFile(path.string());
			if (!root || !root.IsMap())
			{
				if (error) *error = "manifest root must be a map: " + path.string();
				return false;
			}
			ProjectManifest manifest;
			manifest.Id = root["id"] ? root["id"].as<std::string>("") : "";
			manifest.Version = root["version"] ? root["version"].as<std::string>("1.0.0") : "1.0.0";
			manifest.ContentRoot = root["content_root"] ? root["content_root"].as<std::string>("assets") : "assets";
			manifest.StartScene = root["start_scene"] ? root["start_scene"].as<std::string>("") : "";
			manifest.Renderer = root["renderer"] ? root["renderer"].as<std::string>("opengl") : "opengl";
			if (const YAML::Node packages = root["packages"])
			{
				if (packages.IsSequence())
				{
					for (const YAML::Node& item : packages)
						manifest.Packages.push_back(item.as<std::string>(""));
				}
			}
			if (const YAML::Node rendering = root["rendering"])
			{
				if (!rendering.IsMap())
				{
					if (error) *error = "manifest 'rendering' must be a map: " + path.string();
					return false;
				}
				auto readBool = [&rendering](const char* key, bool fallback)
				{
					return rendering[key] ? rendering[key].as<bool>(fallback) : fallback;
				};
				auto readU32 = [&rendering](const char* key, uint32_t fallback)
				{
					return rendering[key] ? rendering[key].as<uint32_t>(fallback) : fallback;
				};
				manifest.Rendering.Culling = readBool("culling", manifest.Rendering.Culling);
				manifest.Rendering.Shadows = readBool("shadows", manifest.Rendering.Shadows);
				manifest.Rendering.ShadowMapSize = readU32("shadow_map_size", manifest.Rendering.ShadowMapSize);
				manifest.Rendering.MaxDirectionalLights =
					readU32("max_directional_lights", manifest.Rendering.MaxDirectionalLights);
				manifest.Rendering.MaxPointLights =
					readU32("max_point_lights", manifest.Rendering.MaxPointLights);
				manifest.Rendering.GpuTiming = readBool("gpu_timing", manifest.Rendering.GpuTiming);
				manifest.Rendering.Vsync = readBool("vsync", manifest.Rendering.Vsync);
				manifest.Rendering.Instancing = readBool("instancing", manifest.Rendering.Instancing);
				manifest.Rendering.Anisotropy = readU32("anisotropy", manifest.Rendering.Anisotropy);
				manifest.Rendering.Msaa = readU32("msaa", manifest.Rendering.Msaa);
				if (rendering["render_scale"])
					manifest.Rendering.RenderScale =
						rendering["render_scale"].as<float>(manifest.Rendering.RenderScale);
			}
			if (const YAML::Node physics = root["physics"])
			{
				if (!physics.IsMap())
				{
					if (error) *error = "manifest 'physics' must be a map: " + path.string();
					return false;
				}
				if (physics["fixed_step_hz"])
					manifest.Physics.FixedStepHz = physics["fixed_step_hz"].as<uint32_t>(manifest.Physics.FixedStepHz);
				if (physics["gravity"])
					manifest.Physics.Gravity = physics["gravity"].as<float>(manifest.Physics.Gravity);
				if (physics["multithreaded"])
					manifest.Physics.Multithreaded = physics["multithreaded"].as<bool>(manifest.Physics.Multithreaded);

				if (const YAML::Node channelsNode = physics["channels"])
				{
					if (channelsNode.IsMap())
					{
						for (auto it = channelsNode.begin(); it != channelsNode.end(); ++it)
						{
							uint32_t idx = it->first.as<uint32_t>();
							if (idx < CollisionChannelConfig::kMaxChannels)
							{
								if (it->second.IsScalar())
								{
									manifest.Physics.Channels.SetChannelName(static_cast<uint8_t>(idx), it->second.as<std::string>());
								}
								else if (it->second.IsMap())
								{
									if (it->second["name"])
										manifest.Physics.Channels.SetChannelName(static_cast<uint8_t>(idx), it->second["name"].as<std::string>());
									if (it->second["type"])
									{
										std::string t = it->second["type"].as<std::string>();
										manifest.Physics.Channels.SetChannelType(static_cast<uint8_t>(idx),
											t == "trace" ? CollisionChannelType::Trace : CollisionChannelType::Object);
									}
								}
							}
						}
					}
				}
				if (const YAML::Node matrixNode = physics["matrix"])
				{
					if (matrixNode.IsMap())
					{
						for (auto it = matrixNode.begin(); it != matrixNode.end(); ++it)
						{
							uint32_t idx = it->first.as<uint32_t>();
							if (idx < CollisionChannelConfig::kMaxChannels)
							{
								if (it->second.IsMap())
								{
									if (it->second["low"])
										manifest.Physics.Channels.Matrix[idx].Low = it->second["low"].as<uint64_t>();
									if (it->second["high"])
										manifest.Physics.Channels.Matrix[idx].High = it->second["high"].as<uint64_t>();
								}
								else if (it->second.IsScalar())
								{
									uint32_t mask32 = it->second.as<uint32_t>();
									for (uint8_t b = 0; b < 32; ++b)
									{
										manifest.Physics.Channels.Matrix[idx].SetResponse(b,
											(mask32 & (1u << b)) ? CollisionResponse::Block : CollisionResponse::Ignore);
									}
								}
							}
						}
					}
				}
			}
			if (const YAML::Node streaming = root["streaming"])
			{
				if (!streaming.IsMap())
				{
					if (error) *error = "manifest 'streaming' must be a map: " + path.string();
					return false;
				}
				if (streaming["cell_size"])
					manifest.Streaming.CellSize = streaming["cell_size"].as<uint32_t>(manifest.Streaming.CellSize);
				if (streaming["plane"])
					manifest.Streaming.Plane = streaming["plane"].as<std::string>(manifest.Streaming.Plane);
				if (streaming["view_distance"])
					manifest.Streaming.ViewDistance = streaming["view_distance"].as<float>(manifest.Streaming.ViewDistance);
				if (streaming["unload_distance"])
					manifest.Streaming.UnloadDistance = streaming["unload_distance"].as<float>(manifest.Streaming.UnloadDistance);
				if (streaming["time_budget_ms"])
					manifest.Streaming.TimeBudgetMs = streaming["time_budget_ms"].as<float>(manifest.Streaming.TimeBudgetMs);
				if (streaming["async_io"])
					manifest.Streaming.AsyncIO = streaming["async_io"].as<bool>(manifest.Streaming.AsyncIO);

				if (manifest.Streaming.ViewDistance <= 0.0f)
				{
					if (error) *error = "manifest 'streaming.view_distance' must be > 0: " + path.string();
					return false;
				}
				if (manifest.Streaming.UnloadDistance <= manifest.Streaming.ViewDistance)
				{
					if (error) *error = "manifest 'streaming.unload_distance' must be greater than "
						"'streaming.view_distance' (the gap is the hysteresis band): " + path.string();
					return false;
				}
				if (manifest.Streaming.TimeBudgetMs <= 0.0f)
				{
					if (error) *error = "manifest 'streaming.time_budget_ms' must be > 0: " + path.string();
					return false;
				}
			}

			if (const YAML::Node imports = root["imports"])
			{
				if (!imports.IsMap())
				{
					if (error) *error = "manifest 'imports' must be a map: " + path.string();
					return false;
				}
				auto readBool = [&imports](const char* key, bool fallback)
				{
					return imports[key] ? imports[key].as<bool>(fallback) : fallback;
				};
				ModelImportSettings& target = manifest.ImportDefaults;
				if (imports["model.scale"])
					target.Scale = imports["model.scale"].as<float>(target.Scale);
				if (imports["model.up_axis"])
				{
					const std::string axis = imports["model.up_axis"].as<std::string>("Y");
					target.UpAxis = (axis == "Z" || axis == "z") ? 1 : 0;
					if (!(axis == "Z" || axis == "z" || axis == "Y" || axis == "y"))
						manifest.ImportDefaults.UpAxis = 2;
				}
				target.ExportMaterials = readBool("model.export_materials", target.ExportMaterials);
				target.ExportTextures = readBool("model.export_textures", target.ExportTextures);
				target.ImportAnimations = readBool("model.import_animations", target.ImportAnimations);
				target.ImportSkins = readBool("model.import_skins", target.ImportSkins);
				target.GenerateNormals = readBool("model.generate_normals", target.GenerateNormals);
				target.ReuseMaterials = readBool("model.reuse_materials", target.ReuseMaterials);
				target.ReuseTextures = readBool("model.reuse_textures", target.ReuseTextures);
				if (imports["model.animation_sample_rate"])
					target.AnimationSampleRate =
						imports["model.animation_sample_rate"].as<float>(target.AnimationSampleRate);
				if (imports["model.shared_material_folder"])
					target.SharedMaterialFolder =
						imports["model.shared_material_folder"].as<std::string>(target.SharedMaterialFolder);
			}
			if (const YAML::Node plugins = root["plugins"])
			{
				if (!plugins.IsMap())
				{
					if (error) *error = "manifest 'plugins' must be a map: " + path.string();
					return false;
				}
				const auto readIdList = [&plugins, &path](const char* key, std::vector<std::string>* out,
					std::string* listError) -> bool
				{
					const YAML::Node list = plugins[key];
					if (!list)
						return true;
					if (!list.IsSequence())
					{
						if (listError) *listError = std::string("manifest 'plugins.") + key
							+ "' must be a list of strings: " + path.string();
						return false;
					}
					for (const YAML::Node& item : list)
					{
						try
						{
							out->push_back(item.as<std::string>(""));
						}
						catch (const std::exception&)
						{
							if (listError) *listError = std::string("manifest 'plugins.") + key
								+ "' must be a list of strings: " + path.string();
							return false;
						}
					}
					return true;
				};
				if (!readIdList("enabled", &manifest.Plugins.Enabled, error)
					|| !readIdList("shipped", &manifest.Plugins.Shipped, error)
					|| !readIdList("tolerate_missing", &manifest.Plugins.TolerateMissing, error))
					return false;
			}
			if (!ValidateManifest(manifest, error))
				return false;
			*out = std::move(manifest);
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}

	bool ProjectManifest::Save(const std::filesystem::path& path, const ProjectManifest& manifest, std::string* error)
	{
		ProjectManifest copy = manifest;
		if (!ValidateManifest(copy, error))
			return false;
		try
		{
			std::string existing;
			if (ReadTextFile(path, &existing) && !existing.empty() && IsYamlMapText(existing))
				return WriteTextFile(path, MergeManifestText(existing, copy), error);

			YAML::Emitter out;
			out << YAML::Comment("WorldEngine project manifest (project.we.yaml).");
			out << YAML::Comment("content_root: <directory>; start_scene: <level>.");
			out << YAML::Comment("renderer: opengl | vulkan.");
			out << YAML::Comment("physics: fixed_step_hz and related settings.");
			out << YAML::BeginMap;
			out << YAML::Key << "id" << YAML::Value << copy.Id;
			out << YAML::Key << "version" << YAML::Value << copy.Version;
			out << YAML::Key << "content_root" << YAML::Value << copy.ContentRoot.generic_string();
			out << YAML::Key << "start_scene" << YAML::Value << copy.StartScene;
			out << YAML::Key << "renderer" << YAML::Value << copy.Renderer;
			out << YAML::Key << "rendering" << YAML::Value << YAML::BeginMap;
			for (const std::string& comment : BlockComments("rendering"))
				out << YAML::Comment(comment);
			out << YAML::Key << "culling" << YAML::Value << copy.Rendering.Culling;
			out << YAML::Key << "shadows" << YAML::Value << copy.Rendering.Shadows;
			out << YAML::Key << "shadow_map_size" << YAML::Value << copy.Rendering.ShadowMapSize;
			out << YAML::Key << "max_directional_lights" << YAML::Value << copy.Rendering.MaxDirectionalLights;
			out << YAML::Key << "max_point_lights" << YAML::Value << copy.Rendering.MaxPointLights;
			out << YAML::Key << "gpu_timing" << YAML::Value << copy.Rendering.GpuTiming;
			out << YAML::Key << "vsync" << YAML::Value << copy.Rendering.Vsync;
			out << YAML::Key << "instancing" << YAML::Value << copy.Rendering.Instancing;
			out << YAML::Key << "anisotropy" << YAML::Value << copy.Rendering.Anisotropy;
			out << YAML::Key << "msaa" << YAML::Value << copy.Rendering.Msaa;
			out << YAML::Key << "render_scale" << YAML::Value << copy.Rendering.RenderScale;
			out << YAML::EndMap;
			out << YAML::Key << "physics" << YAML::Value << YAML::BeginMap;
			for (const std::string& comment : BlockComments("physics"))
				out << YAML::Comment(comment);
			out << YAML::Key << "fixed_step_hz" << YAML::Value << copy.Physics.FixedStepHz;
			out << YAML::Key << "gravity" << YAML::Value << copy.Physics.Gravity;
			out << YAML::Key << "multithreaded" << YAML::Value << copy.Physics.Multithreaded;
			if (!copy.Physics.Channels.IsDefault())
			{
				out << YAML::Key << "channels" << YAML::Value << YAML::BeginMap;
				for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
				{
					if (!copy.Physics.Channels.ChannelNames[i].empty())
					{
						out << YAML::Key << i << YAML::Value << YAML::BeginMap;
						out << YAML::Key << "name" << YAML::Value << copy.Physics.Channels.ChannelNames[i];
						out << YAML::Key << "type" << YAML::Value << (copy.Physics.Channels.ChannelTypes[i] == CollisionChannelType::Trace ? "trace" : "object");
						out << YAML::EndMap;
					}
				}
				out << YAML::EndMap;

				out << YAML::Key << "matrix" << YAML::Value << YAML::BeginMap;
				for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
				{
					if (!copy.Physics.Channels.ChannelNames[i].empty())
					{
						out << YAML::Key << i << YAML::Value << YAML::BeginMap;
						out << YAML::Key << "low" << YAML::Value << copy.Physics.Channels.Matrix[i].Low;
						out << YAML::Key << "high" << YAML::Value << copy.Physics.Channels.Matrix[i].High;
						out << YAML::EndMap;
					}
				}
				out << YAML::EndMap;
			}
			out << YAML::EndMap;
			if (ModelImportSettings::Hash(copy.ImportDefaults)
				!= ModelImportSettings::Hash(ModelImportSettings::Default()))
			{
				out << YAML::Key << "imports" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("imports"))
					out << YAML::Comment(comment);
				const ModelImportSettings& imports = copy.ImportDefaults;
				out << YAML::Key << "model.scale" << YAML::Value << imports.Scale;
				out << YAML::Key << "model.up_axis" << YAML::Value << (imports.UpAxis == 1 ? "Z" : "Y");
				out << YAML::Key << "model.export_materials" << YAML::Value << imports.ExportMaterials;
				out << YAML::Key << "model.export_textures" << YAML::Value << imports.ExportTextures;
				out << YAML::Key << "model.import_animations" << YAML::Value << imports.ImportAnimations;
				out << YAML::Key << "model.import_skins" << YAML::Value << imports.ImportSkins;
				out << YAML::Key << "model.generate_normals" << YAML::Value << imports.GenerateNormals;
				out << YAML::Key << "model.reuse_materials" << YAML::Value << imports.ReuseMaterials;
				out << YAML::Key << "model.reuse_textures" << YAML::Value << imports.ReuseTextures;
				out << YAML::Key << "model.animation_sample_rate" << YAML::Value << imports.AnimationSampleRate;
				out << YAML::Key << "model.shared_material_folder" << YAML::Value << imports.SharedMaterialFolder;
				out << YAML::EndMap;
			}
			if (!copy.Streaming.IsDefault())
			{
				out << YAML::Key << "streaming" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("streaming"))
					out << YAML::Comment(comment);
				out << YAML::Key << "cell_size" << YAML::Value << copy.Streaming.CellSize;
				out << YAML::Key << "plane" << YAML::Value << copy.Streaming.Plane;
				out << YAML::Key << "view_distance" << YAML::Value << copy.Streaming.ViewDistance;
				out << YAML::Key << "unload_distance" << YAML::Value << copy.Streaming.UnloadDistance;
				out << YAML::Key << "time_budget_ms" << YAML::Value << copy.Streaming.TimeBudgetMs;
				out << YAML::Key << "async_io" << YAML::Value << copy.Streaming.AsyncIO;
				out << YAML::EndMap;
			}
			out << YAML::Key << "packages" << YAML::Value;
			if (copy.Packages.empty())
			{
				out << YAML::Flow << YAML::BeginSeq << YAML::EndSeq << YAML::Block;
			}
			else
			{
				out << YAML::BeginSeq;
				for (const std::string& package : copy.Packages)
					out << package;
				out << YAML::EndSeq;
			}
			if (!copy.Plugins.IsDefault())
			{
				out << YAML::Key << "plugins" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("plugins"))
					out << YAML::Comment(comment);
				const auto emitIdList = [&out](const char* key, const std::vector<std::string>& ids)
				{
					if (ids.empty())
						return;
					out << YAML::Key << key << YAML::Value << YAML::BeginSeq;
					for (const std::string& id : ids)
						out << id;
					out << YAML::EndSeq;
				};
				emitIdList("enabled", copy.Plugins.Enabled);
				emitIdList("shipped", copy.Plugins.Shipped);
				emitIdList("tolerate_missing", copy.Plugins.TolerateMissing);
				out << YAML::EndMap;
			}
			out << YAML::EndMap;

			return WriteTextFile(path, std::string(out.c_str()) + '\n', error);
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}

	std::filesystem::path ProjectManifest::ResolveContentRoot(const std::filesystem::path& manifestPath) const
	{
		const std::filesystem::path base = std::filesystem::absolute(manifestPath).parent_path();
		return (base / ContentRoot).lexically_normal();
	}

	bool ProjectManifest::Locate(const std::filesystem::path& workingDirectory, std::filesystem::path* manifestPath)
	{
		std::error_code ec;
		const std::filesystem::path workingManifest = workingDirectory / "project.we.yaml";
		if (std::filesystem::is_regular_file(workingManifest, ec))
		{
			if (manifestPath)
				*manifestPath = workingManifest;
			return true;
		}
		const std::filesystem::path projectManifest = World::Paths::ProjectFile("project.we.yaml");
		if (std::filesystem::is_regular_file(projectManifest, ec))
		{
			if (manifestPath)
				*manifestPath = projectManifest;
			return true;
		}
		return false;
	}
}
