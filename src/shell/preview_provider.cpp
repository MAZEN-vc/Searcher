#include "shell/preview_provider.hpp"

#include "app_version.hpp"
#include "index/file_index.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <windows.h>

#ifndef FILE_ATTRIBUTE_RECALL_ON_OPEN
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif

#include <algorithm>
#include <cstring>
#include <shared_mutex>
#include <string_view>

namespace searcher {
namespace {

constexpr int64_t kMaxPreviewImageBytes = 25LL * 1024LL * 1024LL;
constexpr DWORD kCloudPlaceholderAttrs =
    FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;

bool isCloudPlaceholder(DWORD attrs) {
    return (attrs & kCloudPlaceholderAttrs) != 0;
}

uint64_t fileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

std::string mimeForImageExt(std::string_view ext) {
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "webp") return "image/webp";
    if (ext == "gif") return "image/gif";
    if (ext == "bmp") return "image/bmp";
    if (ext == "ico") return "image/x-icon";
    if (ext == "svg") return "image/svg+xml";
    return {};
}

bool isKnownBinaryExt(std::string_view ext) {
    static constexpr const char* kBinExts[] = {
        "exe", "dll", "sys", "drv", "ocx", "cpl", "scr",
        "obj", "lib", "pdb", "exp", "ilk", "pch", "idb",
        "zip", "7z", "rar", "tar", "gz", "bz2", "xz", "zst", "cab", "msi", "msix", "appx", "iso", "img", "vhd", "vhdx",
        "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "odp",
        "mp4", "mkv", "avi", "mov", "wmv", "flv", "webm", "m4v",
        "mp3", "wav", "flac", "ogg", "m4a", "aac", "wma", "opus",
        "ttf", "otf", "woff", "woff2", "eot",
        "db", "sqlite", "sqlite3", "mdb", "accdb", "bin", "dat", "lnk", "evtx", "etl", "dmp",
        "psd", "ai", "blend", "fbx", "glb", "pak", "wasm", "pyc", "class", "jar", "war"
    };
    for (const char* candidate : kBinExts) {
        if (ext == candidate) {
            return true;
        }
    }
    return false;
}

int countDirectoryItems(const std::wstring& dirLongPath) {
    std::wstring pattern = dirLongPath;
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
        pattern.push_back(L'\\');
    }
    pattern.push_back(L'*');

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileExW(
        pattern.c_str(),
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (hFind == INVALID_HANDLE_VALUE) {
        return -1;
    }

    int count = 0;
    constexpr int kCountCap = 100000;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        ++count;
        if (count >= kCountCap) {
            break;
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    return count;
}

std::string sanitizeUtf8Text(std::string_view raw, bool stripIncompleteTail) {
    // Strip UTF-8 BOM if present
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.remove_prefix(3);
    }

    std::string out;
    out.reserve(raw.size());

    size_t i = 0;
    while (i < raw.size()) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }

        size_t seqLen = 0;
        if ((c & 0xE0) == 0xC0) seqLen = 2;
        else if ((c & 0xF0) == 0xE0) seqLen = 3;
        else if ((c & 0xF8) == 0xF0) seqLen = 4;
        else {
            out.append("\xEF\xBF\xBD");
            ++i;
            continue;
        }

        if (i + seqLen > raw.size()) {
            if (!stripIncompleteTail) {
                out.append("\xEF\xBF\xBD");
            }
            break;
        }

        bool valid = true;
        for (size_t k = 1; k < seqLen; ++k) {
            if ((static_cast<unsigned char>(raw[i + k]) & 0xC0) != 0x80) {
                valid = false;
                break;
            }
        }
        if (valid) {
            out.append(raw.substr(i, seqLen));
            i += seqLen;
        } else {
            out.append("\xEF\xBF\xBD");
            ++i;
        }
    }
    return out;
}

bool tryDecodeTextBuffer(const std::vector<uint8_t>& buf, bool wasTruncated, std::string& outText) {
    if (buf.empty()) {
        outText.clear();
        return true;
    }

    // UTF-16 LE BOM
    if (buf.size() >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) {
        const size_t wcharCount = (buf.size() - 2) / 2;
        std::wstring ws(wcharCount, L'\0');
        if (wcharCount > 0) {
            std::memcpy(ws.data(), buf.data() + 2, wcharCount * 2);
        }
        for (wchar_t ch : ws) {
            if (ch == L'\0') {
                return false;
            }
        }
        outText = wideToUtf8(ws);
        return true;
    }

    // Check for NUL bytes or excessive control characters in sample
    const size_t checkLen = std::min<size_t>(buf.size(), 16384);
    size_t weirdCtrl = 0;
    for (size_t i = 0; i < checkLen; ++i) {
        const uint8_t b = buf[i];
        if (b == 0) {
            return false;
        }
        if (b < 0x20 && b != '\t' && b != '\n' && b != '\r' && b != '\f' && b != '\b') {
            ++weirdCtrl;
        }
    }
    if (checkLen > 0 && weirdCtrl * 10 > checkLen) {
        return false;
    }

    outText = sanitizeUtf8Text(
        std::string_view(reinterpret_cast<const char*>(buf.data()), buf.size()),
        wasTruncated);
    return true;
}

}  // namespace

PreviewData buildPreview(const FileIndex& index, uint32_t entryId, int maxTextBytes) {
    PreviewData data;
    data.id = entryId;

    std::string fullPathUtf8;
    std::string extLower;
    bool isDir = false;
    int64_t cachedSize = -1;
    uint64_t cachedModified = 0;
    uint32_t cachedAttrs = 0;
    uint64_t indexEpoch = 0;

    {
        std::shared_lock<std::shared_mutex> lock(index.mutex);
        indexEpoch = index.epoch();
        const auto& entries = index.entries();
        if (entryId >= entries.size()) {
            data.kind = "binary";
            return data;
        }
        const FileEntry& entry = entries[entryId];
        if (entry.isDeleted()) {
            data.kind = "binary";
            return data;
        }
        fullPathUtf8 = index.getFullPath(entryId);
        extLower = std::string(index.getLowerExt(entryId));
        isDir = entry.isDir();
        cachedSize = entry.fileSize;
        cachedModified = entry.lastWriteTime;
        if (entry.isDir()) cachedAttrs |= FILE_ATTRIBUTE_DIRECTORY;
        if (entry.isHidden()) cachedAttrs |= FILE_ATTRIBUTE_HIDDEN;
        if (entry.isSystem()) cachedAttrs |= FILE_ATTRIBUTE_SYSTEM;
    }

    data.size = cachedSize;
    data.modified = cachedModified;
    data.attributes = cachedAttrs;

    if (fullPathUtf8.empty()) {
        data.kind = isDir ? "folder" : "binary";
        return data;
    }

    const std::wstring widePath = utf8ToWide(fullPathUtf8);
    const std::wstring longPath = toLongPath(widePath);

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(longPath.c_str(), GetFileExInfoStandard, &fad)) {
        data.attributes = fad.dwFileAttributes;
        data.created = fileTimeToU64(fad.ftCreationTime);
        data.modified = fileTimeToU64(fad.ftLastWriteTime);
        if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            LARGE_INTEGER li{};
            li.HighPart = static_cast<LONG>(fad.nFileSizeHigh);
            li.LowPart = fad.nFileSizeLow;
            data.size = li.QuadPart;
        } else {
            data.size = -1;
            isDir = true;
        }
    }

    if (isDir) {
        data.kind = "folder";
        data.folderItemCount = countDirectoryItems(longPath);
        return data;
    }

    if (isCloudPlaceholder(data.attributes)) {
        data.kind = "cloud";
        return data;
    }

    const std::string imgMime = mimeForImageExt(extLower);
    if (!imgMime.empty()) {
        if (data.size >= 0 && data.size <= kMaxPreviewImageBytes) {
            data.kind = "image";
            data.imageUrl = std::string(kAppOrigin) + "/preview-image?id=" + std::to_string(entryId) +
                            "&ep=" + std::to_string(indexEpoch);
            return data;
        }
        data.kind = "binary";
        return data;
    }

    if (isKnownBinaryExt(extLower)) {
        data.kind = "binary";
        return data;
    }

    const int cappedMax = std::clamp(maxTextBytes, 1024, 1024 * 1024);
    HANDLE hFile = CreateFileW(
        longPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        data.kind = "binary";
        return data;
    }

    std::vector<uint8_t> buf(static_cast<size_t>(cappedMax) + 1);
    DWORD totalRead = 0;
    while (totalRead < static_cast<DWORD>(buf.size())) {
        DWORD chunk = 0;
        const DWORD toRead = static_cast<DWORD>(buf.size()) - totalRead;
        if (!ReadFile(hFile, buf.data() + totalRead, toRead, &chunk, nullptr) || chunk == 0) {
            break;
        }
        totalRead += chunk;
    }
    CloseHandle(hFile);

    const bool truncated = totalRead > static_cast<DWORD>(cappedMax);
    if (truncated) {
        buf.resize(static_cast<size_t>(cappedMax));
    } else {
        buf.resize(totalRead);
    }

    std::string decoded;
    if (!tryDecodeTextBuffer(buf, truncated, decoded)) {
        data.kind = "binary";
        return data;
    }

    data.kind = "text";
    data.truncated = truncated;
    data.textContent = std::move(decoded);
    return data;
}

std::optional<std::pair<std::vector<uint8_t>, std::string>> readImageFileForPreview(
    const FileIndex& index,
    uint32_t entryId) {
    std::string fullPathUtf8;
    std::string extLower;

    {
        std::shared_lock<std::shared_mutex> lock(index.mutex);
        const auto& entries = index.entries();
        if (entryId >= entries.size()) {
            return std::nullopt;
        }
        const FileEntry& entry = entries[entryId];
        if (entry.isDeleted() || entry.isDir()) {
            return std::nullopt;
        }
        extLower = std::string(index.getLowerExt(entryId));
        fullPathUtf8 = index.getFullPath(entryId);
    }

    const std::string mime = mimeForImageExt(extLower);
    if (mime.empty() || fullPathUtf8.empty()) {
        return std::nullopt;
    }

    const std::wstring longPath = toLongPath(utf8ToWide(fullPathUtf8));
    const DWORD attrs = GetFileAttributesW(longPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 || isCloudPlaceholder(attrs)) {
        return std::nullopt;
    }
    HANDLE hFile = CreateFileW(
        longPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 0 || fileSize.QuadPart > kMaxPreviewImageBytes) {
        CloseHandle(hFile);
        return std::nullopt;
    }

    std::vector<uint8_t> bytes(static_cast<size_t>(fileSize.QuadPart));
    size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD toRead = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 4 * 1024 * 1024));
        DWORD readNow = 0;
        if (!ReadFile(hFile, bytes.data() + offset, toRead, &readNow, nullptr) || readNow == 0) {
            CloseHandle(hFile);
            return std::nullopt;
        }
        offset += readNow;
    }
    CloseHandle(hFile);

    return std::make_pair(std::move(bytes), mime);
}

}  // namespace searcher
