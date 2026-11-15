#pragma once

// =============================================================================
//
//
// =============================================================================

#include <cstdint>
#include <type_traits>

namespace World::Profiling
{
	inline constexpr uint32_t kSchemaVersion = 2;

	inline constexpr uint32_t kInvalidFrameIndex = 0xFFFFFFFFu;
	inline constexpr uint16_t kInvalidThreadSlot = 0xFFFFu;

	enum class TraceEventType : uint8_t
	{
		FrameBegin = 0,
		FrameEnd,
		ScopeBegin,
		ScopeEnd,
		Counter,
	};

	const char* TraceEventTypeName(TraceEventType type);

	struct TraceEvent
	{
		uint64_t Timestamp = 0;
		int64_t Value = 0;
		const char* Name = nullptr;
		uint32_t FrameIndex = 0;
		uint16_t ThreadSlot = 0;
		uint16_t Depth = 0;
		TraceEventType Type = TraceEventType::FrameBegin;
		uint8_t Reserved[7] = {};
	};

	static_assert(std::is_trivially_copyable_v<TraceEvent>,
		"TraceEvent 必须可平凡拷贝:导出走 memcpy,且不得在热路径持有堆资源");
	static_assert(sizeof(TraceEvent) == 40,
		"TraceEvent 尺寸变化会放大内存与带宽(每百万事件 8B = 8MB);变更需同步更新 schema 文档");

	struct TraceMeta
	{
		const char* Key = nullptr;
		const char* Value = nullptr;
	};
}
