#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <vector>
#ifdef _WIN32
#include <Windows.h>
#endif

namespace World::Editor
{
	// A read pin lets the importer reopen the source normally, but prevents
	// writers and renames until the output has been independently verified.
	// Deletion requires a second, exclusive handle. Check identity and every
	// byte again on that handle, then mark that very file for deletion.
	class ImportedSourceRemoval
	{
	public:
		explicit ImportedSourceRemoval(const std::filesystem::path& path) : m_Path(path)
		{
#ifdef _WIN32
			m_Handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
			if (!Info(m_Initial)) Close();
#endif
		}
		~ImportedSourceRemoval() { Close(); }
		ImportedSourceRemoval(const ImportedSourceRemoval&) = delete;
		ImportedSourceRemoval& operator=(const ImportedSourceRemoval&) = delete;

		// Images already have the imported payload. Model importers consume
		// paths, so retain their initial bytes on the worker thread.
		bool Capture(std::vector<uint8_t>& bytes)
		{
#ifdef _WIN32
			if (m_Handle == INVALID_HANDLE_VALUE) return false;
			const uint64_t size = (uint64_t(m_Initial.nFileSizeHigh) << 32) | m_Initial.nFileSizeLow;
			if (!size || size > bytes.max_size()) return false;
			bytes.resize(static_cast<size_t>(size));
			for (size_t offset = 0; offset < bytes.size(); )
			{
				const DWORD amount = static_cast<DWORD>(std::min<size_t>(65536, bytes.size() - offset));
				DWORD read = 0;
				if (!ReadFile(m_Handle, bytes.data() + offset, amount, &read, nullptr) || read != amount)
					return false;
				offset += read;
			}
			return true;
#else
			return false;
#endif
		}

		bool RemoveIfUnchanged(const std::vector<uint8_t>& bytes)
		{
#ifdef _WIN32
			if (m_Handle == INVALID_HANDLE_VALUE || bytes.empty()) return false;
			Close();
			m_Handle = CreateFileW(m_Path.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
			BY_HANDLE_FILE_INFORMATION now {};
			if (!Info(now) || now.dwVolumeSerialNumber != m_Initial.dwVolumeSerialNumber
				|| now.nFileIndexHigh != m_Initial.nFileIndexHigh || now.nFileIndexLow != m_Initial.nFileIndexLow
				|| CompareFileTime(&now.ftCreationTime, &m_Initial.ftCreationTime) != 0
				|| CompareFileTime(&now.ftLastWriteTime, &m_Initial.ftLastWriteTime) != 0
				|| ((uint64_t(now.nFileSizeHigh) << 32) | now.nFileSizeLow) != bytes.size())
				return false;
			std::array<uint8_t, 65536> block;
			for (size_t offset = 0; offset < bytes.size(); )
			{
				const DWORD amount = static_cast<DWORD>(std::min(block.size(), bytes.size() - offset));
				DWORD read = 0;
				if (!ReadFile(m_Handle, block.data(), amount, &read, nullptr) || read != amount
					|| !std::equal(block.data(), block.data() + read, bytes.data() + offset))
					return false;
				offset += read;
			}
			FILE_DISPOSITION_INFO disposition { TRUE };
			if (!SetFileInformationByHandle(m_Handle, FileDispositionInfo, &disposition, sizeof(disposition)))
				return false;
			Close();
			return true;
#else
			return false;
#endif
		}

	private:
		std::filesystem::path m_Path;
#ifdef _WIN32
		HANDLE m_Handle = INVALID_HANDLE_VALUE;
		BY_HANDLE_FILE_INFORMATION m_Initial {};

		bool Info(BY_HANDLE_FILE_INFORMATION& info) const
		{
			return m_Handle != INVALID_HANDLE_VALUE && GetFileType(m_Handle) == FILE_TYPE_DISK
				&& GetFileInformationByHandle(m_Handle, &info) && info.nNumberOfLinks == 1
				&& !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
		}
#endif
		void Close()
		{
#ifdef _WIN32
			if (m_Handle != INVALID_HANDLE_VALUE) CloseHandle(m_Handle);
			m_Handle = INVALID_HANDLE_VALUE;
#endif
		}
	};
}
