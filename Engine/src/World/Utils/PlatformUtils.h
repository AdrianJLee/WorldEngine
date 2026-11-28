#pragma once
#include <string>
#include "World/Core/Export.h"
namespace World
{
	class WLD_API FileDialogs
	{
	public:
		static std::string OpenFile(const char* filter);
		static std::string SaveFile(const char* filter);
		static std::string SaveFile(const char* filter, const std::string& defaultFilename,
			const char* defaultExtension = nullptr);
		static std::string SelectFolder(const char* title);
	};

	class WLD_API SystemUtils
	{
	public:
		static void SetIMEState(bool enable, void* windowHandle);
	};
}
