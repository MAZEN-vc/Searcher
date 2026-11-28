#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace searcher {

struct DriveInfo {
    std::string letter;      // e.g. "C:"
    std::wstring rootPath;   // e.g. L"C:\\"
    std::string label;
    std::string fsType;      // e.g. "NTFS", "FAT32", "exFAT"
    bool isNtfs = false;
    uint64_t totalBytes = 0;
    uint64_t freeBytes = 0;
};

// Full path to current executable.
std::wstring getExePath();

// Directory containing current executable (without trailing slash unless root).
std::wstring getExeDir();

// Returns true if portable.flag exists beside the current executable.
bool isPortableMode();

// Returns <exeDir>\data if portable.flag exists beside exe, else %LOCALAPPDATA%\Searcher.
std::wstring getDataDir();

// Returns <dataDir>\webview2 (created if missing).
std::wstring getWebView2DataDir();

// Recursively create directory if it doesn't exist.
bool ensureDirExists(const std::wstring& dirPath);

// Convert an absolute path to \\?\ extended-length form when needed for Win32 file APIs.
std::wstring toLongPath(std::wstring_view path);

// Write bytes atomically via <path>.tmp + MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH).
bool writeFileAtomic(const std::wstring& path, std::string_view bytes);
bool writeFileAtomic(const std::wstring& path, const void* data, size_t size);

// Read entire file as UTF-8/raw text or binary bytes; returns nullopt if missing or unreadable.
std::optional<std::string> readFileText(const std::wstring& path);
std::optional<std::vector<uint8_t>> readFileBytes(const std::wstring& path);

// Enumerate local fixed drives with volume label, filesystem, and capacity info.
std::vector<DriveInfo> detectFixedDrives();

} // namespace searcher
