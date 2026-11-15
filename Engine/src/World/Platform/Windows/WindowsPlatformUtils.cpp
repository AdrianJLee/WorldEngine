#include "wldpch.h"
#include "World/Utils/PlatformUtils.h"
#include "World/Platform/Windows/WindowsIme.h"
#include "World/Core/Application.h"

#include <commdlg.h>
#include <shlobj.h>
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

namespace World
{
	std::string FileDialogs::OpenFile(const char* filter)
	{
		OPENFILENAMEA ofn;
		CHAR szFile[260] = { 0 };
		ZeroMemory(&ofn, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);

		ofn.hwndOwner = glfwGetWin32Window((GLFWwindow*)Application::Get().GetWindow().GetNativeWindow());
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
		OPENFILENAMEA ofn;
		CHAR szFile[260] = { 0 };
		ZeroMemory(&ofn, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = glfwGetWin32Window((GLFWwindow*)Application::Get().GetWindow().GetNativeWindow());
		ofn.lpstrFile = szFile;
		ofn.nMaxFile = sizeof(szFile);
		ofn.lpstrFilter = filter;
		ofn.nFilterIndex = 1;
		ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
		if (GetSaveFileNameA(&ofn) == TRUE)
		{
			return std::string(ofn.lpstrFile);
		}
		return std::string();
	}

	std::string FileDialogs::SelectFolder(const char* title)
	{
		BROWSEINFOW info {};
		info.hwndOwner = glfwGetWin32Window((GLFWwindow*)Application::Get().GetWindow().GetNativeWindow());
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
