#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace searcher {

namespace {

std::wstring dirnameOf(std::wstring_view path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring_view::npos) {
        return {};
    }
    if (pos == 2 && path[1] == L':') {
        return std::wstring(path.substr(0, 3));
    }
    return std::wstring(path.substr(0, pos));
}

} // namespace

std::wstring getExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
        if (buf.size() > 32768) {
            buf.resize(len);
            return buf;
        }
    }
}

std::wstring getExeDir() {
    return dirnameOf(getExePath());
}

bool ensureDirExists(const std::wstring& dirPath) {
    if (dirPath.empty()) {
        return false;
    }
    std::wstring clean(dirPath);
    for (wchar_t& ch : clean) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    const DWORD attrs = GetFileAttributesW(clean.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    const int res = SHCreateDirectoryExW(nullptr, clean.c_str(), nullptr);
    return res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS || res == ERROR_FILE_EXISTS;
}

bool isPortableMode() {
    const std::wstring exeDir = getExeDir();
    if (exeDir.empty()) {
        return false;
    }
    const std::wstring flagPath = exeDir + L"\\portable.flag";
    return GetFileAttributesW(flagPath.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring getDataDir() {
    const std::wstring exeDir = getExeDir();
    if (isPortableMode()) {
        const std::wstring dataDir = exeDir + L"\\data";
        ensureDirExists(dataDir);
        return dataDir;
    }

    std::wstring localAppData;
    PWSTR knownPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &knownPath)) && knownPath) {
        localAppData = knownPath;
        CoTaskMemFree(knownPath);
    } else if (const wchar_t* envVal = _wgetenv(L"LOCALAPPDATA")) {
        localAppData = envVal;
    }

    if (localAppData.empty()) {
        localAppData = exeDir.empty() ? L"." : exeDir;
    }

    const std::wstring appDataDir = localAppData + L"\\Searcher";
    ensureDirExists(appDataDir);
    return appDataDir;
}

std::wstring getWebView2DataDir() {
    const std::wstring dir = getDataDir() + L"\\webview2";
    ensureDirExists(dir);
    return dir;
}

std::wstring toLongPath(std::wstring_view path) {
    if (path.empty()) {
        return {};
    }
    std::wstring norm(path);
    for (wchar_t& ch : norm) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    if (norm.starts_with(L"\\\\?\\") || norm.starts_with(L"\\\\.\\")) {
        return norm;
    }

    // Resolve '.' / '..' / relative segments before applying the \\?\ prefix (which disables normalization).
    if (norm.starts_with(L"\\\\") || (norm.size() >= 2 && norm[1] == L':')) {
        const DWORD needed = GetFullPathNameW(norm.c_str(), 0, nullptr, nullptr);
        if (needed > 0 && needed <= 32768) {
            std::wstring full(needed, L'\0');
            const DWORD written = GetFullPathNameW(norm.c_str(), needed, full.data(), nullptr);
            if (written > 0 && written < needed) {
                full.resize(written);
                norm = std::move(full);
            }
        }
    }

    if (norm.starts_with(L"\\\\?\\") || norm.starts_with(L"\\\\.\\")) {
        return norm;
    }
    if (norm.starts_with(L"\\\\")) {
        return L"\\\\?\\UNC\\" + norm.substr(2);
    }
    if (norm.size() >= 2 && norm[1] == L':') {
        return L"\\\\?\\" + norm;
    }
    return norm;
}

bool writeFileAtomic(const std::wstring& path, std::string_view bytes) {
    return writeFileAtomic(path, bytes.data(), bytes.size());
}

bool writeFileAtomic(const std::wstring& path, const void* data, size_t size) {
    if (path.empty() || (size > 0 && data == nullptr)) {
        return false;
    }
    const std::wstring parent = dirnameOf(path);
    if (!parent.empty()) {
        ensureDirExists(parent);
    }

    static std::atomic<uint64_t> s_tmpSeq{0};
    const uint64_t seq = s_tmpSeq.fetch_add(1, std::memory_order_relaxed);
    const DWORD pid = GetCurrentProcessId();
    const DWORD tid = GetCurrentThreadId();
    const std::wstring tmpPath = path + L"." + std::to_wstring(pid) + L"." +
                                 std::to_wstring(tid) + L"." +
                                 std::to_wstring(seq) + L".tmp";
    const std::wstring longTmp = toLongPath(tmpPath);
    const std::wstring longDest = toLongPath(path);

    HANDLE hFile = CreateFileW(
        longTmp.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    const uint8_t* ptr = static_cast<const uint8_t*>(data);
    size_t remaining = size;
    bool writeOk = true;
    while (remaining > 0) {
        const DWORD chunk = remaining > 0x40000000ULL ? 0x40000000UL : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!WriteFile(hFile, ptr, chunk, &written, nullptr) || written != chunk) {
            writeOk = false;
            break;
        }
        ptr += written;
        remaining -= written;
    }

    if (writeOk) {
        FlushFileBuffers(hFile);
    }
    CloseHandle(hFile);

    if (!writeOk) {
        DeleteFileW(longTmp.c_str());
        return false;
    }

    constexpr int kMaxMoveAttempts = 35;
    constexpr ULONGLONG kMaxMoveBudgetMs = 800ULL;
    const ULONGLONG startMs = GetTickCount64();
    bool moved = false;
    for (int attempt = 0; attempt < kMaxMoveAttempts; ++attempt) {
        if (MoveFileExW(longTmp.c_str(), longDest.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) {
            break;
        }
        const ULONGLONG elapsed = GetTickCount64() - startMs;
        if (attempt + 1 >= kMaxMoveAttempts || elapsed >= kMaxMoveBudgetMs) {
            break;
        }
        const DWORD baseMs = (attempt < 4) ? 3u : ((attempt < 12) ? 10u : ((attempt < 24) ? 20u : 35u));
        uint32_t mix = static_cast<uint32_t>(tid) ^
                       (static_cast<uint32_t>(seq) * 0x9E3779B9u) ^
                       (static_cast<uint32_t>(attempt) * 0x85EBCA6Bu);
        mix = (mix ^ (mix >> 16)) * 0x7FEB352Du;
        const DWORD jitterMs = static_cast<DWORD>((mix >> 16) % 13u);
        const DWORD remainingMs = static_cast<DWORD>(kMaxMoveBudgetMs - elapsed);
        const DWORD sleepMs = (std::min)(static_cast<DWORD>(baseMs + jitterMs), remainingMs);
        Sleep(sleepMs > 0 ? sleepMs : 1u);
    }
    if (!moved) {
        DeleteFileW(longTmp.c_str());
        return false;
    }
    return true;
}

std::optional<std::vector<uint8_t>> readFileBytes(const std::wstring& path) {
    if (path.empty()) {
        return std::nullopt;
    }
    const std::wstring longPath = toLongPath(path);
    HANDLE hFile = CreateFileW(
        longPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    constexpr LONGLONG kMaxReadFileBytes = 256LL * 1024LL * 1024LL;
    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 0 || fileSize.QuadPart > kMaxReadFileBytes) {
        CloseHandle(hFile);
        return std::nullopt;
    }

    std::vector<uint8_t> out(static_cast<size_t>(fileSize.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        const size_t rem = out.size() - offset;
        const DWORD chunk = rem > 0x40000000ULL ? 0x40000000UL : static_cast<DWORD>(rem);
        DWORD bytesRead = 0;
        if (!ReadFile(hFile, out.data() + offset, chunk, &bytesRead, nullptr)) {
            CloseHandle(hFile);
            return std::nullopt;
        }
        if (bytesRead == 0) {
            out.resize(offset);
            break;
        }
        offset += bytesRead;
    }
    CloseHandle(hFile);
    return out;
}

std::optional<std::string> readFileText(const std::wstring& path) {
    auto bytes = readFileBytes(path);
    if (!bytes.has_value()) {
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

std::vector<DriveInfo> detectFixedDrives() {
    std::vector<DriveInfo> drives;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) == 0) {
            continue;
        }
        wchar_t root[4] = { static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0' };
        if (GetDriveTypeW(root) != DRIVE_FIXED) {
            continue;
        }

        DriveInfo info;
        info.letter = { static_cast<char>('A' + i), ':' };
        info.rootPath = root;

        wchar_t labelBuf[MAX_PATH + 1]{};
        wchar_t fsBuf[64]{};
        if (GetVolumeInformationW(root, labelBuf, MAX_PATH + 1, nullptr, nullptr, nullptr, fsBuf, 64)) {
            info.label = wideToUtf8(labelBuf);
            info.fsType = wideToUtf8(fsBuf);
            info.isNtfs = (_wcsicmp(fsBuf, L"NTFS") == 0);
        }

        ULARGE_INTEGER freeAvail{};
        ULARGE_INTEGER totalBytes{};
        ULARGE_INTEGER totalFree{};
        if (GetDiskFreeSpaceExW(root, &freeAvail, &totalBytes, &totalFree)) {
            info.totalBytes = totalBytes.QuadPart;
            info.freeBytes = totalFree.QuadPart;
        }
        drives.push_back(std::move(info));
    }
    return drives;
}

} // namespace searcher
