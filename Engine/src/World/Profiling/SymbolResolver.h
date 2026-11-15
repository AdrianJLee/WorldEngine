#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <string>

namespace World::Profiling
{
	// ---------------------------------------------------------------------------
	//
	// ---------------------------------------------------------------------------
	class WLD_API SymbolResolver
	{
	public:
		static std::string Describe(void* address);

		static bool Suppressed() noexcept;

		class SuppressionScope
		{
		public:
			SuppressionScope() noexcept;
			~SuppressionScope();
			SuppressionScope(const SuppressionScope&) = delete;
			SuppressionScope& operator=(const SuppressionScope&) = delete;
		};
	};
}
