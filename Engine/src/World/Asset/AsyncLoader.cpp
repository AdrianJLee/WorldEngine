#include "wldpch.h"

#include "World/Asset/AsyncLoader.h"

#include "World/Asset/WModelIO.h"
#include "World/Core/Thread/JobSystem.h"

namespace World
{
	namespace
	{
		Ref<Mesh> LoadMeshNow(const std::string& logicalPath, std::string* error)
		{
			std::vector<uint8_t> bytes;
			if (!Asset::WModelIO::ReadRawBytes(logicalPath, bytes, error))
				return nullptr;

			Asset::WModelData data;
			if (!Asset::WModelIO::Parse(bytes.data(), bytes.size(), data, error))
				return nullptr;

			return Mesh::BuildFromWModel(std::move(data), logicalPath, error);
		}

		struct MeshJob
		{
			AsyncLoader* Self = nullptr;
			PathId Path;
			std::string LogicalPath;
		};
	}

	AsyncLoader::~AsyncLoader()
	{
		m_InFlight.Cancel();
		if (JobSystem::IsRunning())
			JobSystem::Wait(&m_InFlight);
		Clear();
	}

	AsyncLoader::Status AsyncLoader::RequestMesh(PathId path, bool* startedNew)
	{
		if (startedNew) *startedNew = false;
		if (!path.IsValid())
			return Status { Phase::Failed, "path is empty" };

		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			const auto found = m_Entries.find(path);
			if (found != m_Entries.end() && found->second.State != Phase::None)
				return Status { found->second.State, found->second.Error };
			m_Entries[path].State = Phase::Pending;
		}
		if (startedNew) *startedNew = true;

		const std::string logical = StringPool::Get().PathOf(path);
		const bool runAsync = JobSystem::IsRunning() && JobSystem::ParallelAllowed();
		if (!runAsync)
		{
			std::string error;
			Ref<Mesh> mesh = LoadMeshNow(logical, &error);
			Publish(path, std::move(mesh), std::move(error));
			return Query(path);
		}

		JobDecl job;
		job.Emplace(MeshJob { this, path, logical });
		job.Priority = JobPriority::Low;
		job.Counter = &m_InFlight;
		job.Entry = [](void* data)
		{
			auto* payload = static_cast<MeshJob*>(data);
			std::string error;
			Ref<Mesh> mesh = LoadMeshNow(payload->LogicalPath, &error);
			payload->Self->Publish(payload->Path, std::move(mesh), std::move(error));
		};
		JobSystem::Kick(std::move(job));

		return Query(path);
	}

	void AsyncLoader::Publish(PathId path, Ref<Mesh> mesh, std::string error)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		const auto found = m_Entries.find(path);
		if (found == m_Entries.end() || found->second.State != Phase::Pending)
			return;

		Entry& entry = found->second;
		if (mesh)
		{
			entry.State = Phase::Ready;
			entry.Prepared = std::move(mesh);
			m_ReadyQueue.push_back(path);
		}
		else
		{
			entry.State = Phase::Failed;
			entry.Error = std::move(error);
		}
	}

	std::size_t AsyncLoader::PumpCompletions()
	{
		return PumpCompletions(nullptr, 0);
	}

	std::size_t AsyncLoader::PumpCompletions(std::vector<PathId>* outAdoptedPaths, std::size_t maxAdopts)
	{
		std::vector<PathId> ready;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (maxAdopts == 0 || m_ReadyQueue.size() <= maxAdopts)
			{
				ready.swap(m_ReadyQueue);
			}
			else
			{
				ready.assign(m_ReadyQueue.begin(), m_ReadyQueue.begin() + static_cast<std::ptrdiff_t>(maxAdopts));
				m_ReadyQueue.erase(m_ReadyQueue.begin(), m_ReadyQueue.begin() + static_cast<std::ptrdiff_t>(maxAdopts));
			}
		}

		std::size_t adopted = 0;
		for (const PathId path : ready)
		{
			Ref<Mesh> mesh;
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				const auto found = m_Entries.find(path);
				if (found == m_Entries.end() || found->second.State != Phase::Ready)
					continue;
				mesh = std::move(found->second.Prepared);
				m_Entries.erase(found);
			}
			if (Mesh::AdoptWModel(path, std::move(mesh)))
			{
				++adopted;
				if (outAdoptedPaths)
					outAdoptedPaths->push_back(path);
			}
		}
		return adopted;
	}

	void AsyncLoader::Cancel(PathId path)
	{
		if (!path.IsValid())
			return;
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Entries.erase(path);
		m_ReadyQueue.erase(
			std::remove(m_ReadyQueue.begin(), m_ReadyQueue.end(), path), m_ReadyQueue.end());
	}

	void AsyncLoader::Clear()
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Entries.clear();
		m_ReadyQueue.clear();
	}

	AsyncLoader::Status AsyncLoader::Query(PathId path) const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		const auto found = m_Entries.find(path);
		if (found == m_Entries.end())
			return Status {};
		return Status { found->second.State, found->second.Error };
	}

	std::size_t AsyncLoader::PendingCount() const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::size_t count = 0;
		for (const auto& [path, entry] : m_Entries)
			if (entry.State == Phase::Pending)
				++count;
		return count;
	}

	std::size_t AsyncLoader::ReadyCount() const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::size_t count = 0;
		for (const auto& [path, entry] : m_Entries)
			if (entry.State == Phase::Ready)
				++count;
		return count;
	}

	std::size_t AsyncLoader::FailedCount() const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::size_t count = 0;
		for (const auto& [path, entry] : m_Entries)
			if (entry.State == Phase::Failed)
				++count;
		return count;
	}

	std::vector<std::string> AsyncLoader::DescribeEntries() const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::vector<std::string> lines;
		lines.reserve(m_Entries.size());
		for (const auto& [path, entry] : m_Entries)
		{
			std::string line(StringPool::Get().PathOf(path));
			switch (entry.State)
			{
				case Phase::Pending: line += " (pending)"; break;
				case Phase::Ready: line += " (ready)"; break;
				case Phase::Failed: line += " (failed: " + entry.Error + ")"; break;
				case Phase::None:
				default: break;
			}
			lines.push_back(std::move(line));
		}
		std::sort(lines.begin(), lines.end());
		return lines;
	}

	std::string AsyncLoader::Describe() const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::size_t pending = 0;
		std::size_t ready = 0;
		std::size_t failed = 0;
		for (const auto& [path, entry] : m_Entries)
		{
			switch (entry.State)
			{
				case Phase::Pending: ++pending; break;
				case Phase::Ready: ++ready; break;
				case Phase::Failed: ++failed; break;
				case Phase::None:
				default: break;
			}
		}
		return "loaded=" + std::to_string(ready)
			+ " pending=" + std::to_string(pending)
			+ " failed=" + std::to_string(failed);
	}
}
