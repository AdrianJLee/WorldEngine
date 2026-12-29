#pragma once

#include "World/Core/Export.h"
#include <cstdint>
#include <string>
#include <vector>
#include <memory>

namespace World
{
	class Tilemap;

	enum class RuleNeighbor : uint8_t
	{
		Ignore = 0,
		This = 1,
		NotThis = 2
	};

	struct WLD_API RuleTileRule
	{
		uint8_t Neighbors[8] { 0 };
		uint16_t OutputTileId = 1;
	};

	class WLD_API RuleTile
	{
	public:
		RuleTile() = default;
		RuleTile(std::string name, std::string atlasPath, uint16_t defaultTileId = 1);

		const std::string& GetName() const noexcept { return m_Name; }
		void SetName(std::string name) { m_Name = std::move(name); }

		const std::string& GetAtlasPath() const noexcept { return m_AtlasPath; }
		void SetAtlasPath(std::string path) { m_AtlasPath = std::move(path); }

		uint16_t GetDefaultTileId() const noexcept { return m_DefaultTileId; }
		void SetDefaultTileId(uint16_t id) noexcept { m_DefaultTileId = id; }

		const std::vector<RuleTileRule>& GetRules() const noexcept { return m_Rules; }
		std::vector<RuleTileRule>& GetRules() noexcept { return m_Rules; }
		void AddRule(const RuleTileRule& rule) { m_Rules.push_back(rule); }
		void ClearRules() { m_Rules.clear(); }

		uint16_t ResolveTile(const Tilemap& tilemap, int x, int y) const;

		static RuleTile CreateStandard47Template(std::string name, std::string atlasPath, uint16_t baseTileId);

		std::string SerializeYaml() const;
		bool DeserializeYaml(const std::string& yaml);
		bool DeserializeYaml(const std::string& yaml, std::string* diagnostic);
		static void ClearCache();

		static std::shared_ptr<RuleTile> LoadFromFile(const std::string& filepath);
		static std::shared_ptr<RuleTile> GetOrLoad(const std::string& filepath);
		bool SaveToFile(const std::string& filepath) const;

	private:
		std::string m_Name { "NewRuleTile" };
		std::string m_AtlasPath;
		uint16_t m_DefaultTileId = 1;
		std::vector<RuleTileRule> m_Rules;
	};
}
