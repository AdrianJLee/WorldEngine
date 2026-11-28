#include "wldpch.h"
#include "World/Utils/PlatformUtils.h"
#include "World/Platform/Windows/WindowsIme.h"
#include "World/Core/Application.h"

#include <commdlg.h>
#include <shlobj.h>
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace World
{
	namespace
	{
		HWND ActiveOwnerWindow()
		{
			if (!Application::HasInstance())
				return nullptr;
			auto* native = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow());
			return native ? glfwGetWin32Window(native) : nullptr;
		}

		std::wstring Utf8ToWide(const std::string& utf8)
		{
			if (utf8.empty())
				return {};
			const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
			if (needed <= 0)
				return {};
			std::wstring out(static_cast<size_t>(needed), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), needed);
			return out;
		}

		std::string WideToUtf8(const wchar_t* wide)
		{
			if (!wide || !wide[0])
				return {};
			const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
			if (needed <= 1)
				return {};
			std::string out(static_cast<size_t>(needed) - 1, '\0');
			WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
			return out;
		}

		std::vector<wchar_t> ConvertDoubleNullFilter(const char* filter)
		{
			std::vector<wchar_t> wide;
			if (!filter)
			{
				wide.push_back(L'\0');
				wide.push_back(L'\0');
				return wide;
			}
			const char* cursor = filter;
			while (*cursor != '\0')
			{
				const size_t partLen = std::strlen(cursor);
				const std::wstring widePart = Utf8ToWide(std::string(cursor, partLen));
				wide.insert(wide.end(), widePart.begin(), widePart.end());
				wide.push_back(L'\0');
				cursor += partLen + 1;
			}
			if (wide.empty())
				wide.push_back(L'\0');
			wide.push_back(L'\0');
			return wide;
		}
	}

	std::string FileDialogs::OpenFile(const char* filter)
	{
		OPENFILENAMEA ofn;
		CHAR szFile[260] = { 0 };
		ZeroMemory(&ofn, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);

		ofn.hwndOwner = ActiveOwnerWindow();
		ofn.lpstrFile = szFile;
		ofn.nMaxFile = sizeof(szFile);
		ofn.lpstrFilter = filter;
		ofn.nFilterIndex = 1;
		ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
		if (GetOpenFileNameA(&ofn) == TRUE)
		{
			return std::string(ofn.lpstrFile);
		}

		return std::string();
	}

	std::string FileDialogs::SaveFile(const char* filter)
	{
		return SaveFile(filter, std::string(), nullptr);
	}

	std::string FileDialogs::SaveFile(const char* filter, const std::string& defaultFilename,
		const char* defaultExtension)
	{
		const std::vector<wchar_t> wideFilter = ConvertDoubleNullFilter(filter);
		std::wstring wideDefaultExt = defaultExtension ? Utf8ToWide(defaultExtension) : std::wstring();
		OPENFILENAMEW ofn;
		WCHAR szFile[1024] = { 0 };
		if (!defaultFilename.empty())
		{
			const std::wstring wideDefault = Utf8ToWide(defaultFilename);
			const size_t copyLen = std::min(wideDefault.size(), std::size(szFile) - 1);
			std::memcpy(szFile, wideDefault.data(), copyLen * sizeof(WCHAR));
			szFile[copyLen] = L'\0';
		}
		ZeroMemory(&ofn, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = ActiveOwnerWindow();
		ofn.lpstrFile = szFile;
		ofn.nMaxFile = static_cast<DWORD>(std::size(szFile));
		ofn.lpstrFilter = wideFilter.data();
		ofn.nFilterIndex = 1;
		ofn.lpstrDefExt = wideDefaultExt.empty() ? nullptr : wideDefaultExt.c_str();
		ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
		if (GetSaveFileNameW(&ofn) == TRUE)
		{
			return WideToUtf8(ofn.lpstrFile);
		}
		return std::string();
	}

	std::string FileDialogs::SelectFolder(const char* title)
	{
		BROWSEINFOW info {};
		info.hwndOwner = ActiveOwnerWindow();
		info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
		WCHAR titleBuffer[128] = { 0 };
		if (title)
			MultiByteToWideChar(CP_UTF8, 0, title, -1, titleBuffer, 128);
		info.lpszTitle = titleBuffer[0] ? titleBuffer : L"Select folder";

		std::string result;
		PIDLIST_ABSOLUTE selection = SHBrowseForFolderW(&info);
		if (selection)
		{
			WCHAR pathBuffer[MAX_PATH] = { 0 };
			if (SHGetPathFromIDListW(selection, pathBuffer))
			{
				const int length = WideCharToMultiByte(CP_UTF8, 0, pathBuffer, -1, nullptr, 0, nullptr, nullptr);
				if (length > 0)
				{
					result.resize(static_cast<size_t>(length) - 1);
					WideCharToMultiByte(CP_UTF8, 0, pathBuffer, -1, result.data(), length, nullptr, nullptr);
				}
			}
			CoTaskMemFree(selection);
		}
		return result;
	}

	void SystemUtils::SetIMEState(bool enable, void* windowHandle)
	{
		HWND hwnd = (HWND)windowHandle;
		if (!hwnd) return;
		Platform::WindowsIme::SetImeEnabled(hwnd, enable);
	}
}
