#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"

#include <entt.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace World::Gameplay
{
	enum class SystemPhase : uint8_t
	{
		PreFixed = 0,
		Fixed,
		Update,
		Late,
		PreRender,
		Count,
	};

	WLD_API const char* SystemPhaseName(SystemPhase phase);

	struct SystemDesc
	{
		std::string Name;
		SystemPhase Phase = SystemPhase::Update;
		bool ParallelSafe = false;
		std::vector<std::string> After;
		float Interval = 0.0f;
		std::function<bool()> Condition;
		std::string Owner = "Builtin";
		bool Enabled = true;
		std::vector<entt::id_type> Reads;
		std::vector<entt::id_type> Writes;
		bool AccessDeclared = false;
	};

	struct SystemTiming
	{
		std::string Name;
		SystemPhase Phase = SystemPhase::Update;
		bool ParallelSafe = false;
		double Milliseconds = 0.0;
		std::string Owner = "Builtin";
		bool Enabled = true;
	};

	class WLD_API SystemRegistry
	{
	public:
		using UpdateFn = std::function<void(Timestep)>;

		bool Register(const SystemDesc& desc, UpdateFn update);
		bool Unregister(const std::string& name);
		void Clear();

		size_t GetSystemCount() const { return m_Systems.size(); }
		bool HasSystem(const std::string& name) const;

		uint32_t RunPhase(SystemPhase phase, Timestep dt);

		bool SetEnabled(const std::string& name, bool enabled);
		bool IsEnabled(const std::string& name) const;
		bool SetOwner(const std::string& name, std::string owner);

		const std::vector<SystemTiming>& GetLastTimings() const { return m_Timings; }
		uint64_t GetRunCount() const { return m_RunCount; }
		const std::string& GetLastError() const { return m_LastError; }

	private:
		struct Entry
		{
			SystemDesc Desc;
			UpdateFn Update;
			size_t Order = 0;
			float Accumulator = 0.0f;
			const char* TraceName = nullptr;
		};

		std::vector<Entry> m_Systems;
		std::vector<Entry*> m_ScratchPhaseEntries;
		std::vector<Entry*> m_ScratchTimingOrder;
		std::vector<std::vector<Entry*>> m_BatchPool;
		size_t m_BatchCount = 0;
		std::unordered_map<Entry*, double> m_ScratchDurations;
		std::vector<double> m_ScratchBatchDurations;

		std::deque<std::string> m_NameStorage;

		std::vector<Entry*>& NextBatch();

		std::vector<SystemTiming> m_Timings;
		std::string m_LastError;
		uint64_t m_RunCount = 0;
		size_t m_NextOrder = 0;
	};
}
