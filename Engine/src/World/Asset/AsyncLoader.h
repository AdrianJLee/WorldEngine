#pragma once

#include "World/Core/Export.h"
#include "World/Core/StringPool.h"
#include "World/Core/Thread/Thread.h"
#include "World/Renderer/Mesh.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	//
	// ---------------------------------------------------------------------------
	class WLD_API AsyncLoader
	{
	public:
		enum class Phase : uint8_t
		{
			None = 0,
			Pending,
			Ready,
			Failed,
		};

		struct Status
		{
			Phase State = Phase::None;
			std::string Error;
		};

		AsyncLoader() = default;
		~AsyncLoader();
		AsyncLoader(const AsyncLoader&) = delete;
		AsyncLoader& operator=(const AsyncLoader&) = delete;

		//
		Status RequestMesh(PathId path, bool* startedNew = nullptr);

		std::size_t PumpCompletions();
		std::size_t PumpCompletions(std::vector<PathId>* outAdoptedPaths, std::size_t maxAdopts = 0);

		void Cancel(PathId path);
		void Clear();

		Status Query(PathId path) const;

		std::size_t PendingCount() const;
		std::size_t ReadyCount() const;
		std::size_t FailedCount() const;
		std::vector<std::string> DescribeEntries() const;
		std::string Describe() const;

	private:
		struct Entry
		{
			Phase State = Phase::None;
			std::string Error;
			Ref<Mesh> Prepared;
		};

		void Publish(PathId path, Ref<Mesh> mesh, std::string error);

		mutable std::mutex m_Mutex;
		std::unordered_map<PathId, Entry> m_Entries;
		std::vector<PathId> m_ReadyQueue;
		JobCounter m_InFlight;
	};
}
