#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace searcher {

struct AppSettings;

namespace EntryFlags {
inline constexpr uint8_t IsDir       = 1 << 0;
inline constexpr uint8_t IsHidden    = 1 << 1;
inline constexpr uint8_t IsSystem    = 1 << 2;
inline constexpr uint8_t HasMeta     = 1 << 3;
inline constexpr uint8_t IsDeleted   = 1 << 4;
inline constexpr uint8_t NameIsLower = 1 << 5;
} // namespace EntryFlags

struct FileEntry {
    uint32_t id = 0;
    uint32_t parentId = UINT32_MAX;
    uint32_t nameOffset = 0;
    uint16_t nameLen = 0;
    uint32_t lowerOffset = 0;
    uint16_t lowerLen = 0;
    uint16_t extOffset = 0; // Offset within lowerName to extension (after '.'), or lowerLen if none
    uint16_t volumeIdx = 0;
    uint8_t flags = 0;
    uint16_t extHash = 0;
    uint64_t fileRefNum = 0;
    int64_t fileSize = -1;
    uint64_t lastWriteTime = 0; // Windows FILETIME (100ns ticks since 1601-01-01)

    bool isDir() const { return (flags & EntryFlags::IsDir) != 0; }
    bool isHidden() const { return (flags & EntryFlags::IsHidden) != 0; }
    bool isSystem() const { return (flags & EntryFlags::IsSystem) != 0; }
    bool hasMeta() const { return (flags & EntryFlags::HasMeta) != 0; }
    bool isDeleted() const { return (flags & EntryFlags::IsDeleted) != 0; }
    bool isNameLower() const { return (flags & EntryFlags::NameIsLower) != 0; }
};

enum class VolumeMode : uint8_t {
    NTFS = 0,
    Crawler = 1
};

struct VolumeInfo {
    uint16_t idx = 0;
    std::string rootPath;       // e.g. "C:\\" or "D:\\Projects"
    std::string rootPathLower;  // e.g. "c:\\" or "d:\\projects"
    std::string driveLetter;    // e.g. "C:"
    VolumeMode mode = VolumeMode::Crawler;
    uint64_t usnJournalId = 0;
    int64_t nextUsn = 0;
    uint32_t rootEntryId = UINT32_MAX;
    uint64_t rootFrn = 0;
};

class FileIndex {
public:
    mutable std::shared_mutex mutex;

    FileIndex() = default;

    void clear();
    void adoptFrom(FileIndex&& other);

    uint16_t addVolume(VolumeInfo info);
    VolumeInfo* getVolumeMut(uint16_t volumeIdx);

    uint32_t addEntry(
        uint32_t parentId,
        uint16_t volumeIdx,
        std::string_view nameUtf8,
        uint8_t flags,
        uint64_t fileRefNum = 0,
        int64_t fileSize = -1,
        uint64_t lastWriteTime = 0
    );

    bool markDeleted(uint32_t id);
    bool updateMetadata(
        uint32_t id,
        int64_t fileSize,
        uint64_t lastWriteTime,
        uint8_t flagsMask = 0,
        uint8_t flagsValue = 0
    );
    bool updateEntryFlags(uint32_t id, uint8_t flagsMask, uint8_t flagsValue);
    bool renameEntry(uint32_t id, uint32_t newParentId, std::string_view newNameUtf8);

    void rebuildDirPathCaches();
    void clearVolumeEntries(uint16_t volumeIdx);
    void compactIfNeeded(double deadRatioThreshold = 0.25);
    void shrinkToFit();

    const std::vector<FileEntry>& entries() const { return entries_; }
    const std::vector<VolumeInfo>& volumes() const { return volumes_; }

    std::string_view getName(uint32_t id) const;
    std::string_view getLowerName(uint32_t id) const;
    std::string_view getLowerExt(uint32_t id) const;

    std::string_view getDirFullPath(uint32_t dirId) const;
    std::string_view getDirLowerPath(uint32_t dirId) const;
    std::string_view getParentPath(uint32_t id) const;
    std::string_view getParentLowerPath(uint32_t id) const;
    uint8_t getParentPathTier(uint32_t id) const;
    std::string getFullPath(uint32_t id) const;

    std::optional<uint32_t> findByFrn(uint16_t volumeIdx, uint64_t frn) const;
    std::optional<uint32_t> findByPathLower(std::string_view lowerPath) const;

    size_t activeCount() const { return activeCount_.load(std::memory_order_acquire); }
    uint64_t epoch() const { return epoch_.load(std::memory_order_acquire); }

private:
    friend bool saveIndexCache(const FileIndex& index, const AppSettings& settings, const std::wstring& path);
    friend bool loadIndexCache(FileIndex& index, const AppSettings& settings, const std::wstring& path);

    struct DirSlice {
        uint32_t fullOff = UINT32_MAX;
        uint32_t lowerOff = 0;
        uint32_t directChildCount = 0;
        uint32_t directSubDirCount = 0;
        uint16_t fullLen = 0;
        uint16_t lowerLen = 0;
        uint8_t pathTier = 0;
    };

    struct FrnHashTable {
        struct Slot {
            uint64_t frn = 0;
            uint32_t id = kHashEmpty;
        };

        std::vector<Slot> slots;
        size_t used = 0;
        size_t tombstones = 0;

        void clear();
        void reserve(size_t expectedCount);
        void rehash(size_t newCap);
        void insert(uint64_t frn, uint32_t id);
        void eraseIfMatch(uint64_t frn, uint32_t expectedId);
        std::optional<uint32_t> find(uint64_t frn) const;
    };

    static constexpr uint32_t kMaxPathDepth = 128;
    static constexpr uint32_t kHashEmpty = UINT32_MAX;
    static constexpr uint32_t kHashTombstone = UINT32_MAX - 1;

    std::vector<FileEntry> entries_;
    std::vector<VolumeInfo> volumes_;

    std::string nameArena_;
    std::string lowerArena_;

    std::string dirFullArena_;
    std::string dirLowerArena_;
    std::vector<uint32_t> entryToDirSlice_;
    std::vector<DirSlice> dirSlices_;
    std::vector<uint32_t> dirIds_;
    size_t dirDeadBytes_ = 0;

    std::vector<FrnHashTable> frnMaps_;

    std::vector<uint32_t> dirPathHashTable_;
    size_t dirHashUsed_ = 0;
    size_t dirHashTombstones_ = 0;

    std::vector<uint32_t> entryPathHashTable_;
    size_t entryHashUsed_ = 0;
    size_t entryHashTombstones_ = 0;

    std::atomic<size_t> activeCount_{0};
    std::atomic<uint64_t> epoch_{0};

    void appendNamePair(
        std::string_view nameUtf8,
        bool isDir,
        uint32_t& outNameOff,
        uint16_t& outNameLen,
        uint32_t& outLowerOff,
        uint16_t& outLowerLen,
        uint16_t& outExtOff,
        uint16_t& outExtHash,
        bool& outIsNameLower
    );

    void cacheSingleDirSlice(uint32_t dirId);
    void rehashDirTable(size_t newCap);
    void insertDirHash(uint32_t dirId);
    void removeDirHash(uint32_t dirId);
    std::optional<uint32_t> lookupDirHash(std::string_view lowerPath) const;

    void rehashEntryTable(size_t newCap);
    void insertEntryHash(uint32_t entryId);
    void removeEntryHash(uint32_t entryId);
    std::optional<uint32_t> lookupEntryHash(uint16_t volumeIdx, uint32_t parentId, std::string_view lowerName) const;

    void rebuildAuxIndexes();
};

} // namespace searcher
