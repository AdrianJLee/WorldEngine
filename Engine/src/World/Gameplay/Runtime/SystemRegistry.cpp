#include "wldpch.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"
#include "World/Profiling/ProfilingMacros.h"

#include "World/Core/Log.h"
#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace World::Gameplay
{
	namespace
	{
		constexpr size_t kPhaseCount = static_cast<size_t>(SystemPhase::Count);

		bool ContainsId(const std::vector<entt::id_type>& ids, entt::id_type id)
		{
			return std::find(ids.begin(), ids.end(), id) != ids.end();
		}

		bool ParallelCompatible(const SystemDesc& a, const SystemDesc& b)
		{
			if (!a.ParallelSafe || !b.ParallelSafe)
				return false;
			if (!a.AccessDeclared || !b.AccessDeclared)
				return true;

			for (entt::id_type write : a.Writes)
				if (ContainsId(b.Writes, write) || ContainsId(b.Reads, write))
					return false;
			for (entt::id_type read : a.Reads)
				if (ContainsId(b.Writes, read))
					return false;
			return true;
		}
	}

	const char* SystemPhaseName(SystemPhase phase)
	{
		switch (phase)
		{
		case SystemPhase::PreFixed:  return "PreFixed";
		case SystemPhase::Fixed:     return "Fixed";
		case SystemPhase::Update:    return "Update";
		case SystemPhase::Late:      return "Late";
		case SystemPhase::PreRender: return "PreRender";
		default:                     return "Unknown";
		}
	}

	bool SystemRegistry::HasSystem(const std::string& name) const
	{
		return std::any_of(m_Systems.begin(), m_Systems.end(),
			[&name](const Entry& entry) { return entry.Desc.Name == name; });
	}

	bool SystemRegistry::SetEnabled(const std::string& name, bool enabled)
	{
		for (Entry& entry : m_Systems)
		{
			if (entry.Desc.Name != name)
				continue;
			entry.Desc.Enabled = enabled;
			return true;
		}
		return false;
	}

	bool SystemRegistry::IsEnabled(const std::string& name) const
	{
		for (const Entry& entry : m_Systems)
			if (entry.Desc.Name == name)
				return entry.Desc.Enabled;
		return false;
	}

	bool SystemRegistry::SetOwner(const std::string& name, std::string owner)
	{
		for (Entry& entry : m_Systems)
		{
			if (entry.Desc.Name != name)
				continue;
			entry.Desc.Owner = std::move(owner);
			return true;
		}
		return false;
	}

	bool SystemRegistry::Register(const SystemDesc& desc, UpdateFn update)
	{
		m_LastError.clear();
		if (desc.Name.empty() || !update)
		{
			m_LastError = "system requires a name and an update function";
			return false;
		}
		if (static_cast<size_t>(desc.Phase) >= kPhaseCount)
		{
			m_LastError = "invalid phase for system '" + desc.Name + "'";
			return false;
		}
		if (HasSystem(desc.Name))
		{
			m_LastError = "system '" + desc.Name + "' is already registered";
			return false;
		}
		if (std::find(desc.After.begin(), desc.After.end(), desc.Name) != desc.After.end())
		{
			m_LastError = "system '" + desc.Name + "' cannot depend on itself";
			return false;
		}

		Entry entry;
		entry.Desc = desc;
		entry.Update = std::move(update);
		entry.Order = m_NextOrder++;
		m_NameStorage.push_back(desc.Name);
		entry.TraceName = m_NameStorage.back().c_str();
		m_Systems.push_back(std::move(entry));
		return true;
	}

	bool SystemRegistry::Unregister(const std::string& name)
	{
		const auto it = std::find_if(m_Systems.begin(), m_Systems.end(),
			[&name](const Entry& entry) { return entry.Desc.Name == name; });
		if (it == m_Systems.end())
			return false;
		for (const Entry& entry : m_Systems)
			for (const std::string& after : entry.Desc.After)
				if (after == name)
				{
					m_LastError = "system '" + entry.Desc.Name + "' still depends on '" + name + "'";
					return false;
				}
		m_Systems.erase(it);
		return true;
	}

	void SystemRegistry::Clear()
	{
		m_Systems.clear();
		m_Timings.clear();
		m_NameStorage.clear();
		m_ScratchPhaseEntries.clear();
		m_ScratchTimingOrder.clear();
		m_ScratchDurations.clear();
		m_ScratchBatchDurations.clear();
		m_BatchPool.clear();
		m_BatchCount = 0;
		m_NextOrder = 0;
		m_LastError.clear();
	}

	std::vector<SystemRegistry::Entry*>& SystemRegistry::NextBatch()
	{
		if (m_BatchCount == m_BatchPool.size())
			m_BatchPool.emplace_back();
		std::vector<Entry*>& batch = m_BatchPool[m_BatchCount++];
		batch.clear();
		return batch;
	}

	uint32_t SystemRegistry::RunPhase(SystemPhase phase, Timestep dt)
	{
		m_Timings.clear();
		m_LastError.clear();

		std::vector<Entry*>& phaseEntries = m_ScratchPhaseEntries;
		phaseEntries.clear();
		for (Entry& entry : m_Systems)
			if (entry.Desc.Phase == phase)
				phaseEntries.push_back(&entry);
		std::sort(phaseEntries.begin(), phaseEntries.end(),
			[](const Entry* a, const Entry* b) { return a->Order < b->Order; });

		for (size_t i = 0; i < phaseEntries.size(); ++i)
			for (size_t j = i + 1; j < phaseEntries.size(); ++j)
			{
				const auto& after = phaseEntries[i]->Desc.After;
				if (std::find(after.begin(), after.end(), phaseEntries[j]->Desc.Name) != after.end())
					std::swap(phaseEntries[i], phaseEntries[j]);
			}

		std::vector<Entry*>& timingOrder = m_ScratchTimingOrder;
		timingOrder.clear();
		m_BatchCount = 0;
		for (Entry* entry : phaseEntries)
		{
			if (!entry->Desc.Enabled)
			{
				timingOrder.push_back(entry);
				continue;
			}
			if (!entry->Update)
				continue;

			if (entry->Desc.Condition && !entry->Desc.Condition())
				continue;

			bool dependenciesSatisfied = true;
			for (const std::string& dependency : entry->Desc.After)
			{
				if (!HasSystem(dependency))
				{
					m_LastError = "system '" + entry->Desc.Name + "' skipped: missing dependency '" + dependency + "'";
					WLD_CORE_WARN("[systems] {0}", m_LastError);
					dependenciesSatisfied = false;
					break;
				}
			}
			if (!dependenciesSatisfied)
				continue;

			if (entry->Desc.Interval > 0.0f)
			{
				entry->Accumulator += dt.GetSeconds();
				if (entry->Accumulator + 1e-4f < entry->Desc.Interval)
					continue;
			}

			if (m_BatchCount == 0)
			{
				NextBatch();
			}
			else
			{
				const std::vector<Entry*>& current = m_BatchPool[m_BatchCount - 1];
				const bool compatible = std::all_of(current.begin(), current.end(),
					[entry](const Entry* member) { return ParallelCompatible(member->Desc, entry->Desc); });
				if (!compatible)
					NextBatch();
			}
			m_BatchPool[m_BatchCount - 1].push_back(entry);
			timingOrder.push_back(entry);
		}

		std::unordered_map<Entry*, double>& durations = m_ScratchDurations;
		durations.clear();
		uint32_t executed = 0;
		for (size_t batchIndex = 0; batchIndex < m_BatchCount; ++batchIndex)
		{
			std::vector<Entry*>& batch = m_BatchPool[batchIndex];
			if (batch.size() >= 2 && JobSystem::IsRunning())
			{
				struct Payload
				{
					Entry* Target;
					Timestep Dt;
					double* Out;
				};

				std::vector<double>& batchDurations = m_ScratchBatchDurations;
				batchDurations.resize(batch.size());
				std::fill(batchDurations.begin(), batchDurations.end(), 0.0);

				JobCounter counter;
				for (size_t i = 0; i < batch.size(); ++i)
				{
					Entry* entry = batch[i];
					const float stepDt = (entry->Desc.Interval > 0.0f) ? entry->Accumulator : dt.GetSeconds();
					JobDecl job;
					job.Emplace(Payload { entry, Timestep(stepDt), &batchDurations[i] });
					job.Entry = [](void* data)
					{
						auto* payload = static_cast<Payload*>(data);
						WLD_TRACE_SCOPE(payload->Target->TraceName);
						const auto begin = std::chrono::steady_clock::now();
						payload->Target->Update(payload->Dt);
						const auto end = std::chrono::steady_clock::now();
						*payload->Out = std::chrono::duration<double, std::milli>(end - begin).count();
					};
					job.Counter = &counter;
					JobSystem::Kick(std::move(job));
				}
				JobSystem::Wait(&counter);

				for (size_t i = 0; i < batch.size(); ++i)
				{
					Entry* entry = batch[i];
					if (entry->Desc.Interval > 0.0f)
						entry->Accumulator = std::max(0.0f, entry->Accumulator - entry->Desc.Interval);
					durations[entry] = batchDurations[i];
					executed++;
				}
			}
			else
			{
				for (Entry* entry : batch)
				{
					WLD_TRACE_SCOPE(entry->TraceName);
					const float stepDt = (entry->Desc.Interval > 0.0f) ? entry->Accumulator : dt.GetSeconds();
					const auto begin = std::chrono::steady_clock::now();
					entry->Update(Timestep(stepDt));
					const auto end = std::chrono::steady_clock::now();
					if (entry->Desc.Interval > 0.0f)
						entry->Accumulator = std::max(0.0f, entry->Accumulator - entry->Desc.Interval);
					durations[entry] = std::chrono::duration<double, std::milli>(end - begin).count();
					executed++;
				}
			}
		}

		m_Timings.resize(timingOrder.size());
		for (size_t i = 0; i < timingOrder.size(); ++i)
		{
			Entry* entry = timingOrder[i];
			const auto it = durations.find(entry);
			SystemTiming& timing = m_Timings[i];
			timing.Name = entry->Desc.Name;
			timing.Phase = phase;
			timing.ParallelSafe = entry->Desc.ParallelSafe;
			timing.Milliseconds = it == durations.end() ? 0.0 : it->second;
			timing.Owner = entry->Desc.Owner;
			timing.Enabled = entry->Desc.Enabled;
		}

		if (executed > 0)
			++m_RunCount;
		WLD_TRACE_COUNTER("systems.executed", executed);
		return executed;
	}
}