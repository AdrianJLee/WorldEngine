#include "wldpch.h"
#include "World/Level/Runtime/LevelStreamingRuntime.h"

#include "World/Core/Log.h"
#include "World/Core/UUID.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/Vfs/Vfs.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World::Level
{
	struct LevelStreamingRuntime::Impl
	{
		WorldContext* Context{ nullptr };
		std::filesystem::path PhysicalDir;
		std::string LevelId;
		ChunkIndex Index;

		ChunkStreamingCoordinator Coordinator;
		std::unique_ptr<SpatialGridDriver> Driver;
		std::unordered_map<uint64_t, std::shared_ptr<StreamableChunk>> Chunks;

		float LoadDistance{ 256.0f };
		float UnloadDistance{ 320.0f };
		float TimeBudgetMs{ 2.0f };
		bool AsyncIO{ true };
		uint32_t MaxConcurrentLoads{ 4 };
		size_t LastLoggedActive{ static_cast<size_t>(-1) };

		struct Prefetch
		{
			std::vector<uint8_t> Bytes;
			std::atomic<bool> Ready{ false };
			std::atomic<bool> Failed{ false };
		};
		std::unordered_map<uint64_t, Prefetch> Prefetches;
		std::unordered_set<uint64_t> PendingLoads;
		// A queued scene command only holds a weak ticket. Leaving the union or
		// destroying this runtime invalidates it before it can touch the coordinator.
		struct Activation
		{
			ChunkStreamingCoordinator* Target = nullptr;
		};
		std::unordered_map<uint64_t, std::shared_ptr<Activation>> Activations;

		void Activate(uint64_t id)
		{
			if (!scene->IsActive())
			{
				Coordinator.RequestLoad(id);
				return;
			}
			auto& ticket = Activations[id];
			if (ticket && ticket->Target)
				return;
			ticket = std::make_shared<Activation>();
			ticket->Target = &Coordinator;
			if (!scene->DeferStructuralChange([weak = std::weak_ptr<Activation>(ticket), id](Scene& target)
			{
				if (const auto live = weak.lock())
				{
					auto* coordinator = live->Target;
					live->Target = nullptr;
					if (coordinator && coordinator->GetActiveScene() == &target)
						coordinator->RequestLoad(id);
				}
			}))
				ticket.reset();
		}

		World::Vfs::Path LogicalDir() const
		{
			return "levels/" + LevelId + "/cooked";
		}

		bool ReadFile(const std::string& fileName, std::vector<uint8_t>* out) const
		{
			if (!PhysicalDir.empty())
			{
				const std::filesystem::path physical =
					PhysicalDir / "cooked" / std::filesystem::u8path(fileName);
				if (std::filesystem::is_regular_file(physical))
				{
					std::ifstream fin(physical, std::ios::binary);
					if (!fin.is_open())
						return false;
					out->assign(std::istreambuf_iterator<char>(fin), std::istreambuf_iterator<char>());
					return true;
				}
			}

			if (!Context)
				return false;
			const World::Vfs::Path logical = LogicalDir() + "/" + fileName;
			std::error_code ec;
			if (!Context->Vfs().Exists(logical))
				return false;
			return Context->Vfs().Read(logical, *out, ec) && !ec;
		}

		bool ReadChunkBytes(const ChunkIndexEntry& entry, std::vector<uint8_t>* out) const
		{
			return ReadFile(entry.File, out);
		}

		Scene* scene{ nullptr };
	};

	LevelStreamingRuntime::LevelStreamingRuntime()
		: m_Impl(std::make_unique<Impl>())
	{
	}

	LevelStreamingRuntime::~LevelStreamingRuntime()
	{
		if (m_Impl && !m_Impl->Prefetches.empty() && JobSystem::IsRunning())
			JobSystem::WaitAll();
	}

	bool LevelStreamingRuntime::IsReady() const { return m_Impl && !m_Impl->Index.IsEmpty(); }

	const std::string& LevelStreamingRuntime::GetLevelId() const { return m_Impl->LevelId; }

	bool LevelStreamingRuntime::Initialize(WorldContext& context, const std::string& levelId,
		const std::filesystem::path& physicalDir, std::string* error)
	{
		if (levelId.empty())
		{
			if (error) *error = "level id is empty";
			return false;
		}

		m_Impl->Context = &context;
		m_Impl->PhysicalDir = physicalDir;
		m_Impl->LevelId = levelId;
		m_Impl->Chunks.clear();

		const std::filesystem::path physicalIndex =
			physicalDir.empty() ? std::filesystem::path()
				: (physicalDir / "cooked" / ChunkIndex::FileName);
		if (!physicalIndex.empty() && std::filesystem::is_regular_file(physicalIndex))
		{
			if (!ChunkIndex::LoadFromFile(physicalIndex, &m_Impl->Index, error))
				return false;
		}
		else
		{
			std::vector<uint8_t> bytes;
			if (!m_Impl->ReadFile(ChunkIndex::FileName, &bytes) || bytes.empty())
			{
				if (error) *error = "no cooked chunk index for level '" + levelId + "'";
				return false;
			}
			if (!ChunkIndex::Parse(std::string(bytes.begin(), bytes.end()), &m_Impl->Index, error))
				return false;
		}

		if (m_Impl->Index.IsEmpty())
		{
			if (error) *error = "level '" + m_Impl->LevelId + "' has an empty chunk index";
			return false;
		}

		m_Impl->Driver = std::make_unique<SpatialGridDriver>(m_Impl->LoadDistance, m_Impl->UnloadDistance);
		for (const ChunkIndexEntry& entry : m_Impl->Index.Entries())
			m_Impl->Driver->AddChunk(entry.ChunkID, entry.Bounds);

		m_Impl->Coordinator.SetTimeSliceBudgetMs(m_Impl->TimeBudgetMs);
		m_Impl->Coordinator.SetMaxConcurrentLoads(m_Impl->MaxConcurrentLoads);
		WLD_CORE_WARN("[level] Streaming ready: '{0}', {1} chunks, view distance {2}/{3}m",
			m_Impl->LevelId, m_Impl->Index.Entries().size(),
			m_Impl->LoadDistance, m_Impl->UnloadDistance);
		return true;
	}

	void LevelStreamingRuntime::SetScene(Scene* scene)
	{
		if (scene != m_Impl->scene && m_Impl->scene)
		{
			// Deactivate against the old scene while it is still alive. Reset the
			// driver's hysteresis too, so the new scene can enter those same chunks.
			m_Impl->Activations.clear();
			m_Impl->PendingLoads.clear();
			std::vector<uint64_t> loads, unloads;
			if (m_Impl->Driver)
				m_Impl->Driver->EvaluateObservers(nullptr, 0, loads, unloads);
			for (const uint64_t id : unloads)
				m_Impl->Coordinator.RequestUnload(id);
		}
		m_Impl->scene = scene;
		m_Impl->Coordinator.SetActiveScene(scene);
	}

	void LevelStreamingRuntime::SetDeltaState(DeltaStateRegistry* deltaState)
	{
		m_Impl->Coordinator.SetDeltaStateRegistry(deltaState);
	}

	void LevelStreamingRuntime::SetViewDistances(float viewDistance, float unloadDistance)
	{
		m_Impl->LoadDistance = viewDistance;
		m_Impl->UnloadDistance = unloadDistance > viewDistance ? unloadDistance : viewDistance * 1.25f;
		if (m_Impl->Driver)
		{
			m_Impl->Driver->SetLoadDistance(m_Impl->LoadDistance);
			m_Impl->Driver->SetUnloadDistance(m_Impl->UnloadDistance);
		}
	}

	void LevelStreamingRuntime::SetTimeBudgetMs(float budgetMs)
	{
		m_Impl->TimeBudgetMs = budgetMs > 0.0f ? budgetMs : 0.0f;
		m_Impl->Coordinator.SetTimeSliceBudgetMs(m_Impl->TimeBudgetMs);
	}

	void LevelStreamingRuntime::SetAsyncIO(bool enabled) { m_Impl->AsyncIO = enabled; }

	void LevelStreamingRuntime::SetMaxConcurrentLoads(uint32_t maxLoads)
	{
		m_Impl->MaxConcurrentLoads = std::clamp(maxLoads, 1u, 32u);
		m_Impl->Coordinator.SetMaxConcurrentLoads(m_Impl->MaxConcurrentLoads);
	}

	uint32_t LevelStreamingRuntime::GetMaxConcurrentLoads() const
	{
		return m_Impl->MaxConcurrentLoads;
	}

	size_t LevelStreamingRuntime::PendingPrefetches() const
	{
		size_t pending = 0;
		for (const auto& [id, prefetch] : m_Impl->Prefetches)
			if (!prefetch.Ready.load(std::memory_order_acquire)
				&& !prefetch.Failed.load(std::memory_order_relaxed))
				++pending;
		return pending;
	}

	void LevelStreamingRuntime::Update(Timestep frameTime, const glm::vec3& viewPosition,
		const glm::mat4&)
	{
		UpdateObservers(frameTime, &viewPosition, 1);
	}

	bool LevelStreamingRuntime::UpdateObservers(Timestep, const glm::vec3* positions, size_t count)
	{
		if (!IsReady() || !m_Impl->scene)
			return false;

		std::vector<uint64_t> toLoad;
		std::vector<uint64_t> toUnload;
		if (!m_Impl->Driver->EvaluateObservers(positions, count, toLoad, toUnload))
			return false;

		const auto findEntry = [this](uint64_t chunkId) -> const ChunkIndexEntry*
		{
			for (const ChunkIndexEntry& candidate : m_Impl->Index.Entries())
				if (candidate.ChunkID == chunkId)
					return &candidate;
			return nullptr;
		};

		for (const uint64_t chunkId : toLoad)
			m_Impl->PendingLoads.insert(chunkId);
		for (const uint64_t chunkId : toUnload)
		{
			m_Impl->PendingLoads.erase(chunkId);
			m_Impl->Activations.erase(chunkId);
		}
		for (auto it = m_Impl->PendingLoads.begin(); it != m_Impl->PendingLoads.end();)
		{
			const auto chunk = m_Impl->Chunks.find(*it);
			if (chunk != m_Impl->Chunks.end() && chunk->second->GetState() == ChunkState::Active)
			{
				m_Impl->Activations.erase(*it);
				it = m_Impl->PendingLoads.erase(it);
			}
			else
				++it;
		}

		// A worker retains its slot until it publishes Ready. A cancelled read
		// must neither spawn entities nor leave its byte buffer resident forever.
		for (auto it = m_Impl->Prefetches.begin(); it != m_Impl->Prefetches.end();)
			it = !m_Impl->PendingLoads.count(it->first) && it->second.Ready.load(std::memory_order_acquire)
				? m_Impl->Prefetches.erase(it) : std::next(it);

		if (m_Impl->AsyncIO && JobSystem::IsRunning())
		{
			size_t activePrefetches = PendingPrefetches();
			const std::vector<uint64_t> prefetchSnapshot(m_Impl->PendingLoads.begin(), m_Impl->PendingLoads.end());
			for (const uint64_t chunkId : prefetchSnapshot)
			{
				if (activePrefetches >= m_Impl->MaxConcurrentLoads)
					break;
				if (m_Impl->Chunks.count(chunkId) || m_Impl->Prefetches.count(chunkId))
					continue;
				const ChunkIndexEntry* entry = findEntry(chunkId);
				if (!entry)
					continue;

				Impl* impl = m_Impl.get();
				Impl::Prefetch* slot = &m_Impl->Prefetches[chunkId];
				const auto payload = [impl, slot, chunkId]()
				{
					const char* fileName = nullptr;
					for (const ChunkIndexEntry& candidate : impl->Index.Entries())
						if (candidate.ChunkID == chunkId)
						{
							fileName = candidate.File.c_str();
							break;
						}

					std::vector<uint8_t> bytes;
					const bool ok = fileName && impl->ReadFile(fileName, &bytes) && !bytes.empty();
					if (ok)
						slot->Bytes = std::move(bytes);
					else
						slot->Failed.store(true, std::memory_order_relaxed);
					slot->Ready.store(true, std::memory_order_release);
				};

				using Payload = std::decay_t<decltype(payload)>;
				JobDecl job;
				job.Emplace(payload);
				job.Entry = [](void* data) { (*static_cast<Payload*>(data))(); };
				++activePrefetches;
				JobSystem::Kick(std::move(job), JobPriority::Low);
			}
		}

		const auto loadLoopStart = std::chrono::steady_clock::now();
		size_t processedChunks = 0;
		const std::vector<uint64_t> pendingSnapshot(m_Impl->PendingLoads.begin(), m_Impl->PendingLoads.end());
		for (const uint64_t chunkId : pendingSnapshot)
		{
			if (processedChunks > 0)
			{
				const double elapsedMs = std::chrono::duration<double, std::milli>(
					std::chrono::steady_clock::now() - loadLoopStart).count();
				if (elapsedMs >= static_cast<double>(m_Impl->TimeBudgetMs))
					break;
			}

			if (m_Impl->Chunks.count(chunkId) == 0)
			{
				std::vector<uint8_t> bytes;
				if (m_Impl->AsyncIO && JobSystem::IsRunning())
				{
					const auto it = m_Impl->Prefetches.find(chunkId);
					if (it == m_Impl->Prefetches.end()
						|| !it->second.Ready.load(std::memory_order_acquire))
						continue;
					if (it->second.Failed.load(std::memory_order_relaxed))
					{
						WLD_CORE_ERROR("[level] Chunk {0} background read failed", chunkId);
						m_Impl->Prefetches.erase(it);
						++processedChunks;
						continue;
					}
					bytes = std::move(it->second.Bytes);
					m_Impl->Prefetches.erase(it);
				}
				else
				{
					const ChunkIndexEntry* entry = findEntry(chunkId);
					if (!entry || !m_Impl->ReadChunkBytes(*entry, &bytes))
					{
						WLD_CORE_ERROR("[level] Chunk {0} read 0 bytes", chunkId);
						++processedChunks;
						continue;
					}
				}

				auto chunk = std::make_shared<StreamableChunk>();
				std::string loadError;
				if (!chunk->LoadFromMemory(bytes, std::to_string(chunkId), &loadError))
				{
					WLD_CORE_ERROR("[level] Chunk {0} load failed: {1}", chunkId, loadError);
					++processedChunks;
					continue;
				}
				m_Impl->Coordinator.RegisterChunk(chunk);
				m_Impl->Chunks.emplace(chunkId, std::move(chunk));
			}
			m_Impl->Activate(chunkId);
			++processedChunks;
		}

		for (const uint64_t chunkId : toUnload)
			m_Impl->Coordinator.RequestUnload(chunkId);

		const size_t active = ActiveChunks();
		if (active != m_Impl->LastLoggedActive)
		{
			m_Impl->LastLoggedActive = active;
			WLD_CORE_WARN("[level] Streaming '{0}': active {1}/{2} chunks, entities {3}",
				m_Impl->LevelId, active, m_Impl->Index.Entries().size(), ActiveEntityCount());
		}
		return true;
	}

	size_t LevelStreamingRuntime::TotalChunks() const { return m_Impl->Index.Entries().size(); }
	size_t LevelStreamingRuntime::LoadedChunks() const { return m_Impl->Chunks.size(); }
	size_t LevelStreamingRuntime::ActiveChunks() const { return m_Impl->Coordinator.ActiveChunkCount(); }

	size_t LevelStreamingRuntime::ActiveEntityCount() const
	{
		size_t total = 0;
		for (const auto& [id, chunk] : m_Impl->Chunks)
			if (chunk && chunk->GetState() == ChunkState::Active)
				total += chunk->GetSpawnedCount();
		return total;
	}
}
