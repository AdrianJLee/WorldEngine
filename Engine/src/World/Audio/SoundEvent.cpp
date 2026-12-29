#include "SoundEvent.h"
#include <algorithm>
#include <random>
#include <sstream>
#include <iomanip>
#include <limits>
#include <yaml-cpp/yaml.h>
#include <cmath>

namespace World::Audio
{
	static std::mt19937 s_Rng(std::random_device{}());

	std::string SoundContainerNode::EvaluateSelection(
		const std::unordered_map<std::string, std::string>& switchParams,
		const std::unordered_map<std::string, float>& blendParams)
	{
		auto tracks = EvaluateTracks(switchParams, blendParams);
		if (!tracks.empty())
		{
			return tracks[0].soundAssetPath;
		}
		return variations.empty() ? "" : variations[0].soundAssetPath;
	}

	std::vector<EvaluatedSoundTrack> SoundContainerNode::EvaluateTracks(
		const std::unordered_map<std::string, std::string>& switchParams,
		const std::unordered_map<std::string, float>& blendParams)
	{
		std::vector<EvaluatedSoundTrack> results;

		switch (type)
		{
		case ContainerType::Single:
			if (!variations.empty())
			{
				results.push_back({ variations[0].soundAssetPath, 1.0f, 0.0f });
			}
			break;

		case ContainerType::Random:
			if (!variations.empty())
			{
				if (variations.size() == 1)
				{
					lastChosenIndex = 0;
					results.push_back({ variations[0].soundAssetPath, 1.0f, 0.0f });
				}
				else
				{
					const bool skipLast = (shuffleNoRepeat && variations.size() > 1 && lastChosenIndex < variations.size());
					float totalWeight = 0.0f;
					for (size_t i = 0; i < variations.size(); ++i)
					{
						if (skipLast && i == lastChosenIndex) continue;
						totalWeight += std::max(0.01f, variations[i].weight);
					}

					if (totalWeight <= 0.0f)
					{
						lastChosenIndex = 0;
						results.push_back({ variations[0].soundAssetPath, 1.0f, 0.0f });
					}
					else
					{
						std::uniform_real_distribution<float> dist(0.0f, totalWeight);
						float roll = dist(s_Rng);

						size_t selectedIndex = static_cast<size_t>(-1);
						size_t lastCandidate = 0;
						float accumulated = 0.0f;
						for (size_t i = 0; i < variations.size(); ++i)
						{
							if (skipLast && i == lastChosenIndex) continue;
							lastCandidate = i;
							accumulated += std::max(0.01f, variations[i].weight);
							if (roll <= accumulated)
							{
								selectedIndex = i;
								break;
							}
						}

						if (selectedIndex == static_cast<size_t>(-1))
						{
							selectedIndex = lastCandidate;
						}

						lastChosenIndex = static_cast<uint32_t>(selectedIndex);
						results.push_back({ variations[selectedIndex].soundAssetPath, 1.0f, 0.0f });
					}
				}
			}
			break;

		case ContainerType::Sequence:
			if (!variations.empty())
			{
				uint32_t idx = sequenceIndex % variations.size();
				++sequenceIndex;
				results.push_back({ variations[idx].soundAssetPath, 1.0f, 0.0f });
			}
			break;

		case ContainerType::Switch:
			{
				auto it = switchParams.find(switchParamName);
				if (it != switchParams.end())
				{
					auto branchIt = switchBranches.find(it->second);
					if (branchIt != switchBranches.end() && branchIt->second)
					{
						return branchIt->second->EvaluateTracks(switchParams, blendParams);
					}
				}
				// Default branch fallback if available
				auto defIt = switchBranches.find("Default");
				if (defIt != switchBranches.end() && defIt->second)
				{
					return defIt->second->EvaluateTracks(switchParams, blendParams);
				}
			}
			break;

		case ContainerType::Blend:
			if (!blendPoints.empty())
			{
				if (blendPoints.size() == 1)
				{
					if (blendPoints[0].second)
					{
						return blendPoints[0].second->EvaluateTracks(switchParams, blendParams);
					}
				}
				else
				{
					float paramVal = 0.0f;
					auto it = blendParams.find(blendParamName);
					if (it != blendParams.end()) paramVal = it->second;

					// Clamp to outer range
					if (paramVal <= blendPoints.front().first)
					{
						if (blendPoints.front().second)
							return blendPoints.front().second->EvaluateTracks(switchParams, blendParams);
					}
					else if (paramVal >= blendPoints.back().first)
					{
						if (blendPoints.back().second)
							return blendPoints.back().second->EvaluateTracks(switchParams, blendParams);
					}
					else
					{
						// Find enclosing span [i, i+1]
						for (size_t i = 0; i + 1 < blendPoints.size(); ++i)
						{
							float p0 = blendPoints[i].first;
							float p1 = blendPoints[i + 1].first;
							if (paramVal >= p0 && paramVal <= p1)
							{
								float span = std::max(1e-4f, p1 - p0);
								float t = std::clamp((paramVal - p0) / span, 0.0f, 1.0f);

								// Equal-power crossfade (cos/sin preserve RMS power)
								float w0 = std::cos(t * 1.57079632679f);
								float w1 = std::sin(t * 1.57079632679f);

								if (blendPoints[i].second)
								{
									auto t0 = blendPoints[i].second->EvaluateTracks(switchParams, blendParams);
									for (auto& trk : t0) trk.volumeScale *= w0;
									results.insert(results.end(), t0.begin(), t0.end());
								}
								if (blendPoints[i + 1].second)
								{
									auto t1 = blendPoints[i + 1].second->EvaluateTracks(switchParams, blendParams);
									for (auto& trk : t1) trk.volumeScale *= w1;
									results.insert(results.end(), t1.begin(), t1.end());
								}
								break;
							}
						}
					}
				}
			}
			break;

		case ContainerType::Layer:
			for (const auto& child : layerChildren)
			{
				if (child.second)
				{
					float layerVol = std::max(0.0f, child.first);
					auto sub = child.second->EvaluateTracks(switchParams, blendParams);
					for (auto& trk : sub)
					{
						trk.volumeScale *= layerVol;
					}
					results.insert(results.end(), sub.begin(), sub.end());
				}
			}
			break;
		}

		if (results.empty() && !variations.empty())
		{
			results.push_back({ variations[0].soundAssetPath, 1.0f, 0.0f });
		}
		return results;
	}

	SoundEvent::SoundEvent(std::string id, BusId busId)
		: m_Id(std::move(id)), m_BusId(busId)
	{
		m_RootContainer = std::make_shared<SoundContainerNode>();
		m_RootContainer->type = ContainerType::Single;
	}

	float SoundEvent::EvaluateRandomVolume() const noexcept
	{
		if (m_MinVolume >= m_MaxVolume) return m_MinVolume;
		std::uniform_real_distribution<float> dist(m_MinVolume, m_MaxVolume);
		return dist(s_Rng);
	}

	float SoundEvent::EvaluateRandomPitch() const noexcept
	{
		float semitones = 0.0f;
		if (m_MinPitchSemitones < m_MaxPitchSemitones)
		{
			std::uniform_real_distribution<float> dist(m_MinPitchSemitones, m_MaxPitchSemitones);
			semitones = dist(s_Rng);
		}
		else
		{
			semitones = m_MinPitchSemitones;
		}
		return PitchSemitonesToRatio(semitones);
	}

	std::vector<EvaluatedSoundTrack> SoundEvent::EvaluateTracks(
		const std::unordered_map<std::string, std::string>& switchParams,
		const std::unordered_map<std::string, float>& blendParams) const
	{
		if (m_RootContainer)
		{
			return m_RootContainer->EvaluateTracks(switchParams, blendParams);
		}
		return {};
	}

	std::string SoundEvent::SerializeYaml() const
	{
		std::ostringstream ss;
		ss << std::setprecision(std::numeric_limits<float>::max_digits10);
		ss << "Id: " << std::quoted(m_Id) << "\n";
		ss << "BusId: " << m_BusId << "\n";
		ss << "MaxInstances: " << m_MaxInstances << "\n";
		ss << "StealPolicy: " << static_cast<int>(m_StealPolicy) << "\n";
		ss << "CooldownSeconds: " << m_CooldownSeconds << "\n";
		ss << "VolumeRange: [" << m_MinVolume << ", " << m_MaxVolume << "]\n";
		ss << "PitchRange: [" << m_MinPitchSemitones << ", " << m_MaxPitchSemitones << "]\n";
		ss << "Spatial:\n";
		ss << "  Is3D: " << (m_Spatial.is3D ? "true" : "false") << "\n";
		ss << "  SpatialMode: " << static_cast<int>(m_Spatial.mode) << "\n";
		ss << "  HalfViewWidth: " << m_Spatial.halfViewWidth << "\n";
		ss << "  MaxPan: " << m_Spatial.maxPan << "\n";
		ss << "  MinDistance: " << m_Spatial.minDistance << "\n";
		ss << "  MaxDistance: " << m_Spatial.maxDistance << "\n";
		ss << "  AttenuationModel: " << static_cast<int>(m_Spatial.model) << "\n";

		if (m_RootContainer)
		{
			ss << "RootContainer:\n";
			ss << "  Type: " << static_cast<int>(m_RootContainer->type) << "\n";
			ss << "  ShuffleNoRepeat: " << (m_RootContainer->shuffleNoRepeat ? "true" : "false") << "\n";

			if (m_RootContainer->type == ContainerType::Switch)
			{
				ss << "  SwitchParamName: " << std::quoted(m_RootContainer->switchParamName) << "\n";
				ss << "  SwitchBranches:\n";
				for (const auto& [branch, node] : m_RootContainer->switchBranches)
				{
					if (node && !node->variations.empty())
					{
						ss << "    " << std::quoted(branch) << ": " << std::quoted(node->variations[0].soundAssetPath) << "\n";
					}
				}
			}
			else if (m_RootContainer->type == ContainerType::Blend)
			{
				ss << "  BlendParamName: " << std::quoted(m_RootContainer->blendParamName) << "\n";
				ss << "  BlendPoints:\n";
				for (const auto& pt : m_RootContainer->blendPoints)
				{
					std::string p = (pt.second && !pt.second->variations.empty()) ? pt.second->variations[0].soundAssetPath : "";
					ss << "    - Threshold: " << pt.first << "\n";
					ss << "      Path: " << std::quoted(p) << "\n";
				}
			}
			else if (m_RootContainer->type == ContainerType::Layer)
			{
				ss << "  LayerTracks:\n";
				for (const auto& layer : m_RootContainer->layerChildren)
				{
					std::string p = (layer.second && !layer.second->variations.empty()) ? layer.second->variations[0].soundAssetPath : "";
					ss << "    - Volume: " << layer.first << "\n";
					ss << "      Path: " << std::quoted(p) << "\n";
				}
			}
			else
			{
				ss << "  Variations:\n";
				for (const auto& v : m_RootContainer->variations)
				{
					ss << "    - Path: " << std::quoted(v.soundAssetPath) << "\n";
					ss << "      Weight: " << v.weight << "\n";
				}
			}
		}
		return ss.str();
	}

	bool SoundEvent::DeserializeYaml(const std::string& yamlText)
	{
		// Parse into an independent container. A failed edit must not mutate either the last
		// valid event or an audio registry entry sharing its container.
		try
		{
			const auto documents = YAML::LoadAll(yamlText);
			if (documents.size() != 1) return false;
			const auto root = documents.front();
			const auto uniqueMap = [](const YAML::Node& map) {
				if (!map.IsMap()) return false;
				std::unordered_map<std::string, bool> seen;
				for (const auto& it : map)
					if (!seen.emplace(it.first.as<std::string>(), true).second) return false;
				return true;
			};
			if (!uniqueMap(root) || !root["Id"] || !root["Id"].IsScalar()) return false;
			SoundEvent next(root["Id"].as<std::string>());
			if (next.m_Id.find_first_not_of(" \t\r\n") == std::string::npos) return false;
			if (root["BusId"]) next.m_BusId = root["BusId"].as<BusId>();
			if (next.m_BusId == kInvalidBusId) return false;
			if (root["MaxInstances"]) next.m_MaxInstances = root["MaxInstances"].as<uint32_t>();
			if (!next.m_MaxInstances) return false;
			if (root["StealPolicy"])
			{
				const auto value = root["StealPolicy"].as<unsigned>();
				if (value > static_cast<unsigned>(StealPolicy::StealReject)) return false;
				next.m_StealPolicy = static_cast<StealPolicy>(value);
			}
			const auto number = [](const YAML::Node& node, float& value) {
				if (node) value = node.as<float>();
				return std::isfinite(value);
			};
			const auto range = [&](const YAML::Node& node, float& lo, float& hi) {
				return !node || (node.IsSequence() && node.size() == 2 && number(node[0], lo)
					&& number(node[1], hi) && lo <= hi);
			};
			if (!number(root["CooldownSeconds"], next.m_CooldownSeconds) || next.m_CooldownSeconds < 0
				|| !range(root["VolumeRange"], next.m_MinVolume, next.m_MaxVolume) || next.m_MinVolume < 0
				|| !range(root["PitchRange"], next.m_MinPitchSemitones, next.m_MaxPitchSemitones)) return false;
			if (const auto spatial = root["Spatial"])
			{
				if (!uniqueMap(spatial)) return false;
				auto& sp = next.m_Spatial;
				if (spatial["Is3D"]) sp.is3D = spatial["Is3D"].as<bool>();
				const auto mode = spatial["SpatialMode"] ? spatial["SpatialMode"].as<unsigned>() : (sp.is3D ? 1u : 0u);
				const auto model = spatial["AttenuationModel"] ? spatial["AttenuationModel"].as<unsigned>() : 2u;
				if (mode > 2 || model > 3) return false;
				sp.mode = static_cast<SpatialMode>(mode);
				sp.is3D = sp.mode == SpatialMode::Spatial3D;
				sp.model = static_cast<AttenuationModel>(model);
				if (!number(spatial["HalfViewWidth"], sp.halfViewWidth) || sp.halfViewWidth <= 0
					|| !number(spatial["MaxPan"], sp.maxPan) || sp.maxPan < 0 || sp.maxPan > 1
					|| !number(spatial["MinDistance"], sp.minDistance) || sp.minDistance < 0
					|| !number(spatial["MaxDistance"], sp.maxDistance) || sp.maxDistance < sp.minDistance) return false;
			}
			const auto container = root["RootContainer"];
			if (!container || !uniqueMap(container) || !container["Type"]) return false;
			auto& c = *next.m_RootContainer;
			const auto type = container["Type"].as<unsigned>();
			if (type > static_cast<unsigned>(ContainerType::Layer)) return false;
			c.type = static_cast<ContainerType>(type);
			if (container["ShuffleNoRepeat"]) c.shuffleNoRepeat = container["ShuffleNoRepeat"].as<bool>();
			if (container["SwitchParamName"]) c.switchParamName = container["SwitchParamName"].as<std::string>();
			if (container["BlendParamName"]) c.blendParamName = container["BlendParamName"].as<std::string>();
			const auto child = [](const std::string& path) {
				auto node = std::make_shared<SoundContainerNode>();
				node->variations.push_back({ path, 1.0f });
				return node;
			};
			if (const auto branches = container["SwitchBranches"]; branches && !branches.IsNull())
			{
				if (!uniqueMap(branches)) return false;
				for (const auto& branch : branches)
				{
					if (!branch.second.IsScalar()) return false;
					c.switchBranches.emplace(branch.first.as<std::string>(), child(branch.second.as<std::string>()));
				}
			}
			for (const std::string key : { "Variations", "BlendPoints", "LayerTracks" })
			{
				const auto items = container[key];
				if (!items || items.IsNull()) continue; // Older emitters write an empty YAML collection as null.
				if (!items.IsSequence()) return false;
				for (const auto& item : items)
				{
					if (!uniqueMap(item) || !item["Path"] || !item["Path"].IsScalar()) return false;
					const auto path = item["Path"].as<std::string>();
					float value = 1.0f;
					if (key == "Variations")
					{
						if (!number(item["Weight"], value) || value < 0) return false;
						c.variations.push_back({ path, value });
					}
					else if (key == "BlendPoints")
					{
						if (!item["Threshold"] || !number(item["Threshold"], value)) return false;
						c.blendPoints.emplace_back(value, child(path));
					}
					else
					{
						if (!number(item["Volume"], value) || value < 0) return false;
						c.layerChildren.emplace_back(value, child(path));
					}
				}
			}
			*this = std::move(next);
			return true;
		}
		catch (const YAML::Exception&) { return false; }
	}
}
