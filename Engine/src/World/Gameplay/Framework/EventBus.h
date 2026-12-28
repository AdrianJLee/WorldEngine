#pragma once

#include "World/Core/Export.h"

#include <entt.hpp>

#include <cstring>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace World::Gameplay
{
	struct EventValue
	{
		uint32_t TypeId = 0;
		std::vector<uint8_t> Payload;
		uint64_t Source = 0;
	};

	class WLD_API EventBus
	{
	public:
		using Handler = std::function<void(const EventValue&)>;

		struct Subscription
		{
			uint64_t Id = 0;
			bool IsValid() const { return Id != 0; }
		};

		template <typename T>
		static uint32_t TypeIdOf() { return static_cast<uint32_t>(entt::type_hash<T>::value()); }

		template <typename T>
		Subscription Subscribe(std::function<void(const T&)> handler)
		{
			const uint32_t typeId = TypeIdOf<T>();
			return SubscribeRaw(typeId, [fn = std::move(handler)](const EventValue& value)
			{
				if (value.Payload.size() != sizeof(T))
					return;
				T typed;
				std::memcpy(&typed, value.Payload.data(), sizeof(T));
				fn(typed);
			});
		}

		template <typename T>
		void Emit(const T& event, uint64_t source = 0)
		{
			EmitRaw(TypeIdOf<T>(), &event, sizeof(T), source);
		}

		template <typename T>
		void EmitDeferred(const T& event, uint64_t source = 0)
		{
			EmitDeferredRaw(TypeIdOf<T>(), &event, sizeof(T), source);
		}

		Subscription SubscribeRaw(uint32_t typeId, Handler handler);
		void Unsubscribe(Subscription subscription);

		void EmitRaw(uint32_t typeId, const void* data, size_t size, uint64_t source = 0);
		void EmitDeferredRaw(uint32_t typeId, const void* data, size_t size, uint64_t source = 0);
		uint32_t DispatchPending();
		// Also invalidates work already detached into a reentrant dispatch batch.
		void CancelPending(uint32_t typeId);

		uint64_t GetHandlerErrorCount() const { return m_HandlerErrors; }
		const std::string& GetLastHandlerError() const { return m_LastHandlerError; }

		size_t GetSubscriberCount(uint32_t typeId) const;
		size_t GetPendingCount() const { return m_Pending.size(); }
		uint64_t GetEmittedCount() const { return m_Emitted; }
		void Clear();

	private:
		struct Entry
		{
			uint64_t Id = 0;
			uint32_t TypeId = 0;
			bool Removed = false;
			Handler Callback;
		};

		class DispatchGuard
		{
		public:
			explicit DispatchGuard(EventBus& bus) : m_Bus(&bus), m_Previous(bus.m_Dispatching) { bus.m_Dispatching = true; }
			~DispatchGuard() { m_Bus->m_Dispatching = m_Previous; }
			DispatchGuard(const DispatchGuard&) = delete;
			DispatchGuard& operator=(const DispatchGuard&) = delete;
		private:
			EventBus* m_Bus = nullptr;
			bool m_Previous = false;
		};

		void InvokeHandlerGuarded(const Handler& handler, const EventValue& value);

		std::vector<Entry> m_Entries;
		std::vector<EventValue> m_Pending;
		uint64_t m_NextId = 1;
		uint64_t m_Emitted = 0;
		uint64_t m_HandlerErrors = 0;
		std::string m_LastHandlerError;
		bool m_Dispatching = false;
	};

	class WLD_API TimerService
	{
	public:
		struct Handle
		{
			uint64_t Id = 0;
			bool IsValid() const { return Id != 0; }
		};

		using Callback = std::function<void()>;

		Handle After(double seconds, Callback callback);
		Handle Every(double seconds, Callback callback, uint32_t count = 0);
		void Cancel(Handle handle);
		uint32_t Advance(double fixedStepSeconds);

		size_t GetActiveCount() const;
		uint64_t GetFiredCount() const { return m_Fired; }
		uint64_t GetCallbackErrorCount() const { return m_CallbackErrors; }
		const std::string& GetLastCallbackError() const { return m_LastCallbackError; }
		void Clear();

	private:
		struct Entry
		{
			uint64_t Id = 0;
			double Interval = 0.0;
			double Remaining = 0.0;
			uint32_t RemainingRepeats = 0;
			bool Cancelled = false;
			Callback Callback;
		};

		std::vector<Entry> m_Entries;
		uint64_t m_NextId = 1;
		uint64_t m_Fired = 0;
		uint64_t m_CallbackErrors = 0;
		std::string m_LastCallbackError;
		bool m_Advancing = false;
	};
}
