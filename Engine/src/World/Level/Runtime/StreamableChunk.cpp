#include "wldpch.h"
#include "World/Level/Runtime/StreamableChunk.h"
#include "World/Core/Log.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Scene/SceneSerializer.h"
#include <fstream>
#include <glm/gtc/quaternion.hpp>
#include <vector>
#include <unordered_set>
#include <stdexcept>

namespace World::Level
{
	struct StreamableChunk::Impl
	{
		ChunkHeader Header;
		ChunkBounds Bounds;
		ChunkState State{ ChunkState::Unloaded };
		std::unique_ptr<StaticEntityRecord[]> Records;
		size_t RecordCount{ 0 };
		std::vector<Entity> SpawnedEntities;
		std::vector<std::string> DocumentYaml;
		Scene* ActiveScene{ nullptr };

		void Release()
		{
			for (auto& entity : SpawnedEntities)
			{
				if (!entity.IsValid()) continue;
				ActiveScene->RemovePrefabInstance(entity);
				Entity::DestroyEntity(ActiveScene, entity);
			}
			SpawnedEntities.clear();
			ActiveScene = nullptr;
			State = ChunkState::MemoryReady;
		}
	};

	StreamableChunk::StreamableChunk()
		: m_Impl(std::make_unique<Impl>())
	{
	}

	StreamableChunk::~StreamableChunk()
	{
		if (m_Impl && m_Impl->ActiveScene) m_Impl->Release();
	}

	bool StreamableChunk::LoadFromFile(const std::filesystem::path& chunkPath, std::string* outError)
	{
		if (!std::filesystem::exists(chunkPath))
		{
			if (outError) *outError = "Chunk file not found: " + chunkPath.string();
			m_Impl->State = ChunkState::Unloaded;
			return false;
		}

		std::ifstream fin(chunkPath, std::ios::binary);
		if (!fin.is_open())
		{
			if (outError) *outError = "Failed to open chunk file: " + chunkPath.string();
			m_Impl->State = ChunkState::Unloaded;
			return false;
		}
		fin.seekg(0, std::ios::end);
		const std::streamoff size = fin.tellg();
		fin.seekg(0, std::ios::beg);
		if (size <= 0)
		{
			if (outError) *outError = "Chunk file is empty: " + chunkPath.string();
			m_Impl->State = ChunkState::Unloaded;
			return false;
		}

		std::vector<uint8_t> bytes(static_cast<size_t>(size));
		fin.read(reinterpret_cast<char*>(bytes.data()), size);
		return LoadFromMemory(bytes, chunkPath.u8string(), outError);
	}

	bool StreamableChunk::LoadFromMemory(const std::vector<uint8_t>& bytes, const std::string& sourceName,
		std::string* outError)
	{
		const auto fail = [&](const std::string& message)
		{
			if (outError) *outError = message + (sourceName.empty() ? std::string() : (" (" + sourceName + ")"));
			m_Impl->State = ChunkState::Unloaded;
			return false;
		};

		if (bytes.size() < sizeof(ChunkHeader))
			return fail("Chunk payload is smaller than its header");

		m_Impl->State = ChunkState::IO_Loading;

		std::memcpy(&m_Impl->Header, bytes.data(), sizeof(ChunkHeader));
		if (m_Impl->Header.Magic != ChunkMagic)
			return fail("Invalid chunk magic");
		if (m_Impl->Header.Version != ChunkVersion)
			return fail("Unsupported chunk version " + std::to_string(m_Impl->Header.Version));

		m_Impl->Bounds.Min = m_Impl->Header.BoundsMin;
		m_Impl->Bounds.Max = m_Impl->Header.BoundsMax;

		const auto readRange = [&](uint64_t offset, uint64_t length, const char* what,
			std::vector<uint8_t>* out) -> bool
		{
			if (length == 0)
				return true;
			if (offset > bytes.size() || length > bytes.size() - offset)
			{
				fail(std::string("Chunk ") + what + " is out of bounds");
				return false;
			}
			out->assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
				bytes.begin() + static_cast<std::ptrdiff_t>(offset + length));
			return true;
		};

		m_Impl->RecordCount = m_Impl->Header.StaticEntityCount;
		m_Impl->Records.reset();
		if (m_Impl->RecordCount > 0)
		{
			std::vector<uint8_t> recordBytes;
			if (!readRange(m_Impl->Header.BlobOffset,
					m_Impl->RecordCount * sizeof(StaticEntityRecord), "record table", &recordBytes))
				return false;
			m_Impl->Records = std::make_unique<StaticEntityRecord[]>(m_Impl->RecordCount);
			std::memcpy(m_Impl->Records.get(), recordBytes.data(), recordBytes.size());
		}

		m_Impl->DocumentYaml.assign(m_Impl->RecordCount, std::string());
		if (m_Impl->Header.DocumentSize > 0 && m_Impl->RecordCount > 0)
		{
			const auto& header = m_Impl->Header;
			const auto tableSize = m_Impl->RecordCount * sizeof(ChunkDocumentEntry);
			if (header.DocumentOffset > bytes.size() || header.DocumentSize > bytes.size() - header.DocumentOffset ||
				tableSize > header.DocumentSize)
				return fail("Invalid chunk document section");
			const auto sectionEnd = header.DocumentOffset + header.DocumentSize;
			std::vector<uint8_t> tableBytes;
			if (!readRange(m_Impl->Header.DocumentOffset,
					m_Impl->RecordCount * sizeof(ChunkDocumentEntry), "document table", &tableBytes))
				return false;

			std::vector<ChunkDocumentEntry> documents(m_Impl->RecordCount);
			std::memcpy(documents.data(), tableBytes.data(), tableBytes.size());

			for (size_t r = 0; r < documents.size(); ++r)
			{
				const ChunkDocumentEntry& entry = documents[r];
				if (entry.EntityUUID != m_Impl->Records[r].EntityUUID)
					return fail("Chunk entity and document IDs differ");
				if (entry.Size == 0)
					continue;
				if (entry.Offset < header.DocumentOffset + tableSize || entry.Offset > sectionEnd ||
					entry.Size > sectionEnd - entry.Offset)
					return fail("Chunk entity document is outside its section");
				std::vector<uint8_t> textBytes;
				if (!readRange(entry.Offset, entry.Size, "entity document", &textBytes))
					return false;
				m_Impl->DocumentYaml[r].assign(textBytes.begin(), textBytes.end());
			}
		}

		m_Impl->State = ChunkState::MemoryReady;
		return true;
	}

	uint64_t StreamableChunk::GetChunkID() const { return m_Impl->Header.ChunkID; }
	SubspaceID StreamableChunk::GetSubspaceID() const { return m_Impl->Header.SubspaceID; }
	const ChunkBounds& StreamableChunk::GetBounds() const { return m_Impl->Bounds; }
	ChunkState StreamableChunk::GetState() const { return m_Impl->State; }
	void StreamableChunk::SetState(ChunkState state) { m_Impl->State = state; }

	void StreamableChunk::OnActivate(Scene& targetScene)
	{
		OnActivateWithDelta(targetScene, nullptr);
	}

	void StreamableChunk::OnActivateWithDelta(Scene& targetScene, const DeltaStateRegistry* deltaState)
	{
		if (m_Impl->ActiveScene || m_Impl->State != ChunkState::MemoryReady) return;
		m_Impl->ActiveScene = &targetScene;
		m_Impl->State = ChunkState::Registering;

		m_Impl->SpawnedEntities.clear();
		m_Impl->SpawnedEntities.reserve(m_Impl->RecordCount);

		std::vector<uint8_t> skip(m_Impl->RecordCount, 0);
		for (size_t i = 0; i < m_Impl->RecordCount; ++i)
			if (deltaState && deltaState->IsDestroyed(m_Impl->Records[i].EntityUUID))
				skip[i] = 1;

		bool hasDocuments = false;
		for (const std::string& text : m_Impl->DocumentYaml)
			if (!text.empty())
			{
				hasDocuments = true;
				break;
			}

		if (hasDocuments)
		{
			auto& registry = targetScene.GetRegistry();
			std::unordered_set<entt::entity> before;
			std::unordered_set<uint64_t> existing;
			std::vector<std::string> sparse;
			bool snapshot = false;
			const auto collectStaged = [&]()
			{
				if (!snapshot) return;
				for (const auto handle : registry.view<UUIDComponent>())
					if (!before.count(handle)) m_Impl->SpawnedEntities.emplace_back(&targetScene, handle);
				snapshot = false;
			};
			try
			{
				// A template can gain new descendants after an instance was saved.
				// Track all handles created by staging, including those absent from
				// the old local-ID map. Never assume ownership of a resident root.
				for (size_t i = 0; i < m_Impl->DocumentYaml.size(); ++i)
				{
					const auto& doc = m_Impl->DocumentYaml[i];
					Gameplay::PendingPrefabInstanceRecord block;
					if (skip[i] || !SceneSerializer::ReadPrefabBlock(doc, &block) ||
						(block.EntityMapping.empty() && block.EntityUuids.empty())) continue;
					if (!snapshot)
					{
						for (const auto handle : registry.view<UUIDComponent>())
						{
							before.insert(handle);
							existing.insert(static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID));
						}
						snapshot = true;
					}
					skip[i] = 1;
					if (existing.count(block.RootUuid)) continue;
					if (block.RootUuid != m_Impl->Records[i].EntityUUID)
						throw std::runtime_error("Sparse prefab root differs from chunk record");
					for (const auto& pair : block.EntityMapping)
						if (existing.count(pair.second)) throw std::runtime_error("Prefab child UUID already loaded");
					for (const auto uuid : block.EntityUuids)
						if (existing.count(uuid)) throw std::runtime_error("Prefab child UUID already loaded");
					std::string error;
					if (!Gameplay::StagePrefabDocument(targetScene, doc, {}, &error)) throw std::runtime_error(error);
					sparse.push_back(doc);
				}
				collectStaged();
				std::string error;
				if (!sparse.empty() && SceneSerializer::MergeEntityDocuments(targetScene, sparse, true, &error) != sparse.size())
					throw std::runtime_error("Failed to merge staged prefab: " + error);
				SceneSerializer::AppendEntityDocuments(targetScene, m_Impl->DocumentYaml, &skip,
					&m_Impl->SpawnedEntities, &error);
				if (!error.empty()) throw std::runtime_error(error);
				if (deltaState && !sparse.empty())
				{
					auto& owned = m_Impl->SpawnedEntities;
					owned.erase(std::remove_if(owned.begin(), owned.end(), [&](Entity entity)
					{
						if (!deltaState->IsDestroyed(static_cast<uint64_t>(entity.GetComponent<UUIDComponent>().ID))) return false;
						Entity::DestroyEntity(&targetScene, entity);
						return true;
					}), owned.end());
				}
				SceneSerializer::FinalizeEntityImport(targetScene);
			}
			catch (const std::exception& exception)
			{
				collectStaged();
				m_Impl->Release();
				WLD_CORE_ERROR("Chunk {0} could not activate: {1}", m_Impl->Header.ChunkID, exception.what());
				return;
			}
		}
		else
		{
			for (size_t i = 0; i < m_Impl->RecordCount; ++i)
			{
				const auto& rec = m_Impl->Records[i];
				if (skip[i] != 0)
					continue;

				const std::string name = rec.Name[0] != '\0' ? rec.Name : "StaticEntity";
				Entity ent = Entity::CreateEntity(&targetScene, name, UUID(rec.EntityUUID));
				if (ent.IsValid())
				{
					ent.AddComponent<TransformComponent>(
						rec.Position,
						glm::radians(rec.RotationEuler),
						glm::vec3(rec.ScaleX, rec.ScaleY, rec.ScaleZ)
					);
					m_Impl->SpawnedEntities.push_back(ent);
				}
			}
		}

		m_Impl->State = ChunkState::Active;
	}

	void StreamableChunk::OnDeactivate(Scene& targetScene)
	{
		if (m_Impl->ActiveScene != &targetScene) return;
		m_Impl->State = ChunkState::Unregistering;
		m_Impl->Release();
	}

	const ChunkHeader& StreamableChunk::GetHeader() const { return m_Impl->Header; }
	size_t StreamableChunk::GetRecordCount() const { return m_Impl->RecordCount; }
	const StaticEntityRecord* StreamableChunk::GetRecords() const { return m_Impl->Records.get(); }
	size_t StreamableChunk::GetSpawnedCount() const { return m_Impl->SpawnedEntities.size(); }

	bool StreamableChunk::HasComponentPayload() const
	{
		for (const std::string& text : m_Impl->DocumentYaml)
			if (!text.empty())
				return true;
		return false;
	}

	size_t StreamableChunk::GetDocumentCount() const
	{
		size_t count = 0;
		for (const std::string& text : m_Impl->DocumentYaml)
			if (!text.empty())
				++count;
		return count;
	}
}
