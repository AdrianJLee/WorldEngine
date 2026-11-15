//
//

#include "wldpch.h"
#include "World/Profiling/SymbolResolver.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <unordered_map>

#if defined(WLD_PLATFORM_WINDOWS)
#include <Windows.h>
#include <dbghelp.h>
#endif

namespace World::Profiling
{
	namespace
	{
		std::atomic<bool> g_Suppress { false };

		std::mutex g_CacheMutex;
		std::unordered_map<uintptr_t, std::string> g_Cache;
		bool g_DbgHelpReady = false;
		bool g_DbgHelpFailed = false;

		bool EnsureDbgHelp()
		{
#if defined(WLD_PLATFORM_WINDOWS)
			if (g_DbgHelpReady)
				return true;
			if (g_DbgHelpFailed)
				return false;
			const HANDLE process = GetCurrentProcess();
			SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
			if (!SymInitialize(process, nullptr, TRUE))
			{
				g_DbgHelpFailed = true;
				return false;
			}
			g_DbgHelpReady = true;
			return true;
#else
			return false;
#endif
		}
	}

	bool SymbolResolver::Suppressed() noexcept
	{
		return g_Suppress.load(std::memory_order_relaxed);
	}

	SymbolResolver::SuppressionScope::SuppressionScope() noexcept
	{
		g_Suppress.store(true, std::memory_order_relaxed);
	}

	SymbolResolver::SuppressionScope::~SuppressionScope()
	{
		g_Suppress.store(false, std::memory_order_relaxed);
	}

	std::string SymbolResolver::Describe(void* address)
	{
		if (!address)
			return "<null>";

		const uintptr_t key = reinterpret_cast<uintptr_t>(address);
		{
			std::lock_guard<std::mutex> guard(g_CacheMutex);
			const auto it = g_Cache.find(key);
			if (it != g_Cache.end())
				return it->second;
		}

		char text[512];
		std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(key));
		std::string result = text;

#if defined(WLD_PLATFORM_WINDOWS)
		if (EnsureDbgHelp())
		{
			const HANDLE process = GetCurrentProcess();
			const DWORD64 base = SymGetModuleBase64(process, key);
			char moduleName[MAX_PATH] = {};
			if (base != 0)
				GetModuleFileNameA(reinterpret_cast<HMODULE>(base), moduleName, MAX_PATH);

			alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 256] = {};
			auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
			symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
			symbol->MaxNameLen = 255;

			DWORD64 displacement = 0;
			char lineText[64] = {};
			if (SymFromAddr(process, key, &displacement, symbol))
			{
				DWORD lineDisplacement = 0;
				IMAGEHLP_LINE64 line {};
				line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
				if (SymGetLineFromAddr64(process, key, &lineDisplacement, &line))
					std::snprintf(lineText, sizeof(lineText), " [%s:%lu]",
						line.FileName ? line.FileName : "?", line.LineNumber);
				result = std::string(moduleName) + "!" + symbol->Name + "+" +
					std::to_string(static_cast<unsigned long long>(displacement)) + lineText;
			}
			else
			{
				std::snprintf(text, sizeof(text), "0x%llX (%s+0x%llX)",
					static_cast<unsigned long long>(key),
					moduleName[0] ? moduleName : "?",
					static_cast<unsigned long long>(base ? key - base : 0));
				result = text;
			}
		}
#endif

		{
			std::lock_guard<std::mutex> guard(g_CacheMutex);
			g_Cache.emplace(key, result);
		}
		return result;
	}
}
