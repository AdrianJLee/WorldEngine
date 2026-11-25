#include "wldpch.h"
#include "World/Animation/Sequencer.h"

#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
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

		std::unordered_map<std::string, SequenceAssetData>& SeqCache()
		{
			static std::unordered_map<std::string, SequenceAssetData> cache;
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

		const SequenceAssetData* LoadCachedSequence(const std::string& logicalPath)
		{
			if (logicalPath.empty()) return nullptr;
			auto& cache = SeqCache();
			if (auto it = cache.find(logicalPath); it != cache.end())
				return &it->second;

			SequenceAssetData data;
			std::string err;
			if (!SequenceIO::ReadFile(logicalPath, data, &err))
			{
				const std::filesystem::path alt = Paths::AssetRoot() / logicalPath;
				if (!SequenceIO::ReadFile(alt.string(), data, &err))
					return nullptr;
			}
			auto [ins, _] = cache.emplace(logicalPath, std::move(data));
			return &ins->second;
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

			out << YAML::EndMap;
			return std::string(out.c_str()) + "\n";
		}

		bool Parse(const std::string& yamlText, SequenceAssetData& out, std::string* error)
		{
			out = SequenceAssetData{};
			YAML::Node root;
			try { root = YAML::Load(yamlText); }
			catch (const YAML::Exception& ex) { if (error) *error = ex.what(); return false; }
			if (!root || !root.IsMap()) { if (error) *error = "invalid .wseq YAML"; return false; }

			if (root["AssetId"])
				ParseAssetId(root["AssetId"].as<std::string>(), &out.Identity);
			if (root["Name"]) out.Name = root["Name"].as<std::string>();
			if (root["Duration"]) out.Duration = std::max(0.0f, root["Duration"].as<float>());
			if (root["FrameRate"]) out.FrameRate = std::clamp(root["FrameRate"].as<float>(), 1.0f, 240.0f);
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
							if (kn["Time"]) k.Time = kn["Time"].as<float>();
							if (kn["Location"] && kn["Location"].size() == 3)
								k.Location = { kn["Location"][0].as<float>(), kn["Location"][1].as<float>(), kn["Location"][2].as<float>() };
							if (kn["Rotation"] && kn["Rotation"].size() == 3)
								k.RotationEulerDeg = { kn["Rotation"][0].as<float>(), kn["Rotation"][1].as<float>(), kn["Rotation"][2].as<float>() };
							if (kn["Scale"] && kn["Scale"].size() == 3)
								k.Scale = { kn["Scale"][0].as<float>(), kn["Scale"][1].as<float>(), kn["Scale"][2].as<float>() };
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
							if (kn.size() >= 2) mt.Keys.push_back({ kn[0].as<float>(), kn[1].as<float>() });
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
					if (sn["StartTime"]) sp.StartTime = sn["StartTime"].as<float>();
					if (sn["EndTime"]) sp.EndTime = sn["EndTime"].as<float>();
					if (sn["Speed"]) sp.PlaybackSpeed = sn["Speed"].as<float>();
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
							if (kn.size() >= 2) ct.Keys.push_back({ kn[0].as<float>(), kn[1].as<float>() });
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
								lt.Keys.push_back({ kn[0].as<float>(), kn[1].as<float>(),
									{ kn[2].as<float>(), kn[3].as<float>(), kn[4].as<float>() } });
					out.LightTracks.push_back(std::move(lt));
				}
			}

			if (root["Events"] && root["Events"].IsSequence())
			{
				for (const auto& en : root["Events"])
				{
					SeqEventKey ev;
					if (en["Time"]) ev.Time = en["Time"].as<float>();
					if (en["Name"]) ev.EventName = en["Name"].as<std::string>();
					if (en["Payload"]) ev.Payload = en["Payload"].as<std::string>();
					out.Events.push_back(std::move(ev));
				}
			}
			if (error) error->clear();
			return true;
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
	}

	void SequencerSystem::ClearCache()
	{
		SeqCache().clear();
		LastEvalCache().clear();
	}
}