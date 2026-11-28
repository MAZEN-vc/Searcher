#include "index/file_index.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <limits>
#include <queue>
#include <unordered_set>

namespace searcher {

namespace {

uint64_t fnv1a64(std::string_view s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

uint64_t hashEntryKey(uint16_t volumeIdx, uint32_t parentId, std::string_view lowerName) {
    uint64_t h = fnv1a64(lowerName);
    h ^= mix64((static_cast<uint64_t>(volumeIdx) << 32) | parentId);
    return mix64(h);
}

std::string normalizeVolumeRoot(std::string_view path) {
    std::string out(path);
    for (char& c : out) {
        if (c == '/') c = '\\';
    }
    if (out.size() == 2 && out[1] == ':') {
        out.push_back('\\');
        return out;
    }
    while (out.size() > 3 && out.back() == '\\') {
        out.pop_back();
    }
    return out;
}

std::string joinPaths(std::string_view parent, std::string_view child) {
    if (parent.empty()) {
        return std::string(child);
    }
    std::string out;
    if (parent.back() == '\\') {
        out.reserve(parent.size() + child.size());
        out.append(parent);
        out.append(child);
    } else {
        out.reserve(parent.size() + 1 + child.size());
        out.append(parent);
        out.push_back('\\');
        out.append(child);
    }
    return out;
}

uint8_t classifyDirPathTier(std::string_view lowerPath) noexcept {
    uint8_t tier = 0;
    size_t i = 0;
    const size_t n = lowerPath.size();
    if (n >= 2 && lowerPath[1] == ':') {
        i = 2;
        if (i < n && lowerPath[i] == '\\') {
            ++i;
        }
    }
    while (i < n) {
        while (i < n && lowerPath[i] == '\\') {
            ++i;
        }
        if (i >= n) {
            break;
        }
        const size_t sep = lowerPath.find('\\', i);
        const std::string_view seg = (sep == std::string_view::npos)
            ? lowerPath.substr(i)
            : lowerPath.substr(i, sep - i);
        if (!seg.empty()) {
            if (seg.front() == '.' && seg != "." && seg != "..") {
                return 2;
            }
            if (seg == "windows" || seg == "appdata" || seg == "programdata" ||
                seg == "temp" || seg == "tmp" || seg == "cache" || seg == "caches" ||
                seg == "cache_data" || seg == "cacheddata" || seg == "gpucache" ||
                seg == "code cache" || seg == "dawncache" || seg == "shadercache" ||
                seg == "grshadercache" || seg == "crashpad" || seg == "inetcache" ||
                seg == "webcache") {
                return 2;
            }
            if (seg == "program files" || seg == "program files (x86)") {
                tier = 1;
            }
        }
        if (sep == std::string_view::npos) {
            break;
        }
        i = sep + 1;
    }
    return tier;
}

} // namespace

void FileIndex::FrnHashTable::clear() {
    slots.clear();
    slots.shrink_to_fit();
    used = 0;
    tombstones = 0;
}

void FileIndex::FrnHashTable::rehash(size_t newCap) {
    std::vector<Slot> nextSlots(newCap);
    const size_t mask = newCap - 1;
    size_t nextUsed = 0;
    for (const Slot& s : slots) {
        if (s.id == kHashEmpty || s.id == kHashTombstone) {
            continue;
        }
        size_t idx = static_cast<size_t>(mix64(s.frn)) & mask;
        while (nextSlots[idx].id != kHashEmpty) {
            idx = (idx + 1) & mask;
        }
        nextSlots[idx] = s;
        ++nextUsed;
    }
    slots = std::move(nextSlots);
    used = nextUsed;
    tombstones = 0;
}

void FileIndex::FrnHashTable::reserve(size_t expectedCount) {
    if (expectedCount == 0) {
        return;
    }
    size_t cap = 64;
    while (cap * 65 < expectedCount * 100) {
        cap <<= 1;
    }
    if (cap > slots.size()) {
        rehash(cap);
    }
}

void FileIndex::FrnHashTable::insert(uint64_t frn, uint32_t id) {
    if (slots.empty()) {
        rehash(64);
    } else if ((used + tombstones + 1) * 10 >= slots.size() * 7) {
        size_t nextCap = slots.size();
        if (used * 2 >= nextCap) {
            nextCap *= 2;
        }
        rehash(nextCap);
    }

    const size_t mask = slots.size() - 1;
    size_t idx = static_cast<size_t>(mix64(frn)) & mask;
    size_t firstTombstone = SIZE_MAX;

    for (;;) {
        const Slot& s = slots[idx];
        if (s.id == kHashEmpty) {
            const size_t target = (firstTombstone != SIZE_MAX) ? firstTombstone : idx;
            if (target == firstTombstone && tombstones > 0) {
                --tombstones;
            }
            slots[target].frn = frn;
            slots[target].id = id;
            ++used;
            return;
        }
        if (s.id == kHashTombstone) {
            if (firstTombstone == SIZE_MAX) {
                firstTombstone = idx;
            }
        } else if (s.frn == frn) {
            slots[idx].id = id;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

void FileIndex::FrnHashTable::eraseIfMatch(uint64_t frn, uint32_t expectedId) {
    if (slots.empty()) {
        return;
    }
    const size_t mask = slots.size() - 1;
    size_t idx = static_cast<size_t>(mix64(frn)) & mask;
    for (;;) {
        Slot& s = slots[idx];
        if (s.id == kHashEmpty) {
            return;
        }
        if (s.id != kHashTombstone && s.frn == frn) {
            if (s.id == expectedId) {
                s.id = kHashTombstone;
                if (used > 0) --used;
                ++tombstones;
            }
            return;
        }
        idx = (idx + 1) & mask;
    }
}

std::optional<uint32_t> FileIndex::FrnHashTable::find(uint64_t frn) const {
    if (slots.empty()) {
        return std::nullopt;
    }
    const size_t mask = slots.size() - 1;
    size_t idx = static_cast<size_t>(mix64(frn)) & mask;
    for (;;) {
        const Slot& s = slots[idx];
        if (s.id == kHashEmpty) {
            return std::nullopt;
        }
        if (s.id != kHashTombstone && s.frn == frn) {
            return s.id;
        }
        idx = (idx + 1) & mask;
    }
}

void FileIndex::clear() {
    entries_.clear();
    volumes_.clear();
    nameArena_.clear();
    lowerArena_.clear();
    dirFullArena_.clear();
    dirLowerArena_.clear();
    entryToDirSlice_.clear();
    dirSlices_.clear();
    dirIds_.clear();
    dirDeadBytes_ = 0;
    frnMaps_.clear();
    dirPathHashTable_.clear();
    dirHashUsed_ = 0;
    dirHashTombstones_ = 0;
    entryPathHashTable_.clear();
    entryHashUsed_ = 0;
    entryHashTombstones_ = 0;
    activeCount_.store(0, std::memory_order_release);
    epoch_.fetch_add(1, std::memory_order_acq_rel);
}

void FileIndex::adoptFrom(FileIndex&& other) {
    if (this == &other) {
        return;
    }
    entries_ = std::move(other.entries_);
    volumes_ = std::move(other.volumes_);
    nameArena_ = std::move(other.nameArena_);
    lowerArena_ = std::move(other.lowerArena_);
    dirFullArena_ = std::move(other.dirFullArena_);
    dirLowerArena_ = std::move(other.dirLowerArena_);
    entryToDirSlice_ = std::move(other.entryToDirSlice_);
    dirSlices_ = std::move(other.dirSlices_);
    dirIds_ = std::move(other.dirIds_);
    dirDeadBytes_ = other.dirDeadBytes_;
    frnMaps_ = std::move(other.frnMaps_);
    dirPathHashTable_ = std::move(other.dirPathHashTable_);
    dirHashUsed_ = other.dirHashUsed_;
    dirHashTombstones_ = other.dirHashTombstones_;
    entryPathHashTable_ = std::move(other.entryPathHashTable_);
    entryHashUsed_ = other.entryHashUsed_;
    entryHashTombstones_ = other.entryHashTombstones_;
    activeCount_.store(other.activeCount_.load(std::memory_order_relaxed), std::memory_order_release);
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    other.clear();
}

void FileIndex::shrinkToFit() {
    entries_.shrink_to_fit();
    nameArena_.shrink_to_fit();
    lowerArena_.shrink_to_fit();
    dirFullArena_.shrink_to_fit();
    dirLowerArena_.shrink_to_fit();
    dirSlices_.shrink_to_fit();
    entryToDirSlice_.shrink_to_fit();
    dirIds_.shrink_to_fit();
}

uint16_t FileIndex::addVolume(VolumeInfo info) {
    const uint16_t idx = static_cast<uint16_t>(volumes_.size());
    info.idx = idx;
    info.rootPath = normalizeVolumeRoot(info.rootPath);
    info.rootPathLower = toLowerUtf8(info.rootPath);
    if (info.driveLetter.empty() && info.rootPath.size() >= 2 && info.rootPath[1] == ':') {
        char ch = info.rootPath[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
        info.driveLetter = { ch, ':' };
    }
    volumes_.push_back(std::move(info));
    frnMaps_.emplace_back();
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    return idx;
}

VolumeInfo* FileIndex::getVolumeMut(uint16_t volumeIdx) {
    if (volumeIdx >= volumes_.size()) {
        return nullptr;
    }
    return &volumes_[volumeIdx];
}

void FileIndex::appendNamePair(
    std::string_view nameUtf8,
    bool isDir,
    uint32_t& outNameOff,
    uint16_t& outNameLen,
    uint32_t& outLowerOff,
    uint16_t& outLowerLen,
    uint16_t& outExtOff,
    uint16_t& outExtHash,
    bool& outIsNameLower
) {
    const size_t clampedNameLen = std::min<size_t>(nameUtf8.size(), std::numeric_limits<uint16_t>::max());
    const std::string_view clampedName = nameUtf8.substr(0, clampedNameLen);

    outNameOff = static_cast<uint32_t>(nameArena_.size());
    outNameLen = static_cast<uint16_t>(clampedName.size());
    nameArena_.append(clampedName);

    bool isLowerAscii = true;
    for (unsigned char c : clampedName) {
        if (c >= 0x80u || (c >= 'A' && c <= 'Z')) {
            isLowerAscii = false;
            break;
        }
    }

    std::string lowerBuf;
    std::string_view lowerView;
    if (isLowerAscii) {
        outIsNameLower = true;
        outLowerOff = outNameOff;
        outLowerLen = outNameLen;
        lowerView = std::string_view(nameArena_.data() + outNameOff, outNameLen);
    } else {
        lowerBuf = toLowerUtf8(clampedName);
        const size_t clampedLowerLen = std::min<size_t>(lowerBuf.size(), std::numeric_limits<uint16_t>::max());
        const std::string_view candView(lowerBuf.data(), clampedLowerLen);
        if (candView == clampedName) {
            outIsNameLower = true;
            outLowerOff = outNameOff;
            outLowerLen = outNameLen;
            lowerView = std::string_view(nameArena_.data() + outNameOff, outNameLen);
        } else {
            outIsNameLower = false;
            outLowerOff = static_cast<uint32_t>(lowerArena_.size());
            outLowerLen = static_cast<uint16_t>(candView.size());
            lowerArena_.append(candView);
            lowerView = std::string_view(lowerArena_.data() + outLowerOff, outLowerLen);
        }
    }

    if (isDir) {
        outExtOff = outLowerLen;
        outExtHash = 0;
    } else {
        const size_t dotPos = lowerView.rfind('.');
        if (dotPos != std::string_view::npos && dotPos > 0 && dotPos + 1 < lowerView.size()) {
            outExtOff = static_cast<uint16_t>(dotPos + 1);
            outExtHash = hashExtLower(lowerView.substr(outExtOff));
        } else {
            outExtOff = outLowerLen;
            outExtHash = 0;
        }
    }
}

uint32_t FileIndex::addEntry(
    uint32_t parentId,
    uint16_t volumeIdx,
    std::string_view nameUtf8,
    uint8_t flags,
    uint64_t fileRefNum,
    int64_t fileSize,
    uint64_t lastWriteTime
) {
    const uint32_t id = static_cast<uint32_t>(entries_.size());
    FileEntry e;
    e.id = id;
    e.parentId = parentId;
    e.volumeIdx = volumeIdx;
    e.flags = flags;
    e.fileRefNum = fileRefNum;
    e.fileSize = fileSize;
    e.lastWriteTime = lastWriteTime;

    bool isNameLower = false;
    appendNamePair(
        nameUtf8,
        e.isDir(),
        e.nameOffset,
        e.nameLen,
        e.lowerOffset,
        e.lowerLen,
        e.extOffset,
        e.extHash,
        isNameLower
    );
    if (isNameLower) {
        e.flags |= EntryFlags::NameIsLower;
    } else {
        e.flags &= ~EntryFlags::NameIsLower;
    }

    entries_.push_back(e);
    entryToDirSlice_.push_back(UINT32_MAX);

    if (!e.isDeleted()) {
        activeCount_.fetch_add(1, std::memory_order_acq_rel);
        if (parentId < entryToDirSlice_.size()) {
            const uint32_t pSlice = entryToDirSlice_[parentId];
            if (pSlice < dirSlices_.size() && dirSlices_[pSlice].fullOff != UINT32_MAX) {
                ++dirSlices_[pSlice].directChildCount;
                if (e.isDir()) {
                    ++dirSlices_[pSlice].directSubDirCount;
                }
            }
        }
        if (fileRefNum != 0 && volumeIdx < frnMaps_.size()) {
            frnMaps_[volumeIdx].insert(fileRefNum, id);
        }
        insertEntryHash(id);
        if (e.isDir()) {
            dirIds_.push_back(id);
            cacheSingleDirSlice(id);
        }
    }

    epoch_.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

bool FileIndex::markDeleted(uint32_t id) {
    if (id >= entries_.size() || entries_[id].isDeleted()) {
        return false;
    }

    const uint32_t topParentId = entries_[id].parentId;
    const bool deletingDir = entries_[id].isDir();

    bool rootHadValidSlice = false;
    uint32_t rootDirectChildren = 0;
    uint32_t rootDirectSubDirs = 0;
    if (deletingDir && id < entryToDirSlice_.size()) {
        const uint32_t sIdx = entryToDirSlice_[id];
        if (sIdx < dirSlices_.size() && dirSlices_[sIdx].fullOff != UINT32_MAX) {
            rootHadValidSlice = true;
            rootDirectChildren = dirSlices_[sIdx].directChildCount;
            rootDirectSubDirs = dirSlices_[sIdx].directSubDirCount;
        }
    }

    if (topParentId < entryToDirSlice_.size() && !entries_[topParentId].isDeleted()) {
        const uint32_t psIdx = entryToDirSlice_[topParentId];
        if (psIdx < dirSlices_.size() && dirSlices_[psIdx].fullOff != UINT32_MAX) {
            if (dirSlices_[psIdx].directChildCount > 0) {
                --dirSlices_[psIdx].directChildCount;
            }
            if (deletingDir && dirSlices_[psIdx].directSubDirCount > 0) {
                --dirSlices_[psIdx].directSubDirCount;
            }
        }
    }

    auto markOne = [&](uint32_t targetId) {
        FileEntry& e = entries_[targetId];
        if (e.isDeleted()) return;
        if (e.isDir()) {
            removeDirHash(targetId);
            if (targetId < entryToDirSlice_.size()) {
                const uint32_t sIdx = entryToDirSlice_[targetId];
                if (sIdx < dirSlices_.size() && dirSlices_[sIdx].fullOff != UINT32_MAX) {
                    dirDeadBytes_ += dirSlices_[sIdx].fullLen;
                    dirSlices_[sIdx].fullOff = UINT32_MAX;
                }
                entryToDirSlice_[targetId] = UINT32_MAX;
            }
        }
        removeEntryHash(targetId);
        if (e.fileRefNum != 0 && e.volumeIdx < frnMaps_.size()) {
            frnMaps_[e.volumeIdx].eraseIfMatch(e.fileRefNum, targetId);
        }
        e.flags |= EntryFlags::IsDeleted;
        const size_t curActive = activeCount_.load(std::memory_order_relaxed);
        if (curActive > 0) {
            activeCount_.store(curActive - 1, std::memory_order_release);
        }
    };

    markOne(id);

    if (deletingDir) {
        if (rootHadValidSlice && rootDirectChildren == 0) {
            epoch_.fetch_add(1, std::memory_order_acq_rel);
            return true;
        }
        if (rootHadValidSlice && rootDirectSubDirs == 0) {
            uint32_t remaining = rootDirectChildren;
            for (uint32_t i = 0; i < entries_.size() && remaining > 0; ++i) {
                const FileEntry& cur = entries_[i];
                if (!cur.isDeleted() && cur.parentId == id) {
                    markOne(i);
                    --remaining;
                }
            }
            epoch_.fetch_add(1, std::memory_order_acq_rel);
            return true;
        }

        // General nested directory deletion: O(numDirs) memoized ancestor check + at most 1 entry pass
        std::vector<uint8_t> dirMark(entries_.size(), 0); // 0=unknown, 1=visiting, 2=keep, 3=delete
        dirMark[id] = 3;
        std::vector<uint32_t> chain;
        chain.reserve(kMaxPathDepth);

        for (uint32_t did : dirIds_) {
            if (did >= entries_.size() || entries_[did].isDeleted() || dirMark[did] != 0) {
                continue;
            }
            chain.clear();
            uint32_t cur = did;
            uint8_t result = 2;
            for (uint32_t step = 0; step < kMaxPathDepth && cur != UINT32_MAX && cur < entries_.size(); ++step) {
                if (dirMark[cur] == 3) {
                    result = 3;
                    break;
                }
                if (dirMark[cur] == 2 || dirMark[cur] == 1 || entries_[cur].isDeleted()) {
                    result = 2;
                    break;
                }
                dirMark[cur] = 1;
                chain.push_back(cur);
                cur = entries_[cur].parentId;
            }
            for (uint32_t c : chain) {
                dirMark[c] = result;
            }
        }

        bool allHadValidSlices = rootHadValidSlice;
        uint64_t expectedNonDirChildren = rootHadValidSlice
            ? (rootDirectChildren >= rootDirectSubDirs ? rootDirectChildren - rootDirectSubDirs : 0)
            : 0;

        for (uint32_t did : dirIds_) {
            if (did >= entries_.size() || entries_[did].isDeleted() || dirMark[did] != 3) {
                continue;
            }
            if (did < entryToDirSlice_.size()) {
                const uint32_t sIdx = entryToDirSlice_[did];
                if (sIdx < dirSlices_.size() && dirSlices_[sIdx].fullOff != UINT32_MAX) {
                    const DirSlice& sl = dirSlices_[sIdx];
                    expectedNonDirChildren += (sl.directChildCount >= sl.directSubDirCount)
                        ? (sl.directChildCount - sl.directSubDirCount)
                        : 0;
                } else {
                    allHadValidSlices = false;
                }
            } else {
                allHadValidSlices = false;
            }
            markOne(did);
        }

        if (!allHadValidSlices || expectedNonDirChildren > 0) {
            for (uint32_t i = 0; i < entries_.size(); ++i) {
                const FileEntry& cur = entries_[i];
                if (cur.isDeleted()) continue;
                if (cur.parentId != UINT32_MAX && cur.parentId < dirMark.size() && dirMark[cur.parentId] == 3) {
                    markOne(i);
                    if (allHadValidSlices && !cur.isDir() && --expectedNonDirChildren == 0) {
                        break;
                    }
                }
            }
        }
    }

    epoch_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool FileIndex::updateMetadata(
    uint32_t id,
    int64_t fileSize,
    uint64_t lastWriteTime,
    uint8_t flagsMask,
    uint8_t flagsValue
) {
    if (id >= entries_.size() || entries_[id].isDeleted()) {
        return false;
    }
    FileEntry& e = entries_[id];
    e.fileSize = fileSize;
    e.lastWriteTime = lastWriteTime;
    if (flagsMask != 0) {
        e.flags = static_cast<uint8_t>((e.flags & ~flagsMask) | (flagsValue & flagsMask));
    }
    e.flags |= EntryFlags::HasMeta;
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool FileIndex::updateEntryFlags(uint32_t id, uint8_t flagsMask, uint8_t flagsValue) {
    if (id >= entries_.size() || entries_[id].isDeleted()) {
        return false;
    }
    FileEntry& e = entries_[id];
    const uint8_t nextFlags = static_cast<uint8_t>((e.flags & ~flagsMask) | (flagsValue & flagsMask));
    if (nextFlags != e.flags) {
        e.flags = nextFlags;
        epoch_.fetch_add(1, std::memory_order_acq_rel);
    }
    return true;
}

bool FileIndex::renameEntry(uint32_t id, uint32_t newParentId, std::string_view newNameUtf8) {
    if (id >= entries_.size() || entries_[id].isDeleted()) {
        return false;
    }

    removeEntryHash(id);

    const uint32_t oldParentId = entries_[id].parentId;
    const bool isDir = entries_[id].isDir();
    if (oldParentId != newParentId) {
        if (oldParentId < entryToDirSlice_.size() && !entries_[oldParentId].isDeleted()) {
            const uint32_t oldPSlice = entryToDirSlice_[oldParentId];
            if (oldPSlice < dirSlices_.size() && dirSlices_[oldPSlice].fullOff != UINT32_MAX) {
                if (dirSlices_[oldPSlice].directChildCount > 0) {
                    --dirSlices_[oldPSlice].directChildCount;
                }
                if (isDir && dirSlices_[oldPSlice].directSubDirCount > 0) {
                    --dirSlices_[oldPSlice].directSubDirCount;
                }
            }
        }
        if (newParentId < entryToDirSlice_.size() && !entries_[newParentId].isDeleted()) {
            const uint32_t newPSlice = entryToDirSlice_[newParentId];
            if (newPSlice < dirSlices_.size() && dirSlices_[newPSlice].fullOff != UINT32_MAX) {
                ++dirSlices_[newPSlice].directChildCount;
                if (isDir) {
                    ++dirSlices_[newPSlice].directSubDirCount;
                }
            }
        }
    }

    if (isDir) {
        removeDirHash(id);
        if (id < entryToDirSlice_.size()) {
            const uint32_t sIdx = entryToDirSlice_[id];
            if (sIdx < dirSlices_.size() && dirSlices_[sIdx].fullOff != UINT32_MAX) {
                dirDeadBytes_ += dirSlices_[sIdx].fullLen;
            }
        }
    }

    {
        FileEntry& e = entries_[id];
        e.parentId = newParentId;
        bool isNameLower = false;
        appendNamePair(
            newNameUtf8,
            isDir,
            e.nameOffset,
            e.nameLen,
            e.lowerOffset,
            e.lowerLen,
            e.extOffset,
            e.extHash,
            isNameLower
        );
        if (isNameLower) {
            e.flags |= EntryFlags::NameIsLower;
        } else {
            e.flags &= ~EntryFlags::NameIsLower;
        }
    }

    insertEntryHash(id);

    if (!isDir) {
        epoch_.fetch_add(1, std::memory_order_acq_rel);
        return true;
    }

    auto hasValidSlice = [&](uint32_t dirId) -> bool {
        if (dirId >= entryToDirSlice_.size()) return false;
        const uint32_t sIdx = entryToDirSlice_[dirId];
        return sIdx < dirSlices_.size() && dirSlices_[sIdx].fullOff != UINT32_MAX;
    };

    bool needFullRebuild = false;
    if (dirDeadBytes_ > dirFullArena_.size() / 2 && dirFullArena_.size() > 65536) {
        needFullRebuild = true;
    } else if (newParentId != UINT32_MAX && !hasValidSlice(newParentId)) {
        needFullRebuild = true;
    } else {
        uint32_t cur = newParentId;
        uint32_t depth = 0;
        while (cur != UINT32_MAX && cur < entries_.size()) {
            if (cur == id || depth >= kMaxPathDepth ||
                entries_[cur].isDeleted() || !entries_[cur].isDir()) {
                needFullRebuild = true;
                break;
            }
            cur = entries_[cur].parentId;
            ++depth;
        }
    }

    if (needFullRebuild) {
        rebuildDirPathCaches();
        return true;
    }

    cacheSingleDirSlice(id);
    if (!hasValidSlice(id)) {
        rebuildDirPathCaches();
        return true;
    }

    if (dirSlices_[entryToDirSlice_[id]].directSubDirCount == 0) {
        epoch_.fetch_add(1, std::memory_order_acq_rel);
        return true;
    }

    std::vector<uint32_t> frontier = { id };
    std::vector<uint32_t> nextFrontier;
    std::unordered_set<uint32_t> frontierSet;
    size_t totalUpdated = 1;
    const size_t maxIncremental = std::max<size_t>(64, dirIds_.size() / 4);

    for (uint32_t depth = 0; depth < kMaxPathDepth && !frontier.empty(); ++depth) {
        nextFrontier.clear();
        if (frontier.size() <= 8) {
            for (uint32_t did : dirIds_) {
                if (did >= entries_.size() || entries_[did].isDeleted()) continue;
                const uint32_t pid = entries_[did].parentId;
                for (uint32_t f : frontier) {
                    if (pid == f) {
                        nextFrontier.push_back(did);
                        break;
                    }
                }
            }
        } else {
            frontierSet.clear();
            frontierSet.insert(frontier.begin(), frontier.end());
            for (uint32_t did : dirIds_) {
                if (did >= entries_.size() || entries_[did].isDeleted()) continue;
                if (frontierSet.count(entries_[did].parentId) > 0) {
                    nextFrontier.push_back(did);
                }
            }
        }

        if (nextFrontier.empty()) {
            break;
        }
        totalUpdated += nextFrontier.size();
        if (totalUpdated > maxIncremental) {
            rebuildDirPathCaches();
            return true;
        }
        for (uint32_t did : nextFrontier) {
            removeDirHash(did);
            if (did < entryToDirSlice_.size()) {
                const uint32_t sIdx = entryToDirSlice_[did];
                if (sIdx < dirSlices_.size() && dirSlices_[sIdx].fullOff != UINT32_MAX) {
                    dirDeadBytes_ += dirSlices_[sIdx].fullLen;
                }
            }
            cacheSingleDirSlice(did);
            if (!hasValidSlice(did)) {
                rebuildDirPathCaches();
                return true;
            }
        }
        frontier.swap(nextFrontier);
    }

    epoch_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

void FileIndex::cacheSingleDirSlice(uint32_t dirId) {
    if (dirId >= entries_.size() || dirId >= entryToDirSlice_.size()) return;
    const FileEntry& e = entries_[dirId];
    if (!e.isDir() || e.isDeleted()) return;

    std::string_view parentFull;
    std::string_view parentLower;
    if (e.parentId == UINT32_MAX) {
        if (e.volumeIdx >= volumes_.size()) return;
        parentFull = volumes_[e.volumeIdx].rootPath;
        parentLower = volumes_[e.volumeIdx].rootPathLower;
    } else {
        if (e.parentId >= entryToDirSlice_.size()) {
            return;
        }
        const uint32_t pSliceIdx = entryToDirSlice_[e.parentId];
        if (pSliceIdx >= dirSlices_.size() || dirSlices_[pSliceIdx].fullOff == UINT32_MAX) {
            return;
        }
        const DirSlice& ps = dirSlices_[pSliceIdx];
        parentFull = std::string_view(dirFullArena_.data() + ps.fullOff, ps.fullLen);
        parentLower = std::string_view(dirLowerArena_.data() + ps.lowerOff, ps.lowerLen);
    }

    const std::string fullStr = joinPaths(parentFull, getName(dirId));
    const std::string lowerStr = joinPaths(parentLower, getLowerName(dirId));

    const size_t fullLen = std::min<size_t>(fullStr.size(), std::numeric_limits<uint16_t>::max());
    const size_t lowerLen = std::min<size_t>(lowerStr.size(), std::numeric_limits<uint16_t>::max());

    uint32_t sliceIdx = entryToDirSlice_[dirId];
    uint32_t prevChildren = 0;
    uint32_t prevSubDirs = 0;
    if (sliceIdx != UINT32_MAX && sliceIdx < dirSlices_.size()) {
        prevChildren = dirSlices_[sliceIdx].directChildCount;
        prevSubDirs = dirSlices_[sliceIdx].directSubDirCount;
    } else {
        sliceIdx = static_cast<uint32_t>(dirSlices_.size());
        dirSlices_.emplace_back();
        entryToDirSlice_[dirId] = sliceIdx;
    }

    DirSlice& slice = dirSlices_[sliceIdx];
    slice.fullOff = static_cast<uint32_t>(dirFullArena_.size());
    slice.fullLen = static_cast<uint16_t>(fullLen);
    dirFullArena_.append(fullStr.data(), fullLen);

    slice.lowerOff = static_cast<uint32_t>(dirLowerArena_.size());
    slice.lowerLen = static_cast<uint16_t>(lowerLen);
    dirLowerArena_.append(lowerStr.data(), lowerLen);
    slice.pathTier = classifyDirPathTier(std::string_view(lowerStr.data(), lowerLen));
    slice.directChildCount = prevChildren;
    slice.directSubDirCount = prevSubDirs;

    insertDirHash(dirId);
}

void FileIndex::rebuildDirPathCaches() {
    dirFullArena_.clear();
    dirLowerArena_.clear();
    dirSlices_.clear();
    entryToDirSlice_.assign(entries_.size(), UINT32_MAX);
    dirIds_.clear();
    dirDeadBytes_ = 0;
    dirPathHashTable_.clear();
    dirHashUsed_ = 0;
    dirHashTombstones_ = 0;

    size_t liveDirCount = 0;
    for (const auto& e : entries_) {
        if (e.isDir() && !e.isDeleted()) {
            ++liveDirCount;
        }
    }
    if (liveDirCount > 0) {
        dirIds_.reserve(liveDirCount);
        dirSlices_.reserve(liveDirCount);
        dirFullArena_.reserve(liveDirCount * 48);
        dirLowerArena_.reserve(liveDirCount * 48);
        size_t cap = 64;
        while (cap * 65 < liveDirCount * 100) cap <<= 1;
        dirPathHashTable_.assign(cap, kHashEmpty);
    }

    std::vector<uint8_t> state(entries_.size(), 0); // 0=unvisited, 1=visiting, 2=done
    std::vector<uint32_t> chain;
    chain.reserve(kMaxPathDepth);

    for (uint32_t i = 0; i < entries_.size(); ++i) {
        if (!entries_[i].isDir() || entries_[i].isDeleted()) {
            continue;
        }
        dirIds_.push_back(i);
        if (state[i] == 2) {
            continue;
        }

        chain.clear();
        uint32_t cur = i;
        bool forcedRootFallback = false;

        while (cur != UINT32_MAX && cur < entries_.size()) {
            if (state[cur] == 2) {
                break;
            }
            if (state[cur] == 1 || chain.size() >= kMaxPathDepth) {
                forcedRootFallback = true;
                break;
            }
            if (!entries_[cur].isDir() || entries_[cur].isDeleted()) {
                forcedRootFallback = true;
                break;
            }
            state[cur] = 1;
            chain.push_back(cur);
            cur = entries_[cur].parentId;
        }

        // Resolve from topmost ancestor down to i
        for (size_t k = chain.size(); k-- > 0;) {
            const uint32_t nodeId = chain[k];
            const FileEntry& node = entries_[nodeId];

            std::string_view pFull;
            std::string_view pLower;

            const bool isChainTop = (k == chain.size() - 1);
            const uint32_t pSliceIdx =
                (node.parentId < entryToDirSlice_.size()) ? entryToDirSlice_[node.parentId] : UINT32_MAX;
            if ((isChainTop && (forcedRootFallback || node.parentId == UINT32_MAX)) ||
                node.parentId >= entries_.size() ||
                entries_[node.parentId].isDeleted() ||
                !entries_[node.parentId].isDir() ||
                pSliceIdx >= dirSlices_.size() ||
                dirSlices_[pSliceIdx].fullOff == UINT32_MAX) {
                if (node.volumeIdx < volumes_.size()) {
                    pFull = volumes_[node.volumeIdx].rootPath;
                    pLower = volumes_[node.volumeIdx].rootPathLower;
                }
            } else {
                const DirSlice& ps = dirSlices_[pSliceIdx];
                pFull = std::string_view(dirFullArena_.data() + ps.fullOff, ps.fullLen);
                pLower = std::string_view(dirLowerArena_.data() + ps.lowerOff, ps.lowerLen);
            }

            const std::string fullStr = joinPaths(pFull, getName(nodeId));
            const std::string lowerStr = joinPaths(pLower, getLowerName(nodeId));

            const size_t fullLen = std::min<size_t>(fullStr.size(), std::numeric_limits<uint16_t>::max());
            const size_t lowerLen = std::min<size_t>(lowerStr.size(), std::numeric_limits<uint16_t>::max());

            DirSlice slice;
            slice.fullOff = static_cast<uint32_t>(dirFullArena_.size());
            slice.fullLen = static_cast<uint16_t>(fullLen);
            dirFullArena_.append(fullStr.data(), fullLen);

            slice.lowerOff = static_cast<uint32_t>(dirLowerArena_.size());
            slice.lowerLen = static_cast<uint16_t>(lowerLen);
            dirLowerArena_.append(lowerStr.data(), lowerLen);
            slice.pathTier = classifyDirPathTier(std::string_view(lowerStr.data(), lowerLen));

            const uint32_t sliceIdx = static_cast<uint32_t>(dirSlices_.size());
            dirSlices_.push_back(slice);
            entryToDirSlice_[nodeId] = sliceIdx;
            state[nodeId] = 2;
            insertDirHash(nodeId);
        }
    }

    // Populate directChildCount & directSubDirCount across all cached directories
    for (const auto& e : entries_) {
        if (e.isDeleted() || e.parentId == UINT32_MAX || e.parentId >= entryToDirSlice_.size()) {
            continue;
        }
        const uint32_t pSlice = entryToDirSlice_[e.parentId];
        if (pSlice < dirSlices_.size() && dirSlices_[pSlice].fullOff != UINT32_MAX) {
            ++dirSlices_[pSlice].directChildCount;
            if (e.isDir()) {
                ++dirSlices_[pSlice].directSubDirCount;
            }
        }
    }

    shrinkToFit();
    epoch_.fetch_add(1, std::memory_order_acq_rel);
}

void FileIndex::clearVolumeEntries(uint16_t volumeIdx) {
    if (volumeIdx >= volumes_.size()) {
        return;
    }
    size_t curActive = activeCount_.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].volumeIdx == volumeIdx && !entries_[i].isDeleted()) {
            entries_[i].flags |= EntryFlags::IsDeleted;
            if (curActive > 0) --curActive;
        }
    }
    activeCount_.store(curActive, std::memory_order_release);
    if (volumeIdx < frnMaps_.size()) {
        frnMaps_[volumeIdx].clear();
    }
    compactIfNeeded(0.0);
}

void FileIndex::compactIfNeeded(double deadRatioThreshold) {
    if (entries_.empty()) {
        return;
    }
    const size_t curActive = activeCount_.load(std::memory_order_relaxed);
    const size_t deadCount = (entries_.size() > curActive) ? (entries_.size() - curActive) : 0;
    if (deadCount == 0) {
        return;
    }
    if (deadRatioThreshold > 0.0) {
        if (entries_.size() < 1000 ||
            static_cast<double>(deadCount) < static_cast<double>(entries_.size()) * deadRatioThreshold) {
            return;
        }
    }

    std::vector<uint32_t> oldToNew(entries_.size(), UINT32_MAX);
    std::vector<FileEntry> newEntries;
    newEntries.reserve(curActive);

    std::string newNameArena;
    std::string newLowerArena;
    newNameArena.reserve(nameArena_.size());
    newLowerArena.reserve(lowerArena_.size());

    for (uint32_t oldId = 0; oldId < entries_.size(); ++oldId) {
        if (entries_[oldId].isDeleted()) {
            continue;
        }
        oldToNew[oldId] = static_cast<uint32_t>(newEntries.size());
        FileEntry copy = entries_[oldId];
        copy.id = oldToNew[oldId];

        const std::string_view origName = getName(oldId);
        copy.nameOffset = static_cast<uint32_t>(newNameArena.size());
        copy.nameLen = static_cast<uint16_t>(origName.size());
        newNameArena.append(origName);

        if (copy.isNameLower()) {
            copy.lowerOffset = copy.nameOffset;
            copy.lowerLen = copy.nameLen;
        } else {
            const std::string_view lowName = getLowerName(oldId);
            copy.lowerOffset = static_cast<uint32_t>(newLowerArena.size());
            copy.lowerLen = static_cast<uint16_t>(lowName.size());
            newLowerArena.append(lowName);
        }

        newEntries.push_back(copy);
    }

    for (auto& e : newEntries) {
        if (e.parentId != UINT32_MAX) {
            if (e.parentId < oldToNew.size() && oldToNew[e.parentId] != UINT32_MAX) {
                e.parentId = oldToNew[e.parentId];
            } else {
                e.parentId = UINT32_MAX;
            }
        }
    }

    for (auto& vol : volumes_) {
        if (vol.rootEntryId != UINT32_MAX) {
            if (vol.rootEntryId < oldToNew.size() && oldToNew[vol.rootEntryId] != UINT32_MAX) {
                vol.rootEntryId = oldToNew[vol.rootEntryId];
            } else {
                vol.rootEntryId = UINT32_MAX;
            }
        }
    }

    entries_ = std::move(newEntries);
    nameArena_ = std::move(newNameArena);
    lowerArena_ = std::move(newLowerArena);
    activeCount_.store(entries_.size(), std::memory_order_release);

    rebuildAuxIndexes();
}

void FileIndex::rebuildAuxIndexes() {
    for (auto& m : frnMaps_) {
        m.clear();
    }
    if (frnMaps_.size() < volumes_.size()) {
        frnMaps_.resize(volumes_.size());
    }

    std::vector<size_t> frnCounts(volumes_.size(), 0);
    for (const auto& e : entries_) {
        if (!e.isDeleted() && e.fileRefNum != 0 && e.volumeIdx < frnCounts.size()) {
            ++frnCounts[e.volumeIdx];
        }
    }
    for (size_t v = 0; v < volumes_.size(); ++v) {
        if (frnCounts[v] > 0) {
            frnMaps_[v].reserve(frnCounts[v]);
        }
    }

    entryPathHashTable_.clear();
    entryHashUsed_ = 0;
    entryHashTombstones_ = 0;
    const size_t curActive = activeCount_.load(std::memory_order_relaxed);
    if (!entries_.empty()) {
        size_t cap = 64;
        while (cap * 65 < curActive * 100) cap <<= 1;
        entryPathHashTable_.assign(cap, kHashEmpty);
    }

    for (uint32_t i = 0; i < entries_.size(); ++i) {
        const FileEntry& e = entries_[i];
        if (e.isDeleted()) continue;
        if (e.fileRefNum != 0 && e.volumeIdx < frnMaps_.size()) {
            frnMaps_[e.volumeIdx].insert(e.fileRefNum, i);
        }
        insertEntryHash(i);
    }

    rebuildDirPathCaches();
}

std::string_view FileIndex::getName(uint32_t id) const {
    if (id >= entries_.size()) return {};
    const FileEntry& e = entries_[id];
    if (e.nameOffset + e.nameLen > nameArena_.size()) return {};
    return std::string_view(nameArena_.data() + e.nameOffset, e.nameLen);
}

std::string_view FileIndex::getLowerName(uint32_t id) const {
    if (id >= entries_.size()) return {};
    const FileEntry& e = entries_[id];
    if (e.isNameLower()) {
        if (e.nameOffset + e.nameLen > nameArena_.size()) return {};
        return std::string_view(nameArena_.data() + e.nameOffset, e.nameLen);
    }
    if (e.lowerOffset + e.lowerLen > lowerArena_.size()) return {};
    return std::string_view(lowerArena_.data() + e.lowerOffset, e.lowerLen);
}

std::string_view FileIndex::getLowerExt(uint32_t id) const {
    if (id >= entries_.size()) return {};
    const FileEntry& e = entries_[id];
    if (e.extOffset >= e.lowerLen) return {};
    if (e.isNameLower()) {
        if (e.extOffset >= e.nameLen ||
            static_cast<size_t>(e.nameOffset) + e.nameLen > nameArena_.size()) {
            return {};
        }
        return std::string_view(
            nameArena_.data() + e.nameOffset + e.extOffset,
            static_cast<size_t>(e.nameLen - e.extOffset)
        );
    }
    if (static_cast<size_t>(e.lowerOffset) + e.lowerLen > lowerArena_.size()) return {};
    return std::string_view(
        lowerArena_.data() + e.lowerOffset + e.extOffset,
        static_cast<size_t>(e.lowerLen - e.extOffset)
    );
}

std::string_view FileIndex::getDirFullPath(uint32_t dirId) const {
    if (dirId >= entryToDirSlice_.size()) return {};
    const uint32_t sliceIdx = entryToDirSlice_[dirId];
    if (sliceIdx >= dirSlices_.size()) return {};
    const DirSlice& s = dirSlices_[sliceIdx];
    if (s.fullOff == UINT32_MAX || s.fullOff + s.fullLen > dirFullArena_.size()) {
        return {};
    }
    return std::string_view(dirFullArena_.data() + s.fullOff, s.fullLen);
}

std::string_view FileIndex::getDirLowerPath(uint32_t dirId) const {
    if (dirId >= entryToDirSlice_.size()) return {};
    const uint32_t sliceIdx = entryToDirSlice_[dirId];
    if (sliceIdx >= dirSlices_.size()) return {};
    const DirSlice& s = dirSlices_[sliceIdx];
    if (s.fullOff == UINT32_MAX || s.lowerOff + s.lowerLen > dirLowerArena_.size()) {
        return {};
    }
    return std::string_view(dirLowerArena_.data() + s.lowerOff, s.lowerLen);
}

std::string_view FileIndex::getParentPath(uint32_t id) const {
    if (id >= entries_.size()) return {};
    const FileEntry& e = entries_[id];
    if (e.parentId == UINT32_MAX) {
        if (e.volumeIdx < volumes_.size()) {
            return volumes_[e.volumeIdx].rootPath;
        }
        return {};
    }
    const std::string_view cached = getDirFullPath(e.parentId);
    if (!cached.empty()) {
        return cached;
    }
    if (e.volumeIdx < volumes_.size()) {
        return volumes_[e.volumeIdx].rootPath;
    }
    return {};
}

std::string_view FileIndex::getParentLowerPath(uint32_t id) const {
    if (id >= entries_.size()) return {};
    const FileEntry& e = entries_[id];
    if (e.parentId == UINT32_MAX) {
        if (e.volumeIdx < volumes_.size()) {
            return volumes_[e.volumeIdx].rootPathLower;
        }
        return {};
    }
    const std::string_view cached = getDirLowerPath(e.parentId);
    if (!cached.empty()) {
        return cached;
    }
    if (e.volumeIdx < volumes_.size()) {
        return volumes_[e.volumeIdx].rootPathLower;
    }
    return {};
}

uint8_t FileIndex::getParentPathTier(uint32_t id) const {
    if (id >= entries_.size()) return 0;
    const FileEntry& e = entries_[id];
    if (e.parentId == UINT32_MAX || e.parentId >= entryToDirSlice_.size()) {
        return 0;
    }
    const uint32_t sliceIdx = entryToDirSlice_[e.parentId];
    if (sliceIdx >= dirSlices_.size()) {
        return 0;
    }
    const DirSlice& s = dirSlices_[sliceIdx];
    if (s.fullOff == UINT32_MAX) {
        return 0;
    }
    return s.pathTier;
}

std::string FileIndex::getFullPath(uint32_t id) const {
    if (id >= entries_.size()) return {};
    const FileEntry& e = entries_[id];
    if (e.isDir()) {
        const std::string_view cached = getDirFullPath(id);
        if (!cached.empty()) {
            return std::string(cached);
        }
    }

    // Fast path when parent is cached or root
    if (e.parentId == UINT32_MAX) {
        const std::string_view root = (e.volumeIdx < volumes_.size())
            ? std::string_view(volumes_[e.volumeIdx].rootPath)
            : std::string_view{};
        return joinPaths(root, getName(id));
    }
    const std::string_view cachedParent = getDirFullPath(e.parentId);
    if (!cachedParent.empty()) {
        return joinPaths(cachedParent, getName(id));
    }

    // Fallback iterative climb with cycle guard
    std::vector<std::string_view> parts;
    parts.push_back(getName(id));
    uint32_t cur = e.parentId;
    uint32_t depth = 0;
    while (cur != UINT32_MAX && cur < entries_.size() && depth < kMaxPathDepth) {
        const std::string_view dirCached = getDirFullPath(cur);
        if (!dirCached.empty()) {
            std::string full(dirCached);
            for (size_t k = parts.size(); k-- > 0;) {
                full = joinPaths(full, parts[k]);
            }
            return full;
        }
        parts.push_back(getName(cur));
        cur = entries_[cur].parentId;
        ++depth;
    }

    std::string full = (e.volumeIdx < volumes_.size()) ? volumes_[e.volumeIdx].rootPath : std::string{};
    for (size_t k = parts.size(); k-- > 0;) {
        full = joinPaths(full, parts[k]);
    }
    return full;
}

std::optional<uint32_t> FileIndex::findByFrn(uint16_t volumeIdx, uint64_t frn) const {
    if (frn == 0 || volumeIdx >= frnMaps_.size()) {
        return std::nullopt;
    }
    const auto hit = frnMaps_[volumeIdx].find(frn);
    if (!hit.has_value()) {
        return std::nullopt;
    }
    const uint32_t id = *hit;
    if (id >= entries_.size() || entries_[id].isDeleted()) {
        return std::nullopt;
    }
    return id;
}

std::optional<uint32_t> FileIndex::findByPathLower(std::string_view lowerPath) const {
    while (lowerPath.size() > 3 && (lowerPath.back() == '\\' || lowerPath.back() == '/')) {
        lowerPath.remove_suffix(1);
    }
    if (lowerPath.empty()) {
        return std::nullopt;
    }

    // Check directory table first
    if (auto dirHit = lookupDirHash(lowerPath); dirHit.has_value()) {
        if (!entries_[*dirHit].isDeleted()) {
            return dirHit;
        }
    }

    const size_t lastSlash = lowerPath.rfind('\\');
    if (lastSlash == std::string_view::npos) {
        return std::nullopt;
    }

    std::string_view parentLower;
    if (lastSlash == 2 && lowerPath[1] == ':') {
        parentLower = lowerPath.substr(0, 3);
    } else {
        parentLower = lowerPath.substr(0, lastSlash);
    }
    const std::string_view nameLower = lowerPath.substr(lastSlash + 1);
    if (nameLower.empty()) {
        return std::nullopt;
    }

    for (const auto& vol : volumes_) {
        if (vol.rootPathLower == parentLower) {
            if (auto hit = lookupEntryHash(vol.idx, UINT32_MAX, nameLower); hit.has_value()) {
                return hit;
            }
        }
    }

    if (auto parentDirId = lookupDirHash(parentLower); parentDirId.has_value()) {
        const uint16_t volIdx = entries_[*parentDirId].volumeIdx;
        return lookupEntryHash(volIdx, *parentDirId, nameLower);
    }

    return std::nullopt;
}

void FileIndex::rehashDirTable(size_t newCap) {
    std::vector<uint32_t> nextTable(newCap, kHashEmpty);
    const size_t mask = newCap - 1;
    size_t used = 0;

    for (uint32_t slotVal : dirPathHashTable_) {
        if (slotVal == kHashEmpty || slotVal == kHashTombstone ||
            slotVal >= entries_.size() || entries_[slotVal].isDeleted()) {
            continue;
        }
        const std::string_view key = getDirLowerPath(slotVal);
        if (key.empty()) continue;
        size_t idx = static_cast<size_t>(fnv1a64(key)) & mask;
        while (nextTable[idx] != kHashEmpty) {
            idx = (idx + 1) & mask;
        }
        nextTable[idx] = slotVal;
        ++used;
    }

    dirPathHashTable_ = std::move(nextTable);
    dirHashUsed_ = used;
    dirHashTombstones_ = 0;
}

void FileIndex::insertDirHash(uint32_t dirId) {
    const std::string_view key = getDirLowerPath(dirId);
    if (key.empty()) return;

    if (dirPathHashTable_.empty()) {
        rehashDirTable(64);
    } else if ((dirHashUsed_ + dirHashTombstones_ + 1) * 10 >= dirPathHashTable_.size() * 7) {
        size_t nextCap = dirPathHashTable_.size();
        if (dirHashUsed_ * 2 >= nextCap) {
            nextCap *= 2;
        }
        rehashDirTable(nextCap);
    }

    const size_t mask = dirPathHashTable_.size() - 1;
    size_t idx = static_cast<size_t>(fnv1a64(key)) & mask;
    size_t firstTombstone = SIZE_MAX;

    for (;;) {
        const uint32_t slotVal = dirPathHashTable_[idx];
        if (slotVal == kHashEmpty) {
            const size_t target = (firstTombstone != SIZE_MAX) ? firstTombstone : idx;
            if (target == firstTombstone && dirHashTombstones_ > 0) {
                --dirHashTombstones_;
            }
            dirPathHashTable_[target] = dirId;
            ++dirHashUsed_;
            return;
        }
        if (slotVal == kHashTombstone) {
            if (firstTombstone == SIZE_MAX) firstTombstone = idx;
        } else if (slotVal < entries_.size() && !entries_[slotVal].isDeleted() &&
                   getDirLowerPath(slotVal) == key) {
            dirPathHashTable_[idx] = dirId;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

void FileIndex::removeDirHash(uint32_t dirId) {
    if (dirPathHashTable_.empty() || dirId >= entries_.size()) {
        return;
    }
    const std::string_view key = getDirLowerPath(dirId);
    if (key.empty()) {
        return;
    }
    const size_t mask = dirPathHashTable_.size() - 1;
    size_t idx = static_cast<size_t>(fnv1a64(key)) & mask;

    for (;;) {
        const uint32_t slotVal = dirPathHashTable_[idx];
        if (slotVal == kHashEmpty) {
            return;
        }
        if (slotVal == dirId) {
            dirPathHashTable_[idx] = kHashTombstone;
            if (dirHashUsed_ > 0) --dirHashUsed_;
            ++dirHashTombstones_;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

std::optional<uint32_t> FileIndex::lookupDirHash(std::string_view lowerPath) const {
    if (dirPathHashTable_.empty()) {
        return std::nullopt;
    }
    const size_t mask = dirPathHashTable_.size() - 1;
    size_t idx = static_cast<size_t>(fnv1a64(lowerPath)) & mask;
    for (;;) {
        const uint32_t slotVal = dirPathHashTable_[idx];
        if (slotVal == kHashEmpty) {
            return std::nullopt;
        }
        if (slotVal != kHashTombstone && slotVal < entries_.size() && !entries_[slotVal].isDeleted() &&
            getDirLowerPath(slotVal) == lowerPath) {
            return slotVal;
        }
        idx = (idx + 1) & mask;
    }
}

void FileIndex::rehashEntryTable(size_t newCap) {
    std::vector<uint32_t> nextTable(newCap, kHashEmpty);
    const size_t mask = newCap - 1;
    size_t used = 0;

    for (uint32_t slotVal : entryPathHashTable_) {
        if (slotVal >= entries_.size() || entries_[slotVal].isDeleted()) continue;
        const FileEntry& e = entries_[slotVal];
        const std::string_view lowerName = getLowerName(slotVal);
        size_t idx = static_cast<size_t>(hashEntryKey(e.volumeIdx, e.parentId, lowerName)) & mask;
        while (nextTable[idx] != kHashEmpty) {
            idx = (idx + 1) & mask;
        }
        nextTable[idx] = slotVal;
        ++used;
    }

    entryPathHashTable_ = std::move(nextTable);
    entryHashUsed_ = used;
    entryHashTombstones_ = 0;
}

void FileIndex::insertEntryHash(uint32_t entryId) {
    const FileEntry& e = entries_[entryId];
    const std::string_view lowerName = getLowerName(entryId);

    if (entryPathHashTable_.empty()) {
        rehashEntryTable(64);
    } else if ((entryHashUsed_ + entryHashTombstones_ + 1) * 10 >= entryPathHashTable_.size() * 7) {
        size_t nextCap = entryPathHashTable_.size();
        if (entryHashUsed_ * 2 >= nextCap) {
            nextCap *= 2;
        }
        rehashEntryTable(nextCap);
    }

    const size_t mask = entryPathHashTable_.size() - 1;
    size_t idx = static_cast<size_t>(hashEntryKey(e.volumeIdx, e.parentId, lowerName)) & mask;
    size_t firstTombstone = SIZE_MAX;

    for (;;) {
        const uint32_t slotVal = entryPathHashTable_[idx];
        if (slotVal == kHashEmpty) {
            const size_t target = (firstTombstone != SIZE_MAX) ? firstTombstone : idx;
            if (target == firstTombstone && entryHashTombstones_ > 0) {
                --entryHashTombstones_;
            }
            entryPathHashTable_[target] = entryId;
            ++entryHashUsed_;
            return;
        }
        if (slotVal == kHashTombstone) {
            if (firstTombstone == SIZE_MAX) firstTombstone = idx;
        } else if (slotVal < entries_.size()) {
            const FileEntry& ex = entries_[slotVal];
            if (ex.volumeIdx == e.volumeIdx && ex.parentId == e.parentId &&
                getLowerName(slotVal) == lowerName) {
                if (ex.isDeleted()) {
                    entryPathHashTable_[idx] = entryId;
                    return;
                }
                // Duplicate entry in same dir (e.g. case collision or update): overwrite slot
                entryPathHashTable_[idx] = entryId;
                return;
            }
        }
        idx = (idx + 1) & mask;
    }
}

void FileIndex::removeEntryHash(uint32_t entryId) {
    if (entryPathHashTable_.empty() || entryId >= entries_.size()) {
        return;
    }
    const FileEntry& e = entries_[entryId];
    const std::string_view lowerName = getLowerName(entryId);
    const size_t mask = entryPathHashTable_.size() - 1;
    size_t idx = static_cast<size_t>(hashEntryKey(e.volumeIdx, e.parentId, lowerName)) & mask;

    for (;;) {
        const uint32_t slotVal = entryPathHashTable_[idx];
        if (slotVal == kHashEmpty) {
            return;
        }
        if (slotVal == entryId) {
            entryPathHashTable_[idx] = kHashTombstone;
            if (entryHashUsed_ > 0) --entryHashUsed_;
            ++entryHashTombstones_;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

std::optional<uint32_t> FileIndex::lookupEntryHash(
    uint16_t volumeIdx,
    uint32_t parentId,
    std::string_view lowerName
) const {
    if (entryPathHashTable_.empty()) {
        return std::nullopt;
    }
    const size_t mask = entryPathHashTable_.size() - 1;
    size_t idx = static_cast<size_t>(hashEntryKey(volumeIdx, parentId, lowerName)) & mask;

    for (;;) {
        const uint32_t slotVal = entryPathHashTable_[idx];
        if (slotVal == kHashEmpty) {
            return std::nullopt;
        }
        if (slotVal != kHashTombstone && slotVal < entries_.size()) {
            const FileEntry& e = entries_[slotVal];
            if (!e.isDeleted() && e.volumeIdx == volumeIdx && e.parentId == parentId &&
                getLowerName(slotVal) == lowerName) {
                return slotVal;
            }
        }
        idx = (idx + 1) & mask;
    }
}

} // namespace searcher
