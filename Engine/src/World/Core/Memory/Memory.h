#pragma once

namespace World
{
	#pragma region Common

	typedef void (*DestructorFunc)(void*);
	struct DestructorNode
	{
		DestructorFunc Callback = nullptr;
		void* Object = nullptr;
		DestructorNode* Next = nullptr;
	};

	#pragma endregion


	#pragma region Tracker

	enum class AllocatorType
	{
		Unknown = 0,
		Linear,
		Stack,
		Pool,
		DualTrack
	};

	struct AllocatorStats
	{
		const char* Name;
		AllocatorType Type;
		size_t UsedBytes;
		size_t PeakBytes;
		size_t TotalReserved;
		size_t NumAllocations;
	};

	#pragma endregion

}
