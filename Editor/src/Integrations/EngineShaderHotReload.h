#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace World::Editor
{
	//
	//
	class EngineShaderHotReload
	{
	public:
		static constexpr double kDebounceSeconds = 0.15;

		EngineShaderHotReload() = default;

		bool Poll(double deltaSeconds);

		void SetRoot(const std::filesystem::path& root) { m_Root = root; }
		const std::filesystem::path& Root() const { return m_Root; }

		bool Available() const;

		void Shutdown();

	private:
		void Scan(std::unordered_map<std::string, uint64_t>& out) const;
		static bool HashFile(const std::filesystem::path& path, uint64_t& out);
		void ReportChanges(const std::unordered_map<std::string, uint64_t>& before,
			const std::unordered_map<std::string, uint64_t>& after) const;

		std::filesystem::path m_Root;
		std::unordered_map<std::string, uint64_t> m_Stable;
		std::unordered_map<std::string, uint64_t> m_Pending;
		double m_PendingElapsed = 0.0;
		bool m_HasBaseline = false;
		bool m_HasPending = false;
	};
}
