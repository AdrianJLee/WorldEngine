#pragma once

#include "World/Core/Export.h"

#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace World::Ai
{
	struct WLD_API FileModification
	{
		std::string relativePath;
		std::string backupPath;
		bool wasCreated = false;
		std::string hashBefore;
		std::string hashAfter;
		std::string contentBefore;
		std::string contentAfter;
	};

	struct WLD_API Changeset
	{
		std::string id;
		std::string description;
		std::string role;
		std::string projectRoot;
		std::vector<FileModification> files;
		bool applied = false;
		bool reverted = false;

		std::string ToJson() const;
	};

	class WLD_API ChangesetTracker
	{
	public:
		static ChangesetTracker& Get();

		std::string BeginChangeset(const std::string& projectRoot,
			const std::string& role,
			const std::string& description = "");

		bool StageFileWrite(const std::string& changesetId,
			const std::string& projectRoot,
			const std::string& relativePath,
			const std::string& newContent,
			std::string& outError);

		bool ApplyChangeset(const std::string& changesetId,
			const std::string& projectRoot,
			std::string& outError);

		bool RevertChangeset(const std::string& changesetId,
			const std::string& projectRoot,
			std::string& outError);

		std::string GetChangesetDiff(const std::string& changesetId) const;

		const Changeset* GetChangeset(const std::string& changesetId) const;

		std::vector<Changeset> ListChangesets(const std::string& projectRoot = "") const;

		void Clear();

		static void RegisterCommands(class CommandRegistry& reg);

	private:
		mutable std::mutex m_Mutex;
		std::map<std::string, Changeset> m_Changesets;
		uint64_t m_Counter = 0;
	};
}
