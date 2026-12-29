#include "wldpch.h"
#include "World/Animation/Sequencer.h"

#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/StringPool.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Skinning.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace World
{
	namespace
	{
		entt::entity FindEntityByTag(const entt::registry& registry, const std::string& name)
		{
			if (name.empty()) return entt::null;
			for (const entt::entity e : registry.view<TagComponent>())
			{
				const auto& tag = registry.get<TagComponent>(e);
				if (StringPool::Get().NameOf(tag.Tag) == name)
					return e;
			}
			return entt::null;
		}

		struct EvalCacheEntry
		{
			PathId AssetPathId {};
			float LastEvaluatedTime = -1.0f;
		};

		struct CachedSequenceEntry
		{
			SequenceAssetData Data;
			std::filesystem::path PhysicalPath;
			std::filesystem::file_time_type LastWriteTime {};
			bool HasTimestamp = false;
		};

		std::unordered_map<std::string, CachedSequenceEntry>& SeqCache()
		{
			static std::unordered_map<std::string, CachedSequenceEntry> cache;
			return cache;
		}

		std::unordered_set<const Scene*>& EditorControlledScenes()
		{
			static std::unordered_set<const Scene*> controlled;
			return controlled;
		}

		std::unordered_map<const Scene*, std::unordered_map<uint32_t, EvalCacheEntry>>& LastEvalCache()
		{
			static std::unordered_map<const Scene*, std::unordered_map<uint32_t, EvalCacheEntry>> evalCache;
			return evalCache;
		}

		std::unordered_map<const Scene*, std::unordered_set<entt::entity>>& SequencerBoneOverrideEntities()
		{
			static std::unordered_map<const Scene*, std::unordered_set<entt::entity>> overrides;
			return overrides;
		}

		glm::quat SafeNormalizeQuat(const glm::quat& q)
		{
			const float len = glm::length(q);
			if (!std::isfinite(len) || len <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return q / len;
		}

		int32_t FindNodeByNameCaseAware(const Asset::WModelData& model, const std::string& name)
		{
			if (name.empty())
				return -1;
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				if (model.Nodes[i].Name == name)
					return static_cast<int32_t>(i);
			}
			auto toLower = [](const std::string& s)
			{
				std::string r = s;
				for (char& c : r)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				return r;
			};
			const std::string needle = toLower(name);
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				if (toLower(model.Nodes[i].Name) == needle)
					return static_cast<int32_t>(i);
			}
			return -1;
		}

		bool ParseVec3Csv(const std::string& text, glm::vec3& out)
		{
			const size_t c1 = text.find(',');
			if (c1 == std::string::npos) return false;
			const size_t c2 = text.find(',', c1 + 1);
			if (c2 == std::string::npos) return false;
			try
			{
				const float x = std::stof(text.substr(0, c1));
				const float y = std::stof(text.substr(c1 + 1, c2 - c1 - 1));
				const float z = std::stof(text.substr(c2 + 1));
				if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
					return false;
				out = glm::vec3(x, y, z);
				return true;
			}
			catch (...)
			{
				return false;
			}
		}

		struct ParsedPoseIkPayload
		{
			bool HasAim = false;
			glm::vec3 AimPos { 0.0f };
			bool HasAimWeight = false;
			float AimWeight = 1.0f;

			bool HasFabrik = false;
			glm::vec3 FabrikPos { 0.0f };
			bool HasFabrikWeight = false;
			float FabrikWeight = 1.0f;

			bool HasTwoBone = false;
			glm::vec3 TwoBonePos { 0.0f };
			bool HasTwoBoneWeight = false;
			float TwoBoneWeight = 1.0f;
		};

		void ParsePoseIkPayload(const std::string& payload, ParsedPoseIkPayload& out)
		{
			out = ParsedPoseIkPayload{};
			size_t segStart = 0;
			while (segStart <= payload.size())
			{
				const size_t bar = payload.find('|', segStart);
				const std::string seg = (bar == std::string::npos)
					? payload.substr(segStart)
					: payload.substr(segStart, bar - segStart);

				enum class TargetKind { None, Aim, Fabrik, TwoBone };
				TargetKind lastKind = TargetKind::None;

				size_t tokStart = 0;
				while (tokStart <= seg.size())
				{
					const size_t semi = seg.find(';', tokStart);
					const std::string tok = (semi == std::string::npos)
						? seg.substr(tokStart)
						: seg.substr(tokStart, semi - tokStart);

					const size_t eq = tok.find('=');
					if (eq != std::string::npos)
					{
						std::string key = tok.substr(0, eq);
						for (char& ch : key)
							ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
						const std::string val = tok.substr(eq + 1);
						if (key == "aim")
						{
							glm::vec3 p(0.0f);
							if (ParseVec3Csv(val, p))
							{
								out.HasAim = true;
								out.AimPos = p;
								lastKind = TargetKind::Aim;
							}
						}
						else if (key == "fabrik")
						{
							glm::vec3 p(0.0f);
							if (ParseVec3Csv(val, p))
							{
								out.HasFabrik = true;
								out.FabrikPos = p;
								lastKind = TargetKind::Fabrik;
							}
						}
						else if (key == "twobone" || key == "two_bone" || key == "ik")
						{
							glm::vec3 p(0.0f);
							if (ParseVec3Csv(val, p))
							{
								out.HasTwoBone = true;
								out.TwoBonePos = p;
								lastKind = TargetKind::TwoBone;
							}
						}
						else if (key == "w" || key == "weight")
						{
							try
							{
								const float w = std::clamp(std::stof(val), 0.0f, 1.0f);
								if (std::isfinite(w))
								{
									if (lastKind == TargetKind::Aim)
									{
										out.HasAimWeight = true;
										out.AimWeight = w;
									}
									else if (lastKind == TargetKind::Fabrik)
									{
										out.HasFabrikWeight = true;
										out.FabrikWeight = w;
									}
									else if (lastKind == TargetKind::TwoBone)
									{
										out.HasTwoBoneWeight = true;
										out.TwoBoneWeight = w;
									}
								}
							}
							catch (...)
							{
							}
						}
					}
					if (semi == std::string::npos) break;
					tokStart = semi + 1;
				}

				if (bar == std::string::npos) break;
				segStart = bar + 1;
			}
		}

		std::filesystem::path ResolveSequencePath(const std::string& logicalPath)
		{
			std::string norm = logicalPath;
			std::replace(norm.begin(), norm.end(), '\\', '/');
			std::error_code ec;
			const std::filesystem::path p(norm);
			if (std::filesystem::is_regular_file(p, ec))
				return p;
			if (norm.rfind("engine/content/", 0) == 0 && !Paths::EngineContentRoot().empty())
			{
				const auto eng = Paths::EngineContentRoot() / norm.substr(15);
				if (std::filesystem::is_regular_file(eng, ec))
					return eng;
			}
			if (norm.rfind("engine/", 0) == 0 && !Paths::EngineContentRoot().empty())
			{
				const auto eng = Paths::EngineContentRoot() / norm.substr(7);
				if (std::filesystem::is_regular_file(eng, ec))
					return eng;
			}
			if (!Paths::AssetRoot().empty())
			{
				const auto alt = Paths::AssetRoot() / p;
				if (std::filesystem::is_regular_file(alt, ec))
					return alt;
			}
			if (!Paths::ProjectDir().empty())
			{
				const auto proj = Paths::ProjectDir() / p;
				if (std::filesystem::is_regular_file(proj, ec))
					return proj;
			}
			return p;
		}

		std::unordered_map<std::string, std::chrono::steady_clock::time_point>& SeqStatTimes()
		{
			static std::unordered_map<std::string, std::chrono::steady_clock::time_point> s_Times;
			return s_Times;
		}

		const SequenceAssetData* LoadCachedSequence(const std::string& logicalPath)
		{
			if (logicalPath.empty()) return nullptr;
			auto& cache = SeqCache();
			auto it = cache.find(logicalPath);
			const auto now = std::chrono::steady_clock::now();
			auto& statTimes = SeqStatTimes();
			if (it != cache.end())
			{
				auto tsIt = statTimes.find(logicalPath);
				if (tsIt != statTimes.end() && (now - tsIt->second) < std::chrono::milliseconds(250))
					return &it->second.Data;
			}

			const std::filesystem::path resolved = (it != cache.end() && !it->second.PhysicalPath.empty())
				? it->second.PhysicalPath
				: ResolveSequencePath(logicalPath);
			std::error_code ec;
			const bool exists = std::filesystem::is_regular_file(resolved, ec);
			const std::filesystem::file_time_type diskMtime = exists
				? std::filesystem::last_write_time(resolved, ec)
				: std::filesystem::file_time_type{};
			const bool hasMtime = (exists && !ec);
			statTimes[logicalPath] = now;

			if (it != cache.end())
			{
				if (!hasMtime || (it->second.HasTimestamp && it->second.LastWriteTime == diskMtime))
					return &it->second.Data;
			}

			SequenceAssetData data;
			std::string err;
			if (!SequenceIO::ReadFile(resolved.string(), data, &err))
			{
				if (it != cache.end())
					return &it->second.Data;
				return nullptr;
			}
			CachedSequenceEntry entry;
			entry.Data = std::move(data);
			entry.PhysicalPath = resolved;
			entry.LastWriteTime = diskMtime;
			entry.HasTimestamp = hasMtime;
			if (it != cache.end())
			{
				it->second = std::move(entry);
				return &it->second.Data;
			}
			auto [ins, _] = cache.emplace(logicalPath, std::move(entry));
			return &ins->second.Data;
		}

		void InterpolateBonePoseKey(const SeqBonePoseTrack& track, float t, JointTransform& outJoint)
		{
			const SeqBonePoseKey* k0 = nullptr;
			const SeqBonePoseKey* k1 = nullptr;
			const SeqBonePoseKey* minKey = &track.Keys.front();
			const SeqBonePoseKey* maxKey = &track.Keys.front();
			for (const SeqBonePoseKey& k : track.Keys)
			{
				if (k.Time < minKey->Time) minKey = &k;
				if (k.Time > maxKey->Time) maxKey = &k;
				if (k.Time <= t && (!k0 || k.Time >= k0->Time)) k0 = &k;
				if (k.Time >= t && (!k1 || k.Time <= k1->Time)) k1 = &k;
			}
			if (!k0) k0 = minKey;
			if (!k1) k1 = maxKey;
			float alpha = 0.0f;
			if (k0 != k1 && (k1->Time - k0->Time) > 1e-5f)
				alpha = std::clamp((t - k0->Time) / (k1->Time - k0->Time), 0.0f, 1.0f);

			outJoint.Translation = glm::mix(k0->LocalTranslation, k1->LocalTranslation, alpha);
			const glm::quat q0 = SafeNormalizeQuat(k0->LocalRotation);
			glm::quat q1 = SafeNormalizeQuat(k1->LocalRotation);
			if (glm::dot(q0, q1) < 0.0f)
				q1 = -q1;
			outJoint.Rotation = SafeNormalizeQuat(glm::slerp(q0, q1, alpha));
			outJoint.Scale = glm::mix(k0->LocalScale, k1->LocalScale, alpha);
		}
	}

	namespace SequenceIO
	{
		std::string Serialize(const SequenceAssetData& data)
		{
			YAML::Emitter out;
			out << YAML::BeginMap;
			out << YAML::Key << "FormatVersion" << YAML::Value << 1;
			out << YAML::Key << "AssetId" << YAML::Value << FormatAssetId(data.Identity.IsValid() ? data.Identity : AssetId { 1ull });
			out << YAML::Key << "Name" << YAML::Value << data.Name;
			out << YAML::Key << "Duration" << YAML::Value << data.Duration;
			out << YAML::Key << "FrameRate" << YAML::Value << data.FrameRate;
			out << YAML::Key << "Loop" << YAML::Value << data.Loop;

			if (!data.TransformTracks.empty())
			{
				out << YAML::Key << "TransformTracks" << YAML::Value << YAML::BeginSeq;
				for (const auto& tr : data.TransformTracks)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Target" << YAML::Value << tr.TargetEntityName;
					out << YAML::Key << "Keys" << YAML::Value << YAML::BeginSeq;
					for (const auto& k : tr.Keys)
					{
						out << YAML::BeginMap;
						out << YAML::Key << "Time" << YAML::Value << k.Time;
						out << YAML::Key << "Location" << YAML::Value << YAML::Flow << YAML::BeginSeq << k.Location.x << k.Location.y << k.Location.z << YAML::EndSeq;
						out << YAML::Key << "Rotation" << YAML::Value << YAML::Flow << YAML::BeginSeq << k.RotationEulerDeg.x << k.RotationEulerDeg.y << k.RotationEulerDeg.z << YAML::EndSeq;
						out << YAML::Key << "Scale" << YAML::Value << YAML::Flow << YAML::BeginSeq << k.Scale.x << k.Scale.y << k.Scale.z << YAML::EndSeq;
						out << YAML::EndMap;
					}
					out << YAML::EndSeq << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			if (!data.MorphTracks.empty())
			{
				out << YAML::Key << "MorphTracks" << YAML::Value << YAML::BeginSeq;
				for (const auto& mt : data.MorphTracks)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Target" << YAML::Value << mt.TargetEntityName;
					out << YAML::Key << "Slot" << YAML::Value << mt.ChannelSlot;
					out << YAML::Key << "Keys" << YAML::Value << YAML::BeginSeq;
					for (const auto& k : mt.Keys)
						out << YAML::Flow << YAML::BeginSeq << k.Time << k.Weight << YAML::EndSeq;
					out << YAML::EndSeq << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			if (!data.AnimationSpans.empty())
			{
				out << YAML::Key << "AnimationSpans" << YAML::Value << YAML::BeginSeq;
				for (const auto& sp : data.AnimationSpans)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Target" << YAML::Value << sp.TargetEntityName;
					out << YAML::Key << "Clip" << YAML::Value << sp.ClipPath;
					out << YAML::Key << "StartTime" << YAML::Value << sp.StartTime;
					out << YAML::Key << "EndTime" << YAML::Value << sp.EndTime;
					out << YAML::Key << "Speed" << YAML::Value << sp.PlaybackSpeed;
					out << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			if (!data.CameraTracks.empty())
			{
				out << YAML::Key << "CameraTracks" << YAML::Value << YAML::BeginSeq;
				for (const auto& ct : data.CameraTracks)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Target" << YAML::Value << ct.TargetEntityName;
					out << YAML::Key << "Keys" << YAML::Value << YAML::BeginSeq;
					for (const auto& k : ct.Keys)
						out << YAML::Flow << YAML::BeginSeq << k.Time << k.FovDeg << YAML::EndSeq;
					out << YAML::EndSeq << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			if (!data.LightTracks.empty())
			{
				out << YAML::Key << "LightTracks" << YAML::Value << YAML::BeginSeq;
				for (const auto& lt : data.LightTracks)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Target" << YAML::Value << lt.TargetEntityName;
					out << YAML::Key << "Keys" << YAML::Value << YAML::BeginSeq;
					for (const auto& k : lt.Keys)
						out << YAML::Flow << YAML::BeginSeq << k.Time << k.Intensity << k.Color.r << k.Color.g << k.Color.b << YAML::EndSeq;
					out << YAML::EndSeq << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			if (!data.Events.empty())
			{
				out << YAML::Key << "Events" << YAML::Value << YAML::BeginSeq;
				for (const auto& ev : data.Events)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Time" << YAML::Value << ev.Time;
					out << YAML::Key << "Name" << YAML::Value << ev.EventName;
					out << YAML::Key << "Payload" << YAML::Value << ev.Payload;
					out << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			if (!data.BonePoseTracks.empty())
			{
				out << YAML::Key << "BonePoseTracks" << YAML::Value << YAML::BeginSeq;
				for (const auto& bt : data.BonePoseTracks)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Target" << YAML::Value << bt.TargetEntityName;
					out << YAML::Key << "Bone" << YAML::Value << bt.BoneName;
					out << YAML::Key << "Keys" << YAML::Value << YAML::BeginSeq;
					for (const auto& k : bt.Keys)
					{
						out << YAML::BeginMap;
						out << YAML::Key << "Time" << YAML::Value << k.Time;
						out << YAML::Key << "Translation" << YAML::Value << YAML::Flow << YAML::BeginSeq
							<< k.LocalTranslation.x << k.LocalTranslation.y << k.LocalTranslation.z << YAML::EndSeq;
						out << YAML::Key << "Rotation" << YAML::Value << YAML::Flow << YAML::BeginSeq
							<< k.LocalRotation.w << k.LocalRotation.x << k.LocalRotation.y << k.LocalRotation.z << YAML::EndSeq;
						out << YAML::Key << "Scale" << YAML::Value << YAML::Flow << YAML::BeginSeq
							<< k.LocalScale.x << k.LocalScale.y << k.LocalScale.z << YAML::EndSeq;
						out << YAML::EndMap;
					}
					out << YAML::EndSeq << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			out << YAML::EndMap;
			return std::string(out.c_str()) + "\n";
		}

		static bool ParseDocument(const std::string& yamlText, SequenceAssetData& out, std::string* error)
		{
			const auto documents = YAML::LoadAll(yamlText);
			if (documents.size() != 1 || !documents.front().IsMap())
			{
				if (error) *error = "expected one .wseq YAML map";
				return false;
			}
			const auto& root = documents.front();

			const auto number = [](const YAML::Node& node) {
				const float value = node.as<float>();
				if (!std::isfinite(value)) throw YAML::BadConversion(node.Mark());
				return value;
			};
			bool recognized = root["Name"] || root["Duration"] || root["FrameRate"];
			for (const std::string key : { "TransformTracks", "MorphTracks", "AnimationSpans", "CameraTracks",
				"LightTracks", "Events", "BonePoseTracks" })
			{
				const auto tracks = root[key];
				if (!tracks) continue;
				recognized = true;
				if (!tracks.IsSequence()) { if (error) *error = std::string("invalid sequence array: ") + key; return false; }
				for (const auto& track : tracks)
				{
					if (!track.IsMap() || (track["Keys"] && !track["Keys"].IsSequence()))
					{
						if (error) *error = "invalid sequence track: " + key;
						return false;
					}
					if (!track["Keys"]) continue;
					for (const auto& frame : track["Keys"])
					{
						const bool bone = key == "BonePoseTracks";
						bool valid = false;
						if (bone || key == "TransformTracks")
						{
							const auto vector = [&](const char* field, size_t size) {
								const auto value = frame[field];
								return !value || (value.IsSequence() && value.size() == size);
							};
							valid = frame.IsMap() && frame["Time"] && vector(bone ? "Translation" : "Location", 3)
								&& vector("Rotation", bone ? 4 : 3) && vector("Scale", 3);
						}
						else if (key == "CameraTracks" || key == "MorphTracks" || key == "LightTracks")
							valid = frame.IsSequence() && frame.size() == (key == "LightTracks" ? 5 : 2);
						if (!valid)
						{
							if (error) *error = "invalid or incomplete keyframe in " + key;
							return false;
						}
					}
				}
			}
			if (!recognized) { if (error) *error = "missing sequence data"; return false; }
			if (root["AssetId"])
				ParseAssetId(root["AssetId"].as<std::string>(), &out.Identity);
			if (root["Name"]) out.Name = root["Name"].as<std::string>();
			if (root["Duration"]) out.Duration = std::max(0.0f, number(root["Duration"]));
			if (root["FrameRate"]) out.FrameRate = std::clamp(number(root["FrameRate"]), 1.0f, 240.0f);
			if (root["Loop"]) out.Loop = root["Loop"].as<bool>();

			if (root["TransformTracks"] && root["TransformTracks"].IsSequence())
			{
				for (const auto& tn : root["TransformTracks"])
				{
					SeqTransformTrack tr;
					if (tn["Target"]) tr.TargetEntityName = tn["Target"].as<std::string>();
					if (tn["Keys"] && tn["Keys"].IsSequence())
					{
						for (const auto& kn : tn["Keys"])
						{
							SeqTransformKey k;
							if (kn["Time"]) k.Time = number(kn["Time"]);
							if (kn["Location"] && kn["Location"].size() == 3)
								k.Location = { number(kn["Location"][0]), number(kn["Location"][1]), number(kn["Location"][2]) };
							if (kn["Rotation"] && kn["Rotation"].size() == 3)
								k.RotationEulerDeg = { number(kn["Rotation"][0]), number(kn["Rotation"][1]), number(kn["Rotation"][2]) };
							if (kn["Scale"] && kn["Scale"].size() == 3)
								k.Scale = { number(kn["Scale"][0]), number(kn["Scale"][1]), number(kn["Scale"][2]) };
							tr.Keys.push_back(k);
						}
					}
					out.TransformTracks.push_back(std::move(tr));
				}
			}

			if (root["MorphTracks"] && root["MorphTracks"].IsSequence())
			{
				for (const auto& mn : root["MorphTracks"])
				{
					SeqMorphTrack mt;
					if (mn["Target"]) mt.TargetEntityName = mn["Target"].as<std::string>();
					if (mn["Slot"]) mt.ChannelSlot = mn["Slot"].as<uint32_t>();
					if (mn["Keys"] && mn["Keys"].IsSequence())
						for (const auto& kn : mn["Keys"])
							if (kn.size() >= 2) mt.Keys.push_back({ number(kn[0]), number(kn[1]) });
					out.MorphTracks.push_back(std::move(mt));
				}
			}

			if (root["AnimationSpans"] && root["AnimationSpans"].IsSequence())
			{
				for (const auto& sn : root["AnimationSpans"])
				{
					SeqAnimClipSpan sp;
					if (sn["Target"]) sp.TargetEntityName = sn["Target"].as<std::string>();
					if (sn["Clip"]) sp.ClipPath = sn["Clip"].as<std::string>();
					if (sn["StartTime"]) sp.StartTime = number(sn["StartTime"]);
					if (sn["EndTime"]) sp.EndTime = number(sn["EndTime"]);
					if (sn["Speed"]) sp.PlaybackSpeed = number(sn["Speed"]);
					out.AnimationSpans.push_back(std::move(sp));
				}
			}

			if (root["CameraTracks"] && root["CameraTracks"].IsSequence())
			{
				for (const auto& cn : root["CameraTracks"])
				{
					SeqCameraTrack ct;
					if (cn["Target"]) ct.TargetEntityName = cn["Target"].as<std::string>();
					if (cn["Keys"] && cn["Keys"].IsSequence())
						for (const auto& kn : cn["Keys"])
							if (kn.size() >= 2) ct.Keys.push_back({ number(kn[0]), number(kn[1]) });
					out.CameraTracks.push_back(std::move(ct));
				}
			}

			if (root["LightTracks"] && root["LightTracks"].IsSequence())
			{
				for (const auto& ln : root["LightTracks"])
				{
					SeqLightTrack lt;
					if (ln["Target"]) lt.TargetEntityName = ln["Target"].as<std::string>();
					if (ln["Keys"] && ln["Keys"].IsSequence())
						for (const auto& kn : ln["Keys"])
							if (kn.size() >= 5)
								lt.Keys.push_back({ number(kn[0]), number(kn[1]),
									{ number(kn[2]), number(kn[3]), number(kn[4]) } });
					out.LightTracks.push_back(std::move(lt));
				}
			}

			if (root["Events"] && root["Events"].IsSequence())
			{
				for (const auto& en : root["Events"])
				{
					SeqEventKey ev;
					if (en["Time"]) ev.Time = number(en["Time"]);
					if (en["Name"]) ev.EventName = en["Name"].as<std::string>();
					if (en["Payload"]) ev.Payload = en["Payload"].as<std::string>();
					out.Events.push_back(std::move(ev));
				}
			}

			if (root["BonePoseTracks"] && root["BonePoseTracks"].IsSequence())
			{
				for (const auto& bn : root["BonePoseTracks"])
				{
					SeqBonePoseTrack bt;
					if (bn["Target"]) bt.TargetEntityName = bn["Target"].as<std::string>();
					if (bn["Bone"]) bt.BoneName = bn["Bone"].as<std::string>();
					if (bn["Keys"] && bn["Keys"].IsSequence())
					{
						for (const auto& kn : bn["Keys"])
						{
							SeqBonePoseKey k;
							if (kn["Time"]) k.Time = number(kn["Time"]);
							if (kn["Translation"] && kn["Translation"].size() == 3)
								k.LocalTranslation = { number(kn["Translation"][0]), number(kn["Translation"][1]), number(kn["Translation"][2]) };
							if (kn["Rotation"] && kn["Rotation"].size() == 4)
								k.LocalRotation = SafeNormalizeQuat(glm::quat(
									number(kn["Rotation"][0]), number(kn["Rotation"][1]),
									number(kn["Rotation"][2]), number(kn["Rotation"][3])));
							if (kn["Scale"] && kn["Scale"].size() == 3)
								k.LocalScale = { number(kn["Scale"][0]), number(kn["Scale"][1]), number(kn["Scale"][2]) };
							bt.Keys.push_back(k);
						}
					}
					out.BonePoseTracks.push_back(std::move(bt));
				}
			}

			if (error) error->clear();
			return true;
		}

		bool Parse(const std::string& yamlText, SequenceAssetData& out, std::string* error)
		{
			try
			{
				SequenceAssetData next;
				if (!ParseDocument(yamlText, next, error)) return false;
				out = std::move(next);
				return true;
			}
			catch (const YAML::Exception& ex)
			{
				if (error) *error = ex.what();
				return false;
			}
		}

		bool WriteFile(const std::string& path, const SequenceAssetData& data, std::string* error)
		{
			std::error_code ec;
			const std::filesystem::path target(path);
			if (!target.parent_path().empty())
				std::filesystem::create_directories(target.parent_path(), ec);
			std::ofstream f(target, std::ios::binary | std::ios::trunc);
			if (!f.is_open()) { if (error) *error = "cannot write '" + path + "'"; return false; }
			const std::string text = Serialize(data);
			f.write(text.data(), static_cast<std::streamsize>(text.size()));
			f.close();
			return f.good();
		}

		bool ReadFile(const std::string& path, SequenceAssetData& out, std::string* error)
		{
			std::ifstream f(path, std::ios::binary);
			if (!f.is_open()) { if (error) *error = "cannot open '" + path + "'"; return false; }
			std::ostringstream ss;
			ss << f.rdbuf();
			return Parse(ss.str(), out, error);
		}
	}

	void SequencerSystem::EvaluateAtTime(Scene& scene, const SequenceAssetData& seq, float prevTime, float currTime, bool fireEvents)
	{
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const float t = std::clamp(currTime, 0.0f, std::max(seq.Duration, 0.0f));

		for (const auto& track : seq.TransformTracks)
		{
			if (track.Keys.empty()) continue;
			const entt::entity e = FindEntityByTag(registry, track.TargetEntityName);
			if (e == entt::null || !registry.all_of<TransformComponent>(e)) continue;

			const SeqTransformKey* k0 = &track.Keys.front();
			const SeqTransformKey* k1 = &track.Keys.back();
			float alpha = 0.0f;
			if (t <= track.Keys.front().Time) { k0 = k1 = &track.Keys.front(); }
			else if (t >= track.Keys.back().Time) { k0 = k1 = &track.Keys.back(); }
			else
			{
				for (size_t i = 1; i < track.Keys.size(); ++i)
				{
					if (t <= track.Keys[i].Time)
					{
						k0 = &track.Keys[i - 1];
						k1 = &track.Keys[i];
						const float span = std::max(k1->Time - k0->Time, 1e-5f);
						alpha = std::clamp((t - k0->Time) / span, 0.0f, 1.0f);
						break;
					}
				}
			}
			auto& xf = const_cast<TransformComponent&>(registry.get<TransformComponent>(e));
			xf.Location = glm::mix(k0->Location, k1->Location, alpha);
			const glm::quat q0 = glm::normalize(glm::quat(glm::radians(k0->RotationEulerDeg)));
			const glm::quat q1 = glm::normalize(glm::quat(glm::radians(k1->RotationEulerDeg)));
			xf.Rotation = glm::normalize(glm::slerp(q0, q1, alpha));
			xf.Scale = glm::mix(k0->Scale, k1->Scale, alpha);
		}

		for (const auto& track : seq.MorphTracks)
		{
			if (track.Keys.empty()) continue;
			const entt::entity e = FindEntityByTag(registry, track.TargetEntityName);
			if (e == entt::null || !registry.all_of<MorphTargetComponent>(e)) continue;
			float val = track.Keys.front().Weight;
			if (t >= track.Keys.back().Time) val = track.Keys.back().Weight;
			else if (t > track.Keys.front().Time)
			{
				for (size_t i = 1; i < track.Keys.size(); ++i)
				{
					if (t <= track.Keys[i].Time)
					{
						const float span = std::max(track.Keys[i].Time - track.Keys[i - 1].Time, 1e-5f);
						const float a = std::clamp((t - track.Keys[i - 1].Time) / span, 0.0f, 1.0f);
						val = glm::mix(track.Keys[i - 1].Weight, track.Keys[i].Weight, a);
						break;
					}
				}
			}
			auto& mc = const_cast<MorphTargetComponent&>(registry.get<MorphTargetComponent>(e));
			mc.SetChannelWeight(track.ChannelSlot, val);
		}

		for (const auto& span : seq.AnimationSpans)
		{
			if (t < span.StartTime || t > span.EndTime) continue;
			const entt::entity e = FindEntityByTag(registry, span.TargetEntityName);
			if (e == entt::null || !registry.all_of<AnimationPlayerComponent>(e)) continue;
			auto& player = const_cast<AnimationPlayerComponent&>(registry.get<AnimationPlayerComponent>(e));
			if (!span.ClipPath.empty())
				player.Clip = AssetRef::FromPath(span.ClipPath);
			player.CurrentTime = std::max(0.0f, (t - span.StartTime) * span.PlaybackSpeed);
			player.Playing = 0; // Sequencer drives exact scrubbed timeline time
		}

		for (const auto& track : seq.CameraTracks)
		{
			if (track.Keys.empty()) continue;
			const entt::entity e = FindEntityByTag(registry, track.TargetEntityName);
			if (e == entt::null || !registry.all_of<CameraComponent>(e)) continue;
			float fov = track.Keys.front().FovDeg;
			if (t >= track.Keys.back().Time) fov = track.Keys.back().FovDeg;
			else if (t > track.Keys.front().Time)
			{
				for (size_t i = 1; i < track.Keys.size(); ++i)
				{
					if (t <= track.Keys[i].Time)
					{
						const float span = std::max(track.Keys[i].Time - track.Keys[i - 1].Time, 1e-5f);
						const float a = std::clamp((t - track.Keys[i - 1].Time) / span, 0.0f, 1.0f);
						fov = glm::mix(track.Keys[i - 1].FovDeg, track.Keys[i].FovDeg, a);
						break;
					}
				}
			}
			auto& cam = const_cast<CameraComponent&>(registry.get<CameraComponent>(e));
			cam.Camera.m_PerspectiveFOV = std::clamp(fov, 10.0f, 140.0f);
		}

		for (const auto& track : seq.LightTracks)
		{
			if (track.Keys.empty()) continue;
			const entt::entity e = FindEntityByTag(registry, track.TargetEntityName);
			if (e == entt::null) continue;
			float intensity = track.Keys.front().Intensity;
			glm::vec3 color = track.Keys.front().Color;
			if (t >= track.Keys.back().Time) { intensity = track.Keys.back().Intensity; color = track.Keys.back().Color; }
			else if (t > track.Keys.front().Time)
			{
				for (size_t i = 1; i < track.Keys.size(); ++i)
				{
					if (t <= track.Keys[i].Time)
					{
						const float span = std::max(track.Keys[i].Time - track.Keys[i - 1].Time, 1e-5f);
						const float a = std::clamp((t - track.Keys[i - 1].Time) / span, 0.0f, 1.0f);
						intensity = glm::mix(track.Keys[i - 1].Intensity, track.Keys[i].Intensity, a);
						color = glm::mix(track.Keys[i - 1].Color, track.Keys[i].Color, a);
						break;
					}
				}
			}
			if (const auto* pl = registry.try_get<PointLightComponent>(e))
			{
				auto& m = const_cast<PointLightComponent&>(*pl);
				m.Intensity = intensity;
				m.Color = color;
			}
			else if (const auto* dl = registry.try_get<DirectionalLightComponent>(e))
			{
				auto& m = const_cast<DirectionalLightComponent&>(*dl);
				m.Intensity = intensity;
				m.Color = color;
			}
			else if (const auto* sl = registry.try_get<SpotLight3DComponent>(e))
			{
				auto& m = const_cast<SpotLight3DComponent&>(*sl);
				m.Intensity = intensity;
				m.Color = color;
			}
		}

		// Evaluate PoseIK:<EntityName> events with interpolation across keyframes (works during playback and scrub)
		if (!seq.Events.empty())
		{
			std::unordered_map<std::string, std::vector<const SeqEventKey*>> poseIkGroups;
			for (const auto& ev : seq.Events)
			{
				if (ev.EventName.rfind("PoseIK:", 0) == 0 && ev.EventName.size() > 7u)
					poseIkGroups[ev.EventName.substr(7)].push_back(&ev);
			}
			for (auto& [targetName, evList] : poseIkGroups)
			{
				const entt::entity e = FindEntityByTag(registry, targetName);
				if (e == entt::null)
					continue;
				std::sort(evList.begin(), evList.end(),
					[](const SeqEventKey* a, const SeqEventKey* b) { return a->Time < b->Time; });
				const SeqEventKey* ev0 = nullptr;
				const SeqEventKey* ev1 = nullptr;
				for (const SeqEventKey* evPtr : evList)
				{
					if (evPtr->Time <= t)
						ev0 = evPtr;
					else if (!ev1)
						ev1 = evPtr;
				}
				if (!ev0)
					continue;
				ParsedPoseIkPayload p0;
				ParsePoseIkPayload(ev0->Payload, p0);
				if (ev1 && (ev1->Time - ev0->Time) > 1e-5f)
				{
					ParsedPoseIkPayload p1;
					ParsePoseIkPayload(ev1->Payload, p1);
					const float a = std::clamp((t - ev0->Time) / (ev1->Time - ev0->Time), 0.0f, 1.0f);
					if (p0.HasAim && p1.HasAim)
					{
						p0.AimPos = glm::mix(p0.AimPos, p1.AimPos, a);
						if (p0.HasAimWeight && p1.HasAimWeight)
							p0.AimWeight = glm::mix(p0.AimWeight, p1.AimWeight, a);
					}
					if (p0.HasFabrik && p1.HasFabrik)
					{
						p0.FabrikPos = glm::mix(p0.FabrikPos, p1.FabrikPos, a);
						if (p0.HasFabrikWeight && p1.HasFabrikWeight)
							p0.FabrikWeight = glm::mix(p0.FabrikWeight, p1.FabrikWeight, a);
					}
					if (p0.HasTwoBone && p1.HasTwoBone)
					{
						p0.TwoBonePos = glm::mix(p0.TwoBonePos, p1.TwoBonePos, a);
						if (p0.HasTwoBoneWeight && p1.HasTwoBoneWeight)
							p0.TwoBoneWeight = glm::mix(p0.TwoBoneWeight, p1.TwoBoneWeight, a);
					}
				}
				if (p0.HasAim)
				{
					if (const auto* aim = registry.try_get<AimIkComponent>(e))
					{
						auto& m = const_cast<AimIkComponent&>(*aim);
						m.TargetWorldPos = p0.AimPos;
						if (p0.HasAimWeight) m.Weight = p0.AimWeight;
					}
				}
				if (p0.HasFabrik)
				{
					if (const auto* fab = registry.try_get<FabrikIkComponent>(e))
					{
						auto& m = const_cast<FabrikIkComponent&>(*fab);
						m.TargetWorldPos = p0.FabrikPos;
						if (p0.HasFabrikWeight) m.Weight = p0.FabrikWeight;
					}
				}
				if (p0.HasTwoBone)
				{
					if (const auto* tb = registry.try_get<TwoBoneIkComponent>(e))
					{
						auto& m = const_cast<TwoBoneIkComponent&>(*tb);
						m.TargetPosition = p0.TwoBonePos;
						if (p0.HasTwoBoneWeight) m.Weight = p0.TwoBoneWeight;
					}
					if (const auto* uuidComp = registry.try_get<UUIDComponent>(e);
						uuidComp && static_cast<uint64_t>(uuidComp->ID) != 0)
					{
						const uint64_t targetOwnerUuid = static_cast<uint64_t>(uuidComp->ID);
						for (const entt::entity tbEnt : registry.view<TwoBoneIkComponent>())
						{
							if (tbEnt == e) continue;
							auto& m = const_cast<TwoBoneIkComponent&>(registry.get<TwoBoneIkComponent>(tbEnt));
							if (m.OwnerUuid == targetOwnerUuid)
							{
								m.TargetPosition = p0.TwoBonePos;
								if (p0.HasTwoBoneWeight) m.Weight = p0.TwoBoneWeight;
							}
						}
					}
				}
			}
		}

		// Evaluate BonePoseTracks grouped by target entity
		if (!seq.BonePoseTracks.empty())
		{
			std::unordered_map<std::string, std::vector<const SeqBonePoseTrack*>> boneGroups;
			for (const auto& bt : seq.BonePoseTracks)
			{
				if (!bt.TargetEntityName.empty() && !bt.BoneName.empty() && !bt.Keys.empty())
					boneGroups[bt.TargetEntityName].push_back(&bt);
			}
			for (const auto& [targetName, tracks] : boneGroups)
			{
				const entt::entity e = FindEntityByTag(registry, targetName);
				if (e == entt::null || !registry.all_of<SkinnedMeshRendererComponent>(e))
					continue;
				const auto& smr = registry.get<SkinnedMeshRendererComponent>(e);
				if (!smr.Mesh.HasPath())
					continue;
				Ref<Mesh> mesh = Mesh::LoadWModel(smr.Mesh.Path);
				const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
				if (!modelPtr || modelPtr->Nodes.empty() || modelPtr->Skins.empty())
					continue;
				const Asset::WModelData& model = *modelPtr;
				const uint32_t meshIdx = (smr.MeshIndex > 0 && static_cast<size_t>(smr.MeshIndex) < model.Meshes.size())
					? static_cast<uint32_t>(smr.MeshIndex) : 0u;
				const int32_t skinIdx = (meshIdx < model.Meshes.size()) ? model.Meshes[meshIdx].SkinIndex : -1;
				if (skinIdx < 0 || static_cast<size_t>(skinIdx) >= model.Skins.size())
					continue;
				const Asset::WModelSkin& skin = model.Skins[static_cast<size_t>(skinIdx)];

				const size_t nodeCount = model.Nodes.size();
				std::vector<JointTransform> poseJoints(nodeCount);
				for (size_t n = 0; n < nodeCount; ++n)
				{
					poseJoints[n].Translation = model.Nodes[n].Translation;
					poseJoints[n].Rotation = SafeNormalizeQuat(model.Nodes[n].Rotation);
					poseJoints[n].Scale = model.Nodes[n].Scale;
				}

				// If an AnimationPlayerComponent has an active clip (e.g. from AnimationSpans), sample it as base pose
				if (const auto* player = registry.try_get<AnimationPlayerComponent>(e); player && player->Clip.HasPath())
				{
					const std::string clipPath = StringPool::Get().PathOf(player->Clip.Path);
					Asset::WAnimationClipData clipData;
					if (Asset::WAnimationClipIO::ReadFile(clipPath, clipData))
					{
						Asset::WSkeletonData skeleton;
						if (!clipData.SkeletonPath.empty())
							Asset::WSkeletonIO::ReadFile(clipData.SkeletonPath, skeleton);
						if (skeleton.Bones.empty())
						{
							std::vector<Asset::WAnimationClipData> dummy;
							Asset::WSkeletonIO::ExtractSkeletonAndClips(model, skeleton, dummy);
						}
						std::vector<JointTransform> localPose;
						if (Asset::WAnimationClipIO::SampleAnimationClip(
								clipData, player->CurrentTime, player->Loop != 0, skeleton, localPose))
						{
							for (size_t j = 0; j < skeleton.Bones.size() && j < localPose.size(); ++j)
							{
								uint32_t jNode = UINT32_MAX;
								if (j < skin.JointNodes.size())
									jNode = skin.JointNodes[j];
								else
								{
									const int32_t found = FindNodeByNameCaseAware(model, skeleton.Bones[j].NameStr);
									if (found >= 0) jNode = static_cast<uint32_t>(found);
								}
								if (jNode < nodeCount)
									poseJoints[jNode] = localPose[j];
							}
						}
					}
					else if (!model.Animations.empty())
					{
						const Asset::WModelAnimation* matchedAnim = nullptr;
						for (const auto& anim : model.Animations)
						{
							if (anim.Name == clipPath) { matchedAnim = &anim; break; }
						}
						if (matchedAnim)
						{
							for (const AnimationSample& sample : SampleAnimation(*matchedAnim, player->CurrentTime))
							{
								if (static_cast<size_t>(sample.Node) >= nodeCount)
									continue;
								switch (sample.Path)
								{
								case Asset::WModelIO::WModelAnimationPath::Translation:
									poseJoints[sample.Node].Translation = glm::vec3(sample.Value);
									break;
								case Asset::WModelIO::WModelAnimationPath::Rotation:
									poseJoints[sample.Node].Rotation = SafeNormalizeQuat(
										glm::quat(sample.Value.w, sample.Value.x, sample.Value.y, sample.Value.z));
									break;
								case Asset::WModelIO::WModelAnimationPath::Scale:
									poseJoints[sample.Node].Scale = glm::vec3(sample.Value);
									break;
								default:
									break;
								}
							}
						}
					}
				}

				bool appliedAnyBone = false;
				for (const SeqBonePoseTrack* track : tracks)
				{
					const int32_t nodeIdx = FindNodeByNameCaseAware(model, track->BoneName);
					if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= nodeCount)
						continue;
					InterpolateBonePoseKey(*track, t, poseJoints[static_cast<size_t>(nodeIdx)]);
					appliedAnyBone = true;
				}
				if (!appliedAnyBone)
					continue;

				std::vector<glm::mat4> nodeWorld(nodeCount, glm::mat4(1.0f));
				std::vector<uint8_t> state(nodeCount, 0u);
				std::function<glm::mat4(size_t)> resolve = [&](size_t idx) -> glm::mat4
				{
					if (state[idx] == 2u) return nodeWorld[idx];
					if (state[idx] == 1u) return glm::mat4(1.0f);
					state[idx] = 1u;
					glm::mat4 parentWorld(1.0f);
					const int32_t parent = model.Nodes[idx].Parent;
					if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != idx)
						parentWorld = resolve(static_cast<size_t>(parent));
					const JointTransform& jt = poseJoints[idx];
					const glm::mat4 localMat = glm::translate(glm::mat4(1.0f), jt.Translation)
						* glm::mat4_cast(SafeNormalizeQuat(jt.Rotation))
						* glm::scale(glm::mat4(1.0f), jt.Scale);
					nodeWorld[idx] = parentWorld * localMat;
					state[idx] = 2u;
					return nodeWorld[idx];
				};
				for (size_t i = 0; i < nodeCount; ++i)
					resolve(i);

				glm::mat4 meshWorld(1.0f);
				for (size_t i = 0; i < nodeCount; ++i)
				{
					const int32_t mIdx = model.Nodes[i].MeshIndex;
					if (mIdx >= 0 && static_cast<size_t>(mIdx) < model.Meshes.size()
						&& model.Meshes[static_cast<size_t>(mIdx)].SkinIndex == skinIdx)
					{
						meshWorld = nodeWorld[i];
						break;
					}
				}

				std::vector<glm::mat4> palette = BuildJointMatrices(skin, nodeWorld, meshWorld);
				AnimationSystem::SetBoneModelMatrices(e, std::move(nodeWorld));
				AnimationSystem::SetPalette(e, std::move(palette));
				AnimationSystem::SetEditorPoseOverride(e, true);
				SequencerBoneOverrideEntities()[&scene].insert(e);
			}
		}

		if (fireEvents && !seq.Events.empty())
		{
			const uint32_t frameIdx = static_cast<uint32_t>(std::max(0.0f, t * std::max(1.0f, seq.FrameRate)));
			for (const auto& ev : seq.Events)
			{
				const bool crossed = (ev.Time > prevTime && ev.Time <= t) || (prevTime == 0.0f && ev.Time == 0.0f && t > 0.0f);
				if (crossed && !ev.EventName.empty())
					scene.PostAnimationEvent(entt::null, "seq:" + ev.EventName, frameIdx);
			}
		}
	}

	void SequencerSystem::SetEditorControlScene(const Scene* scene, bool active)
	{
		if (!scene)
			return;
		if (active)
			EditorControlledScenes().insert(scene);
		else
		{
			EditorControlledScenes().erase(scene);
			LastEvalCache().erase(scene);
		}
	}

	bool SequencerSystem::IsEditorControlActive(const Scene* scene)
	{
		if (!scene)
			return false;
		return EditorControlledScenes().count(scene) > 0;
	}

	void SequencerSystem::Update(Scene& scene, float deltaSeconds)
	{
		if (!scene.IsActive() && IsEditorControlActive(&scene))
			return;

		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
			deltaSeconds = 0.0f;
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		auto& sceneEvalCache = LastEvalCache()[&scene];
		std::unordered_set<entt::entity> activeBoneTrackEntities;
		for (const entt::entity entityHandle : registry.view<SequencerComponent>())
		{
			const uint32_t entityKey = static_cast<uint32_t>(entityHandle);
			auto& seqComp = const_cast<SequencerComponent&>(registry.get<SequencerComponent>(entityHandle));
			if (!seqComp.SequenceAsset.HasPath())
			{
				seqComp.Loaded = 0;
				sceneEvalCache.erase(entityKey);
				continue;
			}
			const std::string path = StringPool::Get().PathOf(seqComp.SequenceAsset.Path);
			const SequenceAssetData* seq = LoadCachedSequence(path);
			if (!seq)
			{
				seqComp.Loaded = 0;
				sceneEvalCache.erase(entityKey);
				continue;
			}
			seqComp.Loaded = 1;
			seqComp.Duration = seq->Duration;
			seqComp.ActiveTrackCount = seq->TotalTrackCount();

			for (const auto& bt : seq->BonePoseTracks)
			{
				if (bt.Keys.empty() || bt.TargetEntityName.empty())
					continue;
				const entt::entity target = FindEntityByTag(registry, bt.TargetEntityName);
				if (target != entt::null)
					activeBoneTrackEntities.insert(target);
			}

			const float prevTime = seqComp.CurrentTime;
			const bool isPlaying = (seqComp.Playing != 0);
			if (isPlaying && deltaSeconds > 0.0f)
			{
				float next = seqComp.CurrentTime + deltaSeconds * std::max(0.0f, seqComp.PlaybackSpeed);
				if (seq->Duration > 1e-4f && next >= seq->Duration)
				{
					if (seqComp.Loop != 0 || seq->Loop)
						next = std::fmod(next, seq->Duration);
					else
					{
						next = seq->Duration;
						seqComp.Playing = 0;
					}
				}
				seqComp.CurrentTime = next;
			}

			const auto prevIt = sceneEvalCache.find(entityKey);
			const bool stateChanged = (prevIt == sceneEvalCache.end())
				|| (prevIt->second.AssetPathId != seqComp.SequenceAsset.Path)
				|| (std::fabs(prevIt->second.LastEvaluatedTime - seqComp.CurrentTime) > 1e-5f);
			if (!isPlaying && !stateChanged)
				continue;

			EvaluateAtTime(scene, *seq, prevTime, seqComp.CurrentTime, isPlaying);
			sceneEvalCache[entityKey] = { seqComp.SequenceAsset.Path, seqComp.CurrentTime };
		}

		if (auto ovIt = SequencerBoneOverrideEntities().find(&scene); ovIt != SequencerBoneOverrideEntities().end())
		{
			for (auto eIt = ovIt->second.begin(); eIt != ovIt->second.end();)
			{
				if (activeBoneTrackEntities.count(*eIt) == 0u)
				{
					AnimationSystem::SetEditorPoseOverride(*eIt, false);
					eIt = ovIt->second.erase(eIt);
				}
				else
				{
					++eIt;
				}
			}
			if (ovIt->second.empty())
				SequencerBoneOverrideEntities().erase(ovIt);
		}
	}

	void SequencerSystem::ClearCache()
	{
		for (const auto& [sc, ents] : SequencerBoneOverrideEntities())
		{
			(void)sc;
			for (const entt::entity e : ents)
				AnimationSystem::SetEditorPoseOverride(e, false);
		}
		SequencerBoneOverrideEntities().clear();
		SeqCache().clear();
		SeqStatTimes().clear();
		LastEvalCache().clear();
	}
}
