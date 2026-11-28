#include "index/dir_watcher.hpp"
#include "index/crawler_engine.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace searcher {

namespace {

struct FileMetaSnapshot {
    bool exists = false;
    bool isDir = false;
    uint8_t flags = 0;
    int64_t fileSize = -1;
    uint64_t lastWriteTime = 0;
};

FileMetaSnapshot queryMeta(const std::wstring& widePath) {
    FileMetaSnapshot snap;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    const std::wstring lp = toLongPath(widePath);
    if (!GetFileAttributesExW(lp.c_str(), GetFileExInfoStandard, &fad)) {
        return snap;
    }
    snap.exists = true;
    snap.isDir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    snap.flags = EntryFlags::HasMeta;
    if (snap.isDir) snap.flags |= EntryFlags::IsDir;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) snap.flags |= EntryFlags::IsHidden;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) snap.flags |= EntryFlags::IsSystem;
    snap.fileSize = snap.isDir
        ? -1
        : static_cast<int64_t>((static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow);
    snap.lastWriteTime =
        (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
        fad.ftLastWriteTime.dwLowDateTime;
    return snap;
}

bool isPathExcludedByFilter(
    std::string_view relLowerPath,
    std::string_view fullLowerPath,
    bool isDir,
    const ExclusionFilter& filter
) {
    if (filter.isExcludedPath(fullLowerPath)) {
        return true;
    }

    size_t start = 0;
    while (start < relLowerPath.size()) {
        const size_t sep = relLowerPath.find('\\', start);
        const bool isLast = (sep == std::string_view::npos);
        const std::string_view comp = isLast
            ? relLowerPath.substr(start)
            : relLowerPath.substr(start, sep - start);

        if (!comp.empty() && (!isLast || isDir)) {
            if (filter.isExcludedDirName(comp)) {
                return true;
            }
        }
        if (isLast) break;
        start = sep + 1;
    }
    return false;
}

struct PendingFsEvent {
    DWORD action = 0;
    std::string relUtf8;
    std::string relLower;
    std::string fullUtf8;
    std::string fullLower;
    std::wstring fullWide;
    std::string renameOldLower;
    FileMetaSnapshot meta;
    bool excluded = false;
};

uint32_t ensureParentChain(
    FileIndex& index,
    uint16_t volumeIdx,
    std::string_view rootFull,
    std::string_view rootLower,
    std::string_view relParentFull,
    const ExclusionFilter& filter
) {
    if (relParentFull.empty()) {
        return UINT32_MAX;
    }

    std::string curFull(rootFull);
    std::string curLower(rootLower);
    uint32_t parentId = UINT32_MAX;

    size_t startFull = 0;
    while (startFull < relParentFull.size()) {
        const size_t sepF = relParentFull.find('\\', startFull);
        const std::string_view segFull = (sepF == std::string_view::npos)
            ? relParentFull.substr(startFull)
            : relParentFull.substr(startFull, sepF - startFull);

        if (!segFull.empty()) {
            const std::string segLower = toLowerUtf8(segFull);
            if (curFull.back() != '\\') curFull.push_back('\\');
            curFull.append(segFull);
            if (curLower.back() != '\\') curLower.push_back('\\');
            curLower.append(segLower);

            if (filter.isExcludedDirName(segLower) || filter.isExcludedPath(curLower)) {
                return UINT32_MAX - 1; // sentinel: excluded ancestor
            }

            if (auto found = index.findByPathLower(curLower); found.has_value()) {
                parentId = *found;
            } else {
                parentId = index.addEntry(
                    parentId,
                    volumeIdx,
                    segFull,
                    EntryFlags::IsDir,
                    0,
                    -1,
                    0
                );
            }
        }

        if (sepF == std::string_view::npos) break;
        startFull = sepF + 1;
    }

    return parentId;
}

} // namespace

void DirWatcher::watchDirectory(
    FileIndex& index,
    uint16_t volumeIdx,
    const std::wstring& rootWidePath,
    const ExclusionFilter& filter,
    HANDLE stopEvent,
    std::function<void()> onOverflow
) {
    std::wstring normRoot = rootWidePath;
    while (normRoot.size() > 3 && normRoot.back() == L'\\') {
        normRoot.pop_back();
    }

    const std::wstring longRoot = toLongPath(normRoot);
    HANDLE hDir = CreateFileW(
        longRoot.c_str(),
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr
    );
    if (hDir == INVALID_HANDLE_VALUE) {
        return;
    }

    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
        CloseHandle(hDir);
        return;
    }

    std::string rootFull;
    std::string rootLower;
    {
        std::shared_lock lock(index.mutex);
        if (volumeIdx < index.volumes().size()) {
            rootFull = index.volumes()[volumeIdx].rootPath;
            rootLower = index.volumes()[volumeIdx].rootPathLower;
        }
    }
    if (rootFull.empty()) {
        rootFull = wideToUtf8(normRoot);
        rootLower = toLowerUtf8(rootFull);
    }

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    alignas(DWORD) std::vector<uint8_t> buffer(64 * 1024);
    const DWORD notifyFilter =
        FILE_NOTIFY_CHANGE_FILE_NAME |
        FILE_NOTIFY_CHANGE_DIR_NAME |
        FILE_NOTIFY_CHANGE_SIZE |
        FILE_NOTIFY_CHANGE_LAST_WRITE |
        FILE_NOTIFY_CHANGE_ATTRIBUTES;

    std::string pendingRenameOldLower;

    for (;;) {
        if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
            break;
        }

        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;

        const BOOL ok = ReadDirectoryChangesW(
            hDir,
            buffer.data(),
            static_cast<DWORD>(buffer.size()),
            TRUE,
            notifyFilter,
            nullptr,
            &ov,
            nullptr
        );

        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_NOTIFY_ENUM_DIR) {
                if (WaitForSingleObject(stopEvent, 0) != WAIT_OBJECT_0 && onOverflow) {
                    onOverflow();
                }
                break;
            }
            if (err != ERROR_IO_PENDING) {
                break;
            }
        }

        // Wait for async ReadDirectoryChangesW completion even when ReadDirectoryChangesW returned TRUE.
        HANDLE waitHandles[2] = { ioEvent, stopEvent };
        const DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
        if (waitRes != WAIT_OBJECT_0) {
            CancelIoEx(hDir, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(hDir, &ov, &dummy, TRUE);
            break;
        }

        DWORD bytesReturned = 0;
        if (!GetOverlappedResult(hDir, &ov, &bytesReturned, FALSE)) {
            const DWORD ovErr = GetLastError();
            if (ovErr == ERROR_OPERATION_ABORTED) {
                break;
            }
            if (ovErr == ERROR_NOTIFY_ENUM_DIR) {
                if (WaitForSingleObject(stopEvent, 0) != WAIT_OBJECT_0 && onOverflow) {
                    onOverflow();
                }
                break;
            }
            break;
        }

        if (bytesReturned == 0) {
            if (WaitForSingleObject(stopEvent, 0) != WAIT_OBJECT_0 && onOverflow) {
                onOverflow();
            }
            break;
        }

        // 1. Parse raw notifications and reject excluded paths BEFORE any disk I/O
        std::vector<PendingFsEvent> events;
        try {
            size_t offset = 0;
            static constexpr size_t kMinFniSize = offsetof(FILE_NOTIFY_INFORMATION, FileName);
            while (offset + kMinFniSize <= bytesReturned) {
                const auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
                const size_t nameEnd = offset + kMinFniSize + static_cast<size_t>(fni->FileNameLength);
                if (nameEnd > bytesReturned) {
                    break;
                }

                const std::wstring_view relWide(fni->FileName, fni->FileNameLength / sizeof(wchar_t));
                const std::string relUtf8 = wideToUtf8(relWide);
                const std::string relLower = toLowerUtf8(relUtf8);

                std::string fullUtf8 = rootFull;
                if (!fullUtf8.empty() && fullUtf8.back() != '\\') fullUtf8.push_back('\\');
                fullUtf8.append(relUtf8);

                std::string fullLower = rootLower;
                if (!fullLower.empty() && fullLower.back() != '\\') fullLower.push_back('\\');
                fullLower.append(relLower);

                if (fni->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                    pendingRenameOldLower = std::move(fullLower);
                } else {
                    const bool preExcluded = isPathExcludedByFilter(relLower, fullLower, false, filter);
                    if (fni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                        std::string oldLower = std::move(pendingRenameOldLower);
                        pendingRenameOldLower.clear();
                        if (!preExcluded || !oldLower.empty()) {
                            PendingFsEvent ev;
                            ev.action = fni->Action;
                            ev.relUtf8 = relUtf8;
                            ev.relLower = relLower;
                            ev.fullUtf8 = std::move(fullUtf8);
                            ev.fullLower = std::move(fullLower);
                            ev.renameOldLower = std::move(oldLower);
                            ev.excluded = preExcluded;
                            if (!preExcluded) {
                                ev.fullWide = normRoot;
                                if (!ev.fullWide.empty() && ev.fullWide.back() != L'\\') ev.fullWide.push_back(L'\\');
                                ev.fullWide.append(relWide);
                            }
                            events.push_back(std::move(ev));
                        }
                    } else {
                        pendingRenameOldLower.clear();
                        if (!preExcluded) {
                            PendingFsEvent ev;
                            ev.action = fni->Action;
                            ev.relUtf8 = relUtf8;
                            ev.relLower = relLower;
                            ev.fullUtf8 = std::move(fullUtf8);
                            ev.fullLower = std::move(fullLower);
                            if (fni->Action == FILE_ACTION_ADDED || fni->Action == FILE_ACTION_MODIFIED) {
                                ev.fullWide = normRoot;
                                if (!ev.fullWide.empty() && ev.fullWide.back() != L'\\') ev.fullWide.push_back(L'\\');
                                ev.fullWide.append(relWide);
                            }
                            events.push_back(std::move(ev));
                        }
                    }
                }

                if (fni->NextEntryOffset == 0 || offset + fni->NextEntryOffset <= offset) {
                    break;
                }
                offset += fni->NextEntryOffset;
            }
        } catch (...) {
        }

        // 2. Query filesystem metadata completely OUTSIDE index.mutex (deduplicated per batch)
        struct CachedMetaResult {
            FileMetaSnapshot meta;
            bool excluded = false;
        };
        std::unordered_map<std::string_view, CachedMetaResult> metaCache;
        if (events.size() > 1) {
            metaCache.reserve(events.size());
        }

        for (auto& ev : events) {
            if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
                break;
            }
            if (ev.action == FILE_ACTION_REMOVED) {
                metaCache.erase(ev.fullLower);
                continue;
            }
            if (ev.action == FILE_ACTION_RENAMED_NEW_NAME) {
                if (!ev.renameOldLower.empty()) {
                    metaCache.erase(ev.renameOldLower);
                }
                metaCache.erase(ev.fullLower);
            }
            if (ev.excluded) {
                continue;
            }
            if (ev.action == FILE_ACTION_ADDED ||
                ev.action == FILE_ACTION_MODIFIED ||
                ev.action == FILE_ACTION_RENAMED_NEW_NAME) {
                if (ev.action != FILE_ACTION_RENAMED_NEW_NAME) {
                    if (auto it = metaCache.find(ev.fullLower); it != metaCache.end()) {
                        ev.meta = it->second.meta;
                        ev.excluded = it->second.excluded;
                        continue;
                    }
                }
                ev.meta = queryMeta(ev.fullWide);
                if (ev.meta.exists && ev.meta.isDir) {
                    const size_t sep = ev.relLower.rfind('\\');
                    const std::string_view leafLower = (sep == std::string::npos)
                        ? std::string_view(ev.relLower)
                        : std::string_view(ev.relLower).substr(sep + 1);
                    if (filter.isExcludedDirName(leafLower)) {
                        ev.excluded = true;
                    }
                }
                if (events.size() > 1) {
                    metaCache.insert_or_assign(std::string_view(ev.fullLower), CachedMetaResult{ev.meta, ev.excluded});
                }
            }
        }

        // 3. Apply pure in-memory index updates under a brief unique_lock
        std::vector<std::pair<uint32_t, std::wstring>> dirsToCrawl;
        try {
            std::unique_lock writeLock(index.mutex);
            for (auto& ev : events) {
                switch (ev.action) {
                case FILE_ACTION_REMOVED: {
                    if (auto id = index.findByPathLower(ev.fullLower); id.has_value()) {
                        index.markDeleted(*id);
                    }
                    break;
                }
                case FILE_ACTION_MODIFIED: {
                    if (ev.meta.exists) {
                        if (auto id = index.findByPathLower(ev.fullLower); id.has_value()) {
                            index.updateMetadata(
                                *id,
                                ev.meta.fileSize,
                                ev.meta.lastWriteTime,
                                EntryFlags::IsHidden | EntryFlags::IsSystem | EntryFlags::HasMeta,
                                ev.meta.flags
                            );
                        }
                    }
                    break;
                }
                case FILE_ACTION_ADDED: {
                    if (ev.excluded || !ev.meta.exists) break;
                    if (!index.findByPathLower(ev.fullLower).has_value()) {
                        const size_t sep = ev.relUtf8.rfind('\\');
                        const std::string_view relParentFull = (sep == std::string::npos)
                            ? std::string_view{}
                            : std::string_view(ev.relUtf8).substr(0, sep);
                        const std::string_view leafName = (sep == std::string::npos)
                            ? std::string_view(ev.relUtf8)
                            : std::string_view(ev.relUtf8).substr(sep + 1);

                        const uint32_t parentId = ensureParentChain(
                            index,
                            volumeIdx,
                            rootFull,
                            rootLower,
                            relParentFull,
                            filter
                        );
                        if (parentId != UINT32_MAX - 1) {
                            const uint32_t newId = index.addEntry(
                                parentId,
                                volumeIdx,
                                leafName,
                                ev.meta.flags,
                                0,
                                ev.meta.fileSize,
                                ev.meta.lastWriteTime
                            );
                            if (ev.meta.isDir) {
                                dirsToCrawl.emplace_back(newId, std::move(ev.fullWide));
                            }
                        }
                    }
                    break;
                }
                case FILE_ACTION_RENAMED_NEW_NAME: {
                    std::optional<uint32_t> oldId;
                    if (!ev.renameOldLower.empty()) {
                        oldId = index.findByPathLower(ev.renameOldLower);
                    }

                    if (ev.excluded) {
                        if (oldId.has_value()) {
                            index.markDeleted(*oldId);
                        }
                        break;
                    }

                    const size_t sep = ev.relUtf8.rfind('\\');
                    const std::string_view relParentFull = (sep == std::string::npos)
                        ? std::string_view{}
                        : std::string_view(ev.relUtf8).substr(0, sep);
                    const std::string_view leafName = (sep == std::string::npos)
                        ? std::string_view(ev.relUtf8)
                        : std::string_view(ev.relUtf8).substr(sep + 1);

                    const uint32_t newParentId = ensureParentChain(
                        index,
                        volumeIdx,
                        rootFull,
                        rootLower,
                        relParentFull,
                        filter
                    );
                    if (newParentId == UINT32_MAX - 1) {
                        if (oldId.has_value()) index.markDeleted(*oldId);
                        break;
                    }

                    if (oldId.has_value()) {
                        index.renameEntry(*oldId, newParentId, leafName);
                    } else if (ev.meta.exists && !index.findByPathLower(ev.fullLower).has_value()) {
                        const uint32_t newId = index.addEntry(
                            newParentId,
                            volumeIdx,
                            leafName,
                            ev.meta.flags,
                            0,
                            ev.meta.fileSize,
                            ev.meta.lastWriteTime
                        );
                        if (ev.meta.isDir) {
                            dirsToCrawl.emplace_back(newId, std::move(ev.fullWide));
                        }
                    }
                    break;
                }
                default:
                    break;
                }
            }
        } catch (...) {
        }

        for (const auto& [dirId, dirWide] : dirsToCrawl) {
            if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
                break;
            }
            try {
                std::atomic<bool> dummyCancel{false};
                CrawlerEngine::crawlSubtree(index, volumeIdx, dirId, dirWide, filter, dummyCancel, stopEvent);
            } catch (...) {
            }
        }

        if (events.size() >= 16 && WaitForSingleObject(stopEvent, 80) == WAIT_OBJECT_0) {
            break;
        }
    }

    CloseHandle(ioEvent);
    CloseHandle(hDir);
}

} // namespace searcher
