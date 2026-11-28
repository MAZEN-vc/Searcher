#include "index/binary_cache.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <shared_mutex>
#include <vector>

namespace searcher {

namespace {

constexpr char kCacheMagic[4] = { 'S', 'R', 'C', 'H' };
constexpr uint32_t kCacheVersionV1 = 1;
constexpr uint32_t kCacheVersion = 2;
constexpr size_t kStreamBufSize = 256 * 1024;

#pragma pack(push, 1)
struct CacheHeader {
    char magic[4];
    uint32_t version;
    uint64_t settingsFingerprint;
    uint32_t volumeCount;
    uint32_t entryCount;
    uint64_t activeCount;
    uint64_t nameArenaSize;
    uint64_t lowerArenaSize;
    uint64_t payloadChecksum;
};

struct SerializedEntry {
    uint32_t id;
    uint32_t parentId;
    uint32_t nameOffset;
    uint16_t nameLen;
    uint32_t lowerOffset;
    uint16_t lowerLen;
    uint16_t extOffset;
    uint16_t volumeIdx;
    uint8_t flags;
    uint8_t reserved;
    uint16_t extHash;
    uint64_t fileRefNum;
    int64_t fileSize;
    uint64_t lastWriteTime;
};
#pragma pack(pop)

uint64_t fnv1a64Bytes(const uint8_t* data, size_t size, uint64_t seed = 14695981039346656037ULL) {
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

void hashString(uint64_t& h, std::string_view s) {
    const uint64_t len = s.size();
    h = fnv1a64Bytes(reinterpret_cast<const uint8_t*>(&len), sizeof(len), h);
    h = fnv1a64Bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size(), h);
}

std::wstring parentDirOf(std::wstring_view path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring_view::npos) {
        return {};
    }
    if (pos == 2 && path[1] == L':') {
        return std::wstring(path.substr(0, 3));
    }
    return std::wstring(path.substr(0, pos));
}

bool writeAllToFile(HANDLE hFile, const void* data, size_t len) {
    const uint8_t* ptr = static_cast<const uint8_t*>(data);
    size_t rem = len;
    while (rem > 0) {
        const DWORD chunk = rem > 0x40000000ULL ? 0x40000000UL : static_cast<DWORD>(rem);
        DWORD written = 0;
        if (!WriteFile(hFile, ptr, chunk, &written, nullptr) || written != chunk) {
            return false;
        }
        ptr += written;
        rem -= written;
    }
    return true;
}

class StreamCacheWriter {
public:
    explicit StreamCacheWriter(HANDLE hFile) : hFile_(hFile) {
        buf_.reserve(kStreamBufSize);
    }

    bool writePayload(const void* data, size_t len) {
        if (len == 0) {
            return true;
        }
        const auto* p = static_cast<const uint8_t*>(data);
        checksum_ = fnv1a64Bytes(p, len, checksum_);
        if (len >= kStreamBufSize) {
            if (!flush()) {
                return false;
            }
            return writeAllToFile(hFile_, p, len);
        }
        if (buf_.size() + len > kStreamBufSize) {
            if (!flush()) {
                return false;
            }
        }
        buf_.insert(buf_.end(), p, p + len);
        return true;
    }

    bool writePayloadString(std::string_view s) {
        const uint32_t len = static_cast<uint32_t>(s.size());
        return writePayload(&len, sizeof(len)) && writePayload(s.data(), len);
    }

    bool flush() {
        if (buf_.empty()) {
            return true;
        }
        const bool ok = writeAllToFile(hFile_, buf_.data(), buf_.size());
        buf_.clear();
        return ok;
    }

    uint64_t checksum() const noexcept { return checksum_; }

private:
    HANDLE hFile_ = INVALID_HANDLE_VALUE;
    std::vector<uint8_t> buf_;
    uint64_t checksum_ = 14695981039346656037ULL;
};

class StreamCacheReader {
public:
    StreamCacheReader(HANDLE hFile, uint64_t totalPayloadBytes)
        : hFile_(hFile), totalPayloadBytes_(totalPayloadBytes), buf_(kStreamBufSize) {}

    bool readPayload(void* dst, size_t len) {
        if (len == 0) {
            return true;
        }
        if (len > totalPayloadBytes_ - bytesReadTotal_) {
            return false;
        }
        uint8_t* out = static_cast<uint8_t*>(dst);
        size_t rem = len;

        while (rem > 0) {
            if (pos_ < avail_) {
                const size_t take = std::min(rem, avail_ - pos_);
                std::memcpy(out, buf_.data() + pos_, take);
                pos_ += take;
                out += take;
                rem -= take;
                continue;
            }

            if (rem >= kStreamBufSize) {
                const DWORD toRead = rem > 0x40000000ULL ? 0x40000000UL : static_cast<DWORD>(rem);
                DWORD got = 0;
                if (!ReadFile(hFile_, out, toRead, &got, nullptr) || got == 0) {
                    return false;
                }
                out += got;
                rem -= got;
            } else {
                DWORD got = 0;
                if (!ReadFile(hFile_, buf_.data(), static_cast<DWORD>(buf_.size()), &got, nullptr) || got == 0) {
                    return false;
                }
                pos_ = 0;
                avail_ = got;
            }
        }

        checksum_ = fnv1a64Bytes(static_cast<const uint8_t*>(dst), len, checksum_);
        bytesReadTotal_ += len;
        return true;
    }

    bool readPayloadString(std::string& out) {
        uint32_t len = 0;
        if (!readPayload(&len, sizeof(len))) {
            return false;
        }
        if (len > 65535u || len > totalPayloadBytes_ - bytesReadTotal_) {
            return false;
        }
        out.resize(len);
        if (len > 0 && !readPayload(out.data(), len)) {
            return false;
        }
        return true;
    }

    uint64_t bytesReadTotal() const noexcept { return bytesReadTotal_; }
    uint64_t checksum() const noexcept { return checksum_; }

private:
    HANDLE hFile_ = INVALID_HANDLE_VALUE;
    uint64_t totalPayloadBytes_ = 0;
    uint64_t bytesReadTotal_ = 0;
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    size_t avail_ = 0;
    uint64_t checksum_ = 14695981039346656037ULL;
};

} // namespace

uint64_t computeIndexSettingsFingerprint(const AppSettings& settings) {
    uint64_t h = 14695981039346656037ULL;

    auto hashVec = [&](const std::vector<std::string>& vec, bool sortNormalized) {
        std::vector<std::string> items;
        items.reserve(vec.size());
        for (const auto& s : vec) {
            items.push_back(toLowerUtf8(s));
        }
        if (sortNormalized) {
            std::sort(items.begin(), items.end());
        }
        const uint64_t count = items.size();
        h = fnv1a64Bytes(reinterpret_cast<const uint8_t*>(&count), sizeof(count), h);
        for (const auto& item : items) {
            hashString(h, item);
        }
    };

    hashVec(settings.indexedDrives, true);
    hashVec(settings.extraFolders, true);
    hashVec(settings.excludedPaths, true);
    hashVec(settings.excludedDirNames, true);

    const uint8_t bools[2] = {
        settings.excludeNodeModules ? uint8_t{1} : uint8_t{0},
        settings.excludeGitDirs ? uint8_t{1} : uint8_t{0}
    };
    h = fnv1a64Bytes(bools, sizeof(bools), h);
    return h;
}

bool saveIndexCache(
    const FileIndex& index,
    const AppSettings& settings,
    const std::wstring& path
) {
    const std::wstring targetPath = path.empty() ? (getDataDir() + L"\\index.bin") : path;
    const std::wstring parent = parentDirOf(targetPath);
    if (!parent.empty()) {
        ensureDirExists(parent);
    }

    static std::atomic<uint64_t> sTmpSeq{0};
    const uint64_t seq = sTmpSeq.fetch_add(1, std::memory_order_relaxed);
    const std::wstring tmpPath = targetPath + L"." +
        std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L"." +
        std::to_wstring(seq) + L".tmp";
    const std::wstring longTmp = toLongPath(tmpPath);
    const std::wstring longDest = toLongPath(targetPath);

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

    auto cleanupFail = [&]() {
        CloseHandle(hFile);
        DeleteFileW(longTmp.c_str());
        return false;
    };

    CacheHeader hdr{};
    std::memcpy(hdr.magic, kCacheMagic, 4);
    hdr.version = kCacheVersion;
    hdr.settingsFingerprint = computeIndexSettingsFingerprint(settings);

    if (!writeAllToFile(hFile, &hdr, sizeof(hdr))) {
        return cleanupFail();
    }

    StreamCacheWriter writer(hFile);
    {
        std::shared_lock lock(index.mutex);
        hdr.volumeCount = static_cast<uint32_t>(index.volumes_.size());
        hdr.entryCount = static_cast<uint32_t>(index.entries_.size());
        hdr.activeCount = static_cast<uint64_t>(index.activeCount_.load(std::memory_order_acquire));
        hdr.nameArenaSize = static_cast<uint64_t>(index.nameArena_.size());
        hdr.lowerArenaSize = static_cast<uint64_t>(index.lowerArena_.size());

        for (const auto& vol : index.volumes_) {
            const uint8_t modeByte = static_cast<uint8_t>(vol.mode);
            if (!writer.writePayload(&vol.idx, sizeof(vol.idx)) ||
                !writer.writePayload(&modeByte, sizeof(modeByte)) ||
                !writer.writePayload(&vol.usnJournalId, sizeof(vol.usnJournalId)) ||
                !writer.writePayload(&vol.nextUsn, sizeof(vol.nextUsn)) ||
                !writer.writePayload(&vol.rootEntryId, sizeof(vol.rootEntryId)) ||
                !writer.writePayload(&vol.rootFrn, sizeof(vol.rootFrn)) ||
                !writer.writePayloadString(vol.rootPath) ||
                !writer.writePayloadString(vol.rootPathLower) ||
                !writer.writePayloadString(vol.driveLetter)) {
                return cleanupFail();
            }
        }

        for (const auto& e : index.entries_) {
            SerializedEntry se{};
            se.id = e.id;
            se.parentId = e.parentId;
            se.nameOffset = e.nameOffset;
            se.nameLen = e.nameLen;
            se.lowerOffset = e.lowerOffset;
            se.lowerLen = e.lowerLen;
            se.extOffset = e.extOffset;
            se.volumeIdx = e.volumeIdx;
            se.flags = e.flags;
            se.reserved = 0;
            se.extHash = e.extHash;
            se.fileRefNum = e.fileRefNum;
            se.fileSize = e.fileSize;
            se.lastWriteTime = e.lastWriteTime;
            if (!writer.writePayload(&se, sizeof(se))) {
                return cleanupFail();
            }
        }

        if (!writer.writePayload(index.nameArena_.data(), index.nameArena_.size()) ||
            !writer.writePayload(index.lowerArena_.data(), index.lowerArena_.size())) {
            return cleanupFail();
        }
    }

    if (!writer.flush()) {
        return cleanupFail();
    }

    hdr.payloadChecksum = writer.checksum();
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(hFile, zero, nullptr, FILE_BEGIN) ||
        !writeAllToFile(hFile, &hdr, sizeof(hdr))) {
        return cleanupFail();
    }

    FlushFileBuffers(hFile);
    CloseHandle(hFile);

    bool moved = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (MoveFileExW(longTmp.c_str(), longDest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) {
            break;
        }
        if (attempt < 5) {
            Sleep(15);
        }
    }
    if (!moved) {
        DeleteFileW(longTmp.c_str());
        return false;
    }
    return true;
}

bool loadIndexCache(
    FileIndex& index,
    const AppSettings& settings,
    const std::wstring& path
) {
    const std::wstring targetPath = path.empty() ? (getDataDir() + L"\\index.bin") : path;
    const std::wstring longPath = toLongPath(targetPath);

    HANDLE hFile = CreateFileW(
        longPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    struct HandleGuard {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~HandleGuard() {
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
            }
        }
    } fileGuard{hFile};

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) ||
        fileSize.QuadPart < static_cast<LONGLONG>(sizeof(CacheHeader))) {
        return false;
    }

    CacheHeader hdr{};
    DWORD hdrRead = 0;
    if (!ReadFile(hFile, &hdr, sizeof(hdr), &hdrRead, nullptr) || hdrRead != sizeof(hdr)) {
        return false;
    }

    if (std::memcmp(hdr.magic, kCacheMagic, 4) != 0 ||
        (hdr.version != kCacheVersion && hdr.version != kCacheVersionV1)) {
        return false;
    }

    if (hdr.settingsFingerprint != computeIndexSettingsFingerprint(settings)) {
        return false;
    }

    const uint64_t totalPayloadBytes = static_cast<uint64_t>(fileSize.QuadPart) - sizeof(CacheHeader);
    if (hdr.volumeCount > 4096u) {
        return false;
    }
    const uint64_t entriesBytes = static_cast<uint64_t>(hdr.entryCount) * sizeof(SerializedEntry);
    if (entriesBytes > totalPayloadBytes ||
        hdr.nameArenaSize > totalPayloadBytes ||
        hdr.lowerArenaSize > totalPayloadBytes ||
        entriesBytes + hdr.nameArenaSize + hdr.lowerArenaSize > totalPayloadBytes) {
        return false;
    }

    StreamCacheReader reader(hFile, totalPayloadBytes);

    std::vector<VolumeInfo> loadedVolumes;
    loadedVolumes.reserve(hdr.volumeCount);

    for (uint32_t i = 0; i < hdr.volumeCount; ++i) {
        VolumeInfo vol;
        uint8_t modeByte = 0;
        if (!reader.readPayload(&vol.idx, sizeof(vol.idx)) ||
            !reader.readPayload(&modeByte, sizeof(modeByte)) ||
            !reader.readPayload(&vol.usnJournalId, sizeof(vol.usnJournalId)) ||
            !reader.readPayload(&vol.nextUsn, sizeof(vol.nextUsn)) ||
            !reader.readPayload(&vol.rootEntryId, sizeof(vol.rootEntryId)) ||
            !reader.readPayload(&vol.rootFrn, sizeof(vol.rootFrn)) ||
            !reader.readPayloadString(vol.rootPath) ||
            !reader.readPayloadString(vol.rootPathLower) ||
            !reader.readPayloadString(vol.driveLetter)) {
            return false;
        }
        vol.idx = static_cast<uint16_t>(i);
        vol.mode = (modeByte == static_cast<uint8_t>(VolumeMode::NTFS))
            ? VolumeMode::NTFS
            : VolumeMode::Crawler;
        loadedVolumes.push_back(std::move(vol));
    }

    std::vector<FileEntry> loadedEntries;
    loadedEntries.resize(hdr.entryCount);
    std::vector<SerializedEntry> seBatch(1024);
    size_t countedActive = 0;
    uint32_t idxBase = 0;

    while (idxBase < hdr.entryCount) {
        const uint32_t countNow = std::min<uint32_t>(1024u, hdr.entryCount - idxBase);
        if (!reader.readPayload(seBatch.data(), static_cast<size_t>(countNow) * sizeof(SerializedEntry))) {
            return false;
        }

        for (uint32_t j = 0; j < countNow; ++j) {
            const uint32_t i = idxBase + j;
            const SerializedEntry& se = seBatch[j];
            if (se.id != i) {
                return false;
            }
            if (se.parentId != UINT32_MAX && se.parentId >= hdr.entryCount) {
                return false;
            }
            if (se.volumeIdx >= hdr.volumeCount) {
                return false;
            }
            if (static_cast<uint64_t>(se.nameOffset) + se.nameLen > hdr.nameArenaSize ||
                se.extOffset > se.lowerLen) {
                return false;
            }
            const bool isLowerFlag = (hdr.version >= kCacheVersion) && ((se.flags & EntryFlags::NameIsLower) != 0);
            if (isLowerFlag) {
                if (se.lowerLen != se.nameLen ||
                    se.lowerOffset != se.nameOffset ||
                    se.extOffset > se.nameLen ||
                    static_cast<uint64_t>(se.lowerOffset) + se.lowerLen > hdr.nameArenaSize) {
                    return false;
                }
            } else {
                if (static_cast<uint64_t>(se.lowerOffset) + se.lowerLen > hdr.lowerArenaSize) {
                    return false;
                }
            }

            FileEntry& e = loadedEntries[i];
            e.id = se.id;
            e.parentId = se.parentId;
            e.nameOffset = se.nameOffset;
            e.nameLen = se.nameLen;
            e.lowerOffset = se.lowerOffset;
            e.lowerLen = se.lowerLen;
            e.extOffset = se.extOffset;
            e.volumeIdx = se.volumeIdx;
            e.flags = (hdr.version == kCacheVersionV1)
                ? static_cast<uint8_t>(se.flags & ~EntryFlags::NameIsLower)
                : se.flags;
            e.extHash = se.extHash;
            e.fileRefNum = se.fileRefNum;
            e.fileSize = se.fileSize;
            e.lastWriteTime = se.lastWriteTime;

            if (!e.isDeleted()) {
                ++countedActive;
            }
        }
        idxBase += countNow;
    }

    std::string loadedNameArena;
    loadedNameArena.resize(static_cast<size_t>(hdr.nameArenaSize));
    if (hdr.nameArenaSize > 0 &&
        !reader.readPayload(loadedNameArena.data(), static_cast<size_t>(hdr.nameArenaSize))) {
        return false;
    }

    std::string loadedLowerArena;
    loadedLowerArena.resize(static_cast<size_t>(hdr.lowerArenaSize));
    if (hdr.lowerArenaSize > 0 &&
        !reader.readPayload(loadedLowerArena.data(), static_cast<size_t>(hdr.lowerArenaSize))) {
        return false;
    }

    if (reader.bytesReadTotal() != totalPayloadBytes || reader.checksum() != hdr.payloadChecksum) {
        return false;
    }

    if (hdr.version == kCacheVersionV1) {
        std::string compactLower;
        compactLower.reserve(loadedLowerArena.size() / 3 + 64);
        for (auto& e : loadedEntries) {
            const std::string_view origName(loadedNameArena.data() + e.nameOffset, e.nameLen);
            const std::string_view lowName(loadedLowerArena.data() + e.lowerOffset, e.lowerLen);
            if (origName == lowName) {
                e.flags |= EntryFlags::NameIsLower;
                e.lowerOffset = e.nameOffset;
                e.lowerLen = e.nameLen;
            } else {
                e.flags &= ~EntryFlags::NameIsLower;
                e.lowerOffset = static_cast<uint32_t>(compactLower.size());
                compactLower.append(lowName);
            }
        }
        loadedLowerArena = std::move(compactLower);
    }

    FileIndex staging;
    staging.volumes_ = std::move(loadedVolumes);
    staging.entries_ = std::move(loadedEntries);
    staging.nameArena_ = std::move(loadedNameArena);
    staging.lowerArena_ = std::move(loadedLowerArena);
    staging.activeCount_.store(countedActive, std::memory_order_release);
    staging.rebuildAuxIndexes();

    std::unique_lock lock(index.mutex);
    index.adoptFrom(std::move(staging));

    return true;
}

} // namespace searcher
