#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Scene.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace World::Level
{
	class WLD_API DeltaStateRegistry
	{
	public:
		DeltaStateRegistry();
		~DeltaStateRegistry();

		void MarkDestroyed(uint64_t entityUuid);
		bool IsDestroyed(uint64_t entityUuid) const;

		void SetProperty(uint64_t entityUuid, const std::string& key, const std::string& val);
		std::string GetProperty(uint64_t entityUuid, const std::string& key, const std::string& fallback = "") const;
		bool HasProperty(uint64_t entityUuid, const std::string& key) const;

		void Clear();
		size_t DestroyedCount() const;
		size_t PropertyCount() const;

		bool SaveToFile(const std::string& filepath) const;
		bool LoadFromFile(const std::string& filepath);

		const std::unordered_set<uint64_t>& GetDestroyedEntities() const;
		const std::unordered_map<uint64_t, std::unordered_map<std::string, std::string>>& GetPropertyOverrides() const;

		static void ApplyDeltaState(Scene& scene, const DeltaStateRegistry& delta);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
