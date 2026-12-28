#include "wldpch.h"
#include "World/Gameplay/Framework/EventBus.h"

#include <algorithm>
#include <cstring>

namespace World::Gameplay
{
	namespace
	{
		// EventBus lives in GameApp, also used across the Game DLL boundary.
		// Keep the public event and bus layouts unchanged. Each dispatch frame owns
		// its cancellation list so a new level may enqueue the same event type.
		struct DeferredBatch
		{
			static thread_local DeferredBatch* Current;
			EventBus* Bus;
			DeferredBatch* Parent;
			std::vector<uint32_t> Cancelled;
			bool AllCancelled = false;

			explicit DeferredBatch(EventBus* bus) : Bus(bus), Parent(Current) { Current = this; }
			~DeferredBatch() { Current = Parent; }
			bool IsCancelled(uint32_t typeId) const
			{
				return AllCancelled || std::find(Cancelled.begin(), Cancelled.end(), typeId) != Cancelled.end();
			}
		};
		thread_local DeferredBatch* DeferredBatch::Current = nullptr;
	}

	void EventBus::CancelPending(uint32_t typeId)
	{
		m_Pending.erase(std::remove_if(m_Pending.begin(), m_Pending.end(),
			[typeId](const EventValue& event) { return event.TypeId == typeId; }), m_Pending.end());
		for (auto* frame = DeferredBatch::Current; frame; frame = frame->Parent)
			if (frame->Bus == this && !frame->IsCancelled(typeId))
				frame->Cancelled.push_back(typeId);
	}

	EventBus::Subscription EventBus::SubscribeRaw(uint32_t typeId, Handler handler)
	{
		Entry entry;
		entry.Id = m_NextId++;
		entry.TypeId = typeId;
		entry.Callback = std::move(handler);
		m_Entries.push_back(std::move(entry));
		return { m_Entries.back().Id };
	}

	void EventBus::Unsubscribe(Subscription subscription)
	{
		if (!subscription.IsValid())
			return;
		for (Entry& entry : m_Entries)
		{
			if (entry.Id != subscription.Id)
				continue;
			entry.Removed = true;
			if (!m_Dispatching)
				m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
					[](const Entry& e) { return e.Removed; }), m_Entries.end());
			return;
		}
	}

	void EventBus::EmitRaw(uint32_t typeId, const void* data, size_t size, uint64_t source)
	{
		EventValue value;
		value.TypeId = typeId;
		value.Source = source;
		if (data && size > 0)
			value.Payload.assign(static_cast<const uint8_t*>(data),
				static_cast<const uint8_t*>(data) + size);

		m_Emitted++;
		const DispatchGuard guard(*this);
		const size_t count = m_Entries.size();
		for (size_t i = 0; i < count && i < m_Entries.size(); ++i)
		{
			Entry& entry = m_Entries[i];
			if (entry.Removed || entry.TypeId != typeId || !entry.Callback)
				continue;
			const Handler callback = entry.Callback;
			InvokeHandlerGuarded(callback, value);
		}
		if (!m_Dispatching)
			m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
				[](const Entry& e) { return e.Removed; }), m_Entries.end());
	}

	void EventBus::EmitDeferredRaw(uint32_t typeId, const void* data, size_t size, uint64_t source)
	{
		EventValue value;
		value.TypeId = typeId;
		value.Source = source;
		if (data && size > 0)
			value.Payload.assign(static_cast<const uint8_t*>(data),
				static_cast<const uint8_t*>(data) + size);
		m_Pending.push_back(std::move(value));
	}

	uint32_t EventBus::DispatchPending()
	{
		if (m_Pending.empty())
			return 0;

		std::vector<EventValue> batch;
		batch.swap(m_Pending);

		DeferredBatch frame(this);
		uint32_t dispatched = 0;
		const DispatchGuard guard(*this);
		for (const EventValue& value : batch)
		{
			if (frame.IsCancelled(value.TypeId))
				continue;
			++dispatched;
			m_Emitted++;
			const size_t count = m_Entries.size();
			for (size_t i = 0; i < count && i < m_Entries.size(); ++i)
			{
				if (frame.IsCancelled(value.TypeId))
					break;
				Entry& entry = m_Entries[i];
				if (entry.Removed || entry.TypeId != value.TypeId || !entry.Callback)
					continue;
				const Handler callback = entry.Callback;
				InvokeHandlerGuarded(callback, value);
			}
		}
		if (!m_Dispatching)
			m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
				[](const Entry& e) { return e.Removed; }), m_Entries.end());
		return dispatched;
	}

	void EventBus::InvokeHandlerGuarded(const Handler& handler, const EventValue& value)
	{
		try
		{
			handler(value);
		}
		catch (const std::exception& error)
		{
			++m_HandlerErrors;
			m_LastHandlerError = error.what();
			if (Log::GetCoreLogger())
				WLD_CORE_ERROR("[EventBus] handler threw (typeId={0}): {1}", value.TypeId, error.what());
		}
		catch (...)
		{
			++m_HandlerErrors;
			m_LastHandlerError = "unknown exception";
			if (Log::GetCoreLogger())
				WLD_CORE_ERROR("[EventBus] handler threw an unknown exception (typeId={0})", value.TypeId);
		}
	}

	size_t EventBus::GetSubscriberCount(uint32_t typeId) const
	{
		return static_cast<size_t>(std::count_if(m_Entries.begin(), m_Entries.end(),
			[typeId](const Entry& entry) { return !entry.Removed && entry.TypeId == typeId; }));
	}

	void EventBus::Clear()
	{
		for (auto* frame = DeferredBatch::Current; frame; frame = frame->Parent)
			if (frame->Bus == this)
				frame->AllCancelled = true;
		m_Entries.clear();
		m_Pending.clear();
		m_Dispatching = false;
	}

	// ---- TimerService ----

	TimerService::Handle TimerService::After(double seconds, Callback callback)
	{
		Entry entry;
		entry.Id = m_NextId++;
		entry.Interval = std::max(0.0, seconds);
		entry.Remaining = entry.Interval;
		entry.RemainingRepeats = 1;
		entry.Callback = std::move(callback);
		m_Entries.push_back(std::move(entry));
		return { m_Entries.back().Id };
	}

	TimerService::Handle TimerService::Every(double seconds, Callback callback, uint32_t count)
	{
		Entry entry;
		entry.Id = m_NextId++;
		entry.Interval = std::max(0.0, seconds);
		entry.Remaining = entry.Interval;
		entry.RemainingRepeats = count;
		entry.Callback = std::move(callback);
		m_Entries.push_back(std::move(entry));
		return { m_Entries.back().Id };
	}

	void TimerService::Cancel(Handle handle)
	{
		if (!handle.IsValid())
			return;
		for (Entry& entry : m_Entries)
			if (entry.Id == handle.Id)
			{
				entry.Cancelled = true;
				return;
			}
	}

	uint32_t TimerService::Advance(double fixedStepSeconds)
	{
		if (fixedStepSeconds <= 0.0)
			return 0;
		constexpr double kFireTolerance = 1e-9;
		if (m_Advancing)
		{
			if (Log::GetCoreLogger())
				WLD_CORE_WARN("[TimerService] Advance ignored: callbacks must not advance timers recursively");
			return 0;
		}
		struct AdvanceGuard
		{
			bool& Flag;
			explicit AdvanceGuard(bool& flag) : Flag(flag) { Flag = true; }
			~AdvanceGuard() { Flag = false; }
			AdvanceGuard(const AdvanceGuard&) = delete;
			AdvanceGuard& operator=(const AdvanceGuard&) = delete;
		} advanceGuard(m_Advancing);

		uint32_t fired = 0;
		std::vector<uint64_t> due;
		due.reserve(m_Entries.size());
		for (Entry& entry : m_Entries)
		{
			if (entry.Cancelled)
				continue;
			entry.Remaining -= fixedStepSeconds;
			if (!entry.Callback)
				continue;
			if (entry.Interval > 0.0 && entry.Remaining > kFireTolerance)
				continue;
			due.push_back(entry.Id);
		}

		const auto findEntry = [this](uint64_t id) -> Entry*
		{
			for (Entry& entry : m_Entries)
				if (entry.Id == id)
					return &entry;
			return nullptr;
		};
		for (const uint64_t id : due)
		{
			Entry* entry = findEntry(id);
			if (!entry || entry->Cancelled || !entry->Callback)
				continue;
			const Callback callback = entry->Callback;
			++m_Fired;
			++fired;
			try
			{
				callback();
			}
			catch (const std::exception& error)
			{
				++m_CallbackErrors;
				m_LastCallbackError = error.what();
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("[TimerService] timer callback threw: {0}", error.what());
			}
			catch (...)
			{
				++m_CallbackErrors;
				m_LastCallbackError = "unknown exception";
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("[TimerService] timer callback threw an unknown exception");
			}

			entry = findEntry(id);
			if (!entry || entry->Cancelled)
				continue;
			if (entry->RemainingRepeats > 0)
			{
				entry->RemainingRepeats--;
				if (entry->RemainingRepeats == 0)
				{
					entry->Cancelled = true;
					continue;
				}
			}
			entry->Remaining += entry->Interval;
			if (entry->Remaining <= -entry->Interval)
				entry->Remaining = entry->Interval;
		}

		m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
			[](const Entry& entry) { return entry.Cancelled; }), m_Entries.end());
		return fired;
	}

	size_t TimerService::GetActiveCount() const
	{
		return static_cast<size_t>(std::count_if(m_Entries.begin(), m_Entries.end(),
			[](const Entry& entry) { return !entry.Cancelled; }));
	}

	void TimerService::Clear()
	{
		m_Entries.clear();
	}
}
