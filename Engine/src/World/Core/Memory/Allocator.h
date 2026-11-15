#pragma once
#include <cstdint>
#include <cstddef>
#include <iostream>
#include <typeinfo>
#include "World/Core/Memory/Memory.h"

namespace World
{
	#pragma region Macro

	#pragma endregion


	class Allocator
	{
	public:
		/**
		* @brief Aligns a memory address upward to the requested alignment.
		* @param address Address to align.
		* @param alignment Alignment in bytes; must be a power of two.
		*/
		static inline uintptr_t AlignForward(uintptr_t address, size_t alignment)
		{
			return (address + (static_cast<uintptr_t>(alignment) - 1)) & ~(static_cast<uintptr_t>(alignment) - 1);
		}
	public:
		/**
		 * @brief Allocates and constructs an object.
		 * @tparam T Object type.
		 * @tparam Args Constructor argument types.
		 * @param args Arguments forwarded to the constructor.
		 */
		template <typename T, typename... Args>
		T* New(Args&&... args)
		{
			void* raw = this->Allocate(sizeof(T), alignof(T));
			if (!raw) return nullptr;

			T* obj = new (raw) T(std::forward<Args>(args)...);

			if constexpr (!std::is_trivially_destructible_v<T>)
			{
				RegisterDestructor(obj, [](void* p) { static_cast<T*>(p)->~T(); });
			}

			//WLD_CORE_INFO("Allocated object of type {} at address {}, size = {} bytes", typeid(T).name(), static_cast<const void*>(obj), sizeof(T));
			return obj;
		}
		/**
		 * @brief Destroys an object. Intended for manually released objects such as long-lived LOS instances.
		 */
		template <typename T>
		void Delete(T* p)
		{
			if (p)
			{
				p->~T();
				this->Deallocate(p);
			}
		}

	public:
		Allocator(size_t size, void* start, const char* debugName = "", AllocatorType type = AllocatorType::Unknown, bool isEphemeral = false);

		virtual ~Allocator();

		/**
		 * @brief Allocates memory.
		 * @param size Requested size in bytes.
		 * @param alignment Alignment requirement (typically 4, 8, 16, or 32).
		 */
		virtual void* Allocate(size_t size, size_t alignment = 8) = 0;

		/**
		 * @brief Releases memory.
		 * @param p Pointer to the memory to release.
		 */
		virtual void Deallocate(void* p) {};

		void* GetStart() const { return m_Start; }
		size_t GetSize() const { return m_Size; }
		size_t GetUsedMemory() const { return m_UsedMemory; }
		size_t GetNumAllocations() const { return m_NumAllocations; }
		const char* GetDebugName() const { return m_DebugName; }

	protected:
		virtual void RegisterDestructor(void* obj, DestructorFunc func)
		{
		};
	protected:
		void* m_Start = nullptr;
		size_t m_Size = 0;
		size_t m_UsedMemory = 0;
		size_t m_NumAllocations = 0;
		const char* m_DebugName = nullptr;
		AllocatorType m_Type = AllocatorType::Unknown;
	};
}
