#include "wldpch.h"
#include "World/Renderer/RuleTile.h"
#include "World/Renderer/Tilemap.h"
#include "World/Core/Log.h"

#include <yaml-cpp/yaml.h>
#include <fstream>
#include <unordered_map>
#include <mutex>

namespace World
{
	namespace
	{
		static std::unordered_map<std::string, std::shared_ptr<RuleTile>> s_RuleTileCache;
		static std::mutex s_RuleTileCacheMutex;
	}

	RuleTile::RuleTile(std::string name, std::string atlasPath, uint16_t defaultTileId)
		: m_Name(std::move(name)), m_AtlasPath(std::move(atlasPath)), m_DefaultTileId(defaultTileId)
	{
	}

	uint16_t RuleTile::ResolveTile(const Tilemap& tilemap, int x, int y) const
	{
		static const int dx[8] = { -1,  0,  1, -1,  1, -1,  0,  1 };
		static const int dy[8] = { -1, -1, -1,  0,  0,  1,  1,  1 };

		for (const auto& rule : m_Rules)
		{
			bool matched = true;
			for (int i = 0; i < 8; ++i)
			{
				const uint8_t req = rule.Neighbors[i];
				if (req == static_cast<uint8_t>(RuleNeighbor::Ignore))
					continue;

				const int nx = x + dx[i];
				const int ny = y + dy[i];
				bool isNeighborSolid = false;
				if (nx >= 0 && nx < static_cast<int>(tilemap.GetWidth()) &&
				    ny >= 0 && ny < static_cast<int>(tilemap.GetHeight()))
				{
					isNeighborSolid = tilemap.IsSolid(nx, ny) || (tilemap.GetTile(nx, ny) != 0);
				}

				if (req == static_cast<uint8_t>(RuleNeighbor::This) && !isNeighborSolid)
				{
					matched = false;
					break;
				}
				if (req == static_cast<uint8_t>(RuleNeighbor::NotThis) && isNeighborSolid)
				{
					matched = false;
					break;
				}
			}

			if (matched)
				return rule.OutputTileId;
		}

		return m_DefaultTileId;
	}

	RuleTile RuleTile::CreateStandard47Template(std::string name, std::string atlasPath, uint16_t baseTileId)
	{
		RuleTile rt(std::move(name), std::move(atlasPath), baseTileId);

		const uint8_t T = static_cast<uint8_t>(RuleNeighbor::This);
		const uint8_t N = static_cast<uint8_t>(RuleNeighbor::NotThis);
		const uint8_t X = static_cast<uint8_t>(RuleNeighbor::Ignore);

		rt.AddRule({ { X, N, X,  N, N,  X, N, X }, static_cast<uint16_t>(baseTileId + 15) });

		rt.AddRule({ { X, N, X,  N, T,  X, T, X }, static_cast<uint16_t>(baseTileId + 1) });
		rt.AddRule({ { X, N, X,  T, N,  X, T, X }, static_cast<uint16_t>(baseTileId + 2) });
		rt.AddRule({ { X, T, X,  N, T,  X, N, X }, static_cast<uint16_t>(baseTileId + 3) });
		rt.AddRule({ { X, T, X,  T, N,  X, N, X }, static_cast<uint16_t>(baseTileId + 4) });

		rt.AddRule({ { X, N, X,  N, T,  X, N, X }, static_cast<uint16_t>(baseTileId + 1) });
		rt.AddRule({ { X, N, X,  T, N,  X, N, X }, static_cast<uint16_t>(baseTileId + 2) });
		rt.AddRule({ { X, N, X,  N, N,  X, T, X }, static_cast<uint16_t>(baseTileId + 1) });
		rt.AddRule({ { X, T, X,  N, N,  X, N, X }, static_cast<uint16_t>(baseTileId + 3) });

		rt.AddRule({ { X, N, X,  T, T,  X, T, X }, static_cast<uint16_t>(baseTileId + 5) });
		rt.AddRule({ { X, T, X,  T, T,  X, N, X }, static_cast<uint16_t>(baseTileId + 6) });
		rt.AddRule({ { X, T, X,  N, T,  X, T, X }, static_cast<uint16_t>(baseTileId + 7) });
		rt.AddRule({ { X, T, X,  T, N,  X, T, X }, static_cast<uint16_t>(baseTileId + 8) });

		rt.AddRule({ { N, T, T,  T, T,  T, T, T }, static_cast<uint16_t>(baseTileId + 9) });
		rt.AddRule({ { T, T, N,  T, T,  T, T, T }, static_cast<uint16_t>(baseTileId + 10) });
		rt.AddRule({ { T, T, T,  T, T,  N, T, T }, static_cast<uint16_t>(baseTileId + 11) });
		rt.AddRule({ { T, T, T,  T, T,  T, T, N }, static_cast<uint16_t>(baseTileId + 12) });

		rt.AddRule({ { X, T, X,  N, N,  X, T, X }, static_cast<uint16_t>(baseTileId + 13) });
		rt.AddRule({ { X, N, X,  T, T,  X, N, X }, static_cast<uint16_t>(baseTileId + 14) });

		rt.AddRule({ { X, T, X,  T, T,  X, T, X }, baseTileId });

		return rt;
	}

	std::string RuleTile::SerializeYaml() const
	{
		YAML::Emitter out;
		out << YAML::BeginMap;
		out << YAML::Key << "Name" << YAML::Value << m_Name;
		out << YAML::Key << "AtlasPath" << YAML::Value << m_AtlasPath;
		out << YAML::Key << "DefaultTileId" << YAML::Value << m_DefaultTileId;

		out << YAML::Key << "Rules" << YAML::Value << YAML::BeginSeq;
		for (const auto& r : m_Rules)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "OutputTileId" << YAML::Value << r.OutputTileId;
			out << YAML::Key << "Neighbors" << YAML::Value << YAML::Flow << YAML::BeginSeq;
			for (int i = 0; i < 8; ++i)
				out << static_cast<int>(r.Neighbors[i]);
			out << YAML::EndSeq;
			out << YAML::EndMap;
		}
		out << YAML::EndSeq;
		out << YAML::EndMap;

		return out.c_str();
	}

	bool RuleTile::DeserializeYaml(const std::string& yaml)
	{
		return DeserializeYaml(yaml, nullptr);
	}

	bool RuleTile::DeserializeYaml(const std::string& yaml, std::string* diagnostic)
	{
		if (diagnostic) diagnostic->clear();
		try
		{
			const YAML::Node root = YAML::Load(yaml);
			const auto reject = [diagnostic](const YAML::Node& node, const std::string& field) {
				if (diagnostic)
					*diagnostic = field + " (" + std::to_string(node.Mark().line + 1) + ", "
						+ std::to_string(node.Mark().column + 1) + ")";
				return false;
			};
			if (!root || !root.IsMap() || !(root["Name"] || root["AtlasPath"] || root["Rules"] || root["DefaultTileId"]))
				return reject(root, "RuleTile");
			// Legacy assets may omit a field. A present but malformed field is
			// never silently treated as an empty list or an all-ignore rule.
			RuleTile parsed;
			if (root["Name"]) parsed.m_Name = root["Name"].as<std::string>();
			if (root["AtlasPath"]) parsed.m_AtlasPath = root["AtlasPath"].as<std::string>();
			if (root["DefaultTileId"]) parsed.m_DefaultTileId = root["DefaultTileId"].as<uint16_t>();
			if (!parsed.m_DefaultTileId) return reject(root["DefaultTileId"], "DefaultTileId");
			const auto rules = root["Rules"];
			if (rules && !rules.IsSequence()) return reject(rules, "Rules");
			if (rules)
			{
				for (const auto& node : rules)
				{
					if (!node.IsMap() || (!node["Neighbors"] && !node["OutputTileId"]))
						return reject(node, "Rules[" + std::to_string(parsed.m_Rules.size()) + "]");
					RuleTileRule rule;
					if (node["OutputTileId"]) rule.OutputTileId = node["OutputTileId"].as<uint16_t>();
					if (!rule.OutputTileId) return reject(node, "OutputTileId");
					const auto neighbors = node["Neighbors"];
					if (neighbors)
					{
						if (!neighbors.IsSequence() || neighbors.size() != 8)
							return reject(neighbors, "Neighbors[8]");
						for (size_t i = 0; i < 8; ++i)
						{
							const int value = neighbors[i].as<int>();
							if (value < 0 || value > static_cast<int>(RuleNeighbor::NotThis))
								return reject(neighbors[i], "Neighbors[" + std::to_string(i) + "]");
							rule.Neighbors[i] = static_cast<uint8_t>(value);
						}
					}
					parsed.AddRule(rule);
				}
			}
			*this = std::move(parsed);
			return true;
		}
		catch (const std::exception& e)
		{
			if (diagnostic) *diagnostic = e.what();
			WLD_WARN("RuleTile::DeserializeYaml failed: {0}", e.what());
			return false;
		}
	}

	void RuleTile::ClearCache()
	{
		std::lock_guard<std::mutex> lock(s_RuleTileCacheMutex);
		s_RuleTileCache.clear();
	}

	std::shared_ptr<RuleTile> RuleTile::LoadFromFile(const std::string& filepath)
	{
		std::ifstream file(filepath);
		if (!file.is_open()) return nullptr;

		std::string str((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		auto rt = std::make_shared<RuleTile>();
		if (!rt->DeserializeYaml(str))
			return nullptr;
		return rt;
	}

	std::shared_ptr<RuleTile> RuleTile::GetOrLoad(const std::string& filepath)
	{
		std::lock_guard<std::mutex> lock(s_RuleTileCacheMutex);
		auto it = s_RuleTileCache.find(filepath);
		if (it != s_RuleTileCache.end() && it->second)
			return it->second;

		auto rt = LoadFromFile(filepath);
		if (rt)
			s_RuleTileCache[filepath] = rt;
		return rt;
	}

	bool RuleTile::SaveToFile(const std::string& filepath) const
	{
		std::ofstream file(filepath, std::ios::trunc);
		if (!file.is_open()) return false;
		file << SerializeYaml();
		return true;
	}
}
