#pragma once

#include <string>

namespace World
{
	class DynamicLibrary
	{
	public:
		DynamicLibrary() = default;
		~DynamicLibrary();
		DynamicLibrary(const DynamicLibrary&) = delete;
		DynamicLibrary& operator=(const DynamicLibrary&) = delete;
		DynamicLibrary(DynamicLibrary&& other) noexcept;
		DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;

		bool Load(const std::string& path);
		void* GetSymbol(const char* name) const;
		bool IsLoaded() const;
		void Unload();
		const std::string& GetLastError() const { return m_LastError; }

	private:
		void* m_Handle = nullptr;
		std::string m_LastError;
	};
}
