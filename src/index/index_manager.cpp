#include "index/index_manager.hpp"
#include "index/binary_cache.hpp"
#include "index/crawler_engine.hpp"
#include "index/dir_watcher.hpp"
#include "index/ntfs_engine.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <shared_mutex>
#include <unordered_set>

namespace searcher {

namespace {

std::string normalizeDriveLetter(std::string_view input) {
    if (input.empty()) return {};
    char ch = input[0];
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
    if (ch < 'A' || ch > 'Z') return {};
    return { ch, ':' };
}

std::string normalizeFolderUtf8(std::string_view input) {
    std::string s(input);
    for (char& c : s) {
        if (c == '/') c = '\\';
    }
    if (s.size() == 2 && s[1] == ':') {
        s.push_back('\\');
        return s;
    }
    while (s.size() > 3 && s.back() == '\\') {
        s.pop_back();
    }
    return s;
}

std::wstring buildDirWildcardPattern(std::wstring_view dirPath) {
    std::wstring longDir = toLongPath(dirPath);
    if (!longDir.empty() && longDir.back() != L'\\') {
        longDir.push_back(L'\\');
    }
    longDir.push_back(L'*');
    return longDir;
}

void countHydrationProgress(const FileIndex& idx, size_t& outHydrated, size_t& outTotal) {
    std::shared_lock lock(idx.mutex);
    size_t total = 0;
    size_t hydrated = 0;
    for (const FileEntry& e : idx.entries()) {
        if (!e.isDeleted()) {
            ++total;
            if (e.hasMeta()) {
                ++hydrated;
            }
        }
    }
    outHydrated = hydrated;
    outTotal = total;
}

struct HydrateDirJob {
    uint16_t volumeIdx = 0;
    uint32_t parentId = UINT32_MAX;
    uint8_t pathTier = 0;
    uint32_t offset = 0;
    uint32_t count = 0;
};

struct HydrateTarget {
    uint32_t id = 0;
    std::string lowerName;
    bool isDir = false;
    bool matched = false;
    int64_t fileSize = -1;
    uint64_t mtime = 0;
    uint8_t flagsMask = EntryFlags::HasMeta;
    uint8_t flagsValue = EntryFlags::HasMeta;
};

void buildHydrationQueue(
    const FileIndex& idx,
    std::vector<HydrateDirJob>& outJobs,
    std::vector<uint32_t>& outEntryIds,
    std::vector<uint32_t>& outOrphanIds,
    size_t& outTotalEntriesSize,
    size_t& outHydratedCount,
    size_t& outTotalActiveCount
) {
    outJobs.clear();
    outEntryIds.clear();
    outOrphanIds.clear();

    std::shared_lock lock(idx.mutex);
    const auto& entries = idx.entries();
    const auto& volumes = idx.volumes();
    outTotalEntriesSize = entries.size();

    std::vector<uint32_t> dirToJob(entries.size(), UINT32_MAX);
    std::vector<uint32_t> rootToJob(volumes.size(), UINT32_MAX);
    std::vector<std::pair<uint32_t, uint32_t>> rawPairs;

    size_t totalActive = 0;
    size_t totalHydrated = 0;

    for (uint32_t i = 0; i < static_cast<uint32_t>(entries.size()); ++i) {
        const FileEntry& e = entries[i];
        if (e.isDeleted()) {
            continue;
        }
        ++totalActive;
        if (e.hasMeta()) {
            ++totalHydrated;
            continue;
        }

        if (e.parentId == UINT32_MAX) {
            if (e.volumeIdx < rootToJob.size()) {
                uint32_t& jIdx = rootToJob[e.volumeIdx];
                if (jIdx == UINT32_MAX) {
                    jIdx = static_cast<uint32_t>(outJobs.size());
                    outJobs.push_back({ e.volumeIdx, UINT32_MAX, 0, 0, 0 });
                }
                ++outJobs[jIdx].count;
                rawPairs.emplace_back(jIdx, i);
            } else {
                outOrphanIds.push_back(i);
            }
        } else if (e.parentId < entries.size() &&
                   !entries[e.parentId].isDeleted() &&
                   entries[e.parentId].isDir() &&
                   !idx.getDirFullPath(e.parentId).empty()) {
            uint32_t& jIdx = dirToJob[e.parentId];
            if (jIdx == UINT32_MAX) {
                jIdx = static_cast<uint32_t>(outJobs.size());
                const uint8_t tier = idx.getParentPathTier(i);
                outJobs.push_back({ e.volumeIdx, e.parentId, tier, 0, 0 });
            }
            ++outJobs[jIdx].count;
            rawPairs.emplace_back(jIdx, i);
        } else {
            outOrphanIds.push_back(i);
        }
    }

    outHydratedCount = totalHydrated;
    outTotalActiveCount = totalActive;

    if (outJobs.empty() || rawPairs.empty()) {
        return;
    }

    std::vector<uint32_t> writeCursor(outJobs.size(), 0);
    uint32_t runningOffset = 0;
    for (size_t j = 0; j < outJobs.size(); ++j) {
        outJobs[j].offset = runningOffset;
        writeCursor[j] = runningOffset;
        runningOffset += outJobs[j].count;
    }

    outEntryIds.resize(runningOffset);
    for (const auto& [jIdx, eid] : rawPairs) {
        outEntryIds[writeCursor[jIdx]++] = eid;
    }

    std::sort(outJobs.begin(), outJobs.end(), [](const HydrateDirJob& a, const HydrateDirJob& b) {
        if (a.pathTier != b.pathTier) return a.pathTier < b.pathTier;
        const bool aRoot = (a.parentId == UINT32_MAX);
        const bool bRoot = (b.parentId == UINT32_MAX);
        if (aRoot != bRoot) return aRoot > bRoot;
        return a.parentId < b.parentId;
    });
}

} // namespace

IndexManager::IndexManager(FileIndex& index, const AppSettings& settings, std::wstring cachePath)
    : index_(index), cachePath_(std::move(cachePath)), settings_(settings) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wakeEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

IndexManager::~IndexManager() {
    stop();
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (wakeEvent_) {
        CloseHandle(wakeEvent_);
        wakeEvent_ = nullptr;
    }
}

void IndexManager::setStatusCallback(std::function<void(const IndexStatus&)> cb) {
    std::lock_guard lk(statusMutex_);
    statusCb_ = std::move(cb);
}

IndexStatus IndexManager::status() const {
    std::lock_guard lk(statusMutex_);
    return status_;
}

void IndexManager::publishStatus(const IndexStatus& st) {
    std::function<void(const IndexStatus&)> cbCopy;
    {
        std::lock_guard lk(statusMutex_);
        status_ = st;
        cbCopy = statusCb_;
    }
    if (cbCopy) {
        cbCopy(st);
    }
}

void IndexManager::start() {
    std::lock_guard lk(lifecycleMutex_);
    if (workerThread_.joinable()) {
        return;
    }
    stopFlag_.store(false);
    rebuildRequested_.store(false);
    if (stopEvent_) {
        ResetEvent(stopEvent_);
    }
    if (wakeEvent_) {
        ResetEvent(wakeEvent_);
    }
    workerThread_ = std::thread(&IndexManager::workerMain, this, false);
}

void IndexManager::stopLocked() {
    stopFlag_.store(true);
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
}

void IndexManager::stop() {
    std::lock_guard lk(lifecycleMutex_);
    stopLocked();
}

void IndexManager::rebuild() {
    std::lock_guard lk(lifecycleMutex_);
    stopLocked();
    stopFlag_.store(false);
    rebuildRequested_.store(false);
    if (stopEvent_) {
        ResetEvent(stopEvent_);
    }
    if (wakeEvent_) {
        ResetEvent(wakeEvent_);
    }
    workerThread_ = std::thread(&IndexManager::workerMain, this, true);
}

void IndexManager::updateSettings(const AppSettings& settings) {
    bool needRebuild = false;
    bool hydrationChanged = false;
    {
        std::lock_guard lk(settingsMutex_);
        const uint64_t oldFp = computeIndexSettingsFingerprint(settings_);
        const uint64_t newFp = computeIndexSettingsFingerprint(settings);
        hydrationChanged =
            (settings_.lazyMetadataInNtfs != settings.lazyMetadataInNtfs) ||
            (settings_.backgroundMetadataHydration != settings.backgroundMetadataHydration);
        settings_ = settings;
        needRebuild = (oldFp != newFp);
    }
    if (needRebuild) {
        rebuild();
    } else if (hydrationChanged && wakeEvent_) {
        SetEvent(wakeEvent_);
    }
}

bool IndexManager::flushCacheNow() {
    if (index_.activeCount() == 0) {
        return false;
    }
    AppSettings localSettings;
    {
        std::lock_guard lk(settingsMutex_);
        localSettings = settings_;
    }
    return saveIndexCache(index_, localSettings, cachePath_);
}

std::vector<MetadataItem> IndexManager::resolveMetadataBatch(const std::vector<uint32_t>& ids) {
    struct PendingQuery {
        uint32_t id = 0;
        uint16_t volumeIdx = 0;
        uint32_t nameOffset = 0;
        uint16_t nameLen = 0;
        uint32_t parentId = UINT32_MAX;
        std::wstring longPath;
        bool isDir = false;
    };

    std::vector<MetadataItem> result;
    result.reserve(ids.size());

    std::vector<PendingQuery> pending;
    pending.reserve(ids.size());

    {
        std::shared_lock lock(index_.mutex);
        const auto& entries = index_.entries();
        for (uint32_t id : ids) {
            if (id >= entries.size()) continue;
            const FileEntry& e = entries[id];
            if (e.isDeleted()) continue;
            if (e.hasMeta()) {
                result.push_back({ id, e.fileSize, e.lastWriteTime });
            } else {
                pending.push_back({
                    id,
                    e.volumeIdx,
                    e.nameOffset,
                    e.nameLen,
                    e.parentId,
                    toLongPath(utf8ToWide(index_.getFullPath(id))),
                    e.isDir()
                });
            }
        }
    }

    if (pending.empty()) {
        return result;
    }

    struct ResolvedEntry {
        uint32_t id = 0;
        uint16_t volumeIdx = 0;
        uint32_t nameOffset = 0;
        uint16_t nameLen = 0;
        uint32_t parentId = UINT32_MAX;
        int64_t size = -1;
        uint64_t modified = 0;
        uint8_t flagsMask = EntryFlags::HasMeta;
        uint8_t flagsValue = EntryFlags::HasMeta;
    };

    std::vector<ResolvedEntry> resolved;
    resolved.reserve(pending.size());

    for (const auto& q : pending) {
        if (stopFlag_.load(std::memory_order_relaxed)) {
            break;
        }
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(q.longPath.c_str(), GetFileExInfoStandard, &fad)) {
            ResolvedEntry r;
            r.id = q.id;
            r.volumeIdx = q.volumeIdx;
            r.nameOffset = q.nameOffset;
            r.nameLen = q.nameLen;
            r.parentId = q.parentId;
            r.size = q.isDir
                ? -1
                : static_cast<int64_t>((static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow);
            r.modified =
                (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                fad.ftLastWriteTime.dwLowDateTime;
            r.flagsMask = EntryFlags::HasMeta | EntryFlags::IsHidden | EntryFlags::IsSystem;
            r.flagsValue = EntryFlags::HasMeta;
            if (fad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) r.flagsValue |= EntryFlags::IsHidden;
            if (fad.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) r.flagsValue |= EntryFlags::IsSystem;
            resolved.push_back(r);
            result.push_back({ r.id, r.size, r.modified });
        } else {
            // Do not set EntryFlags::HasMeta on transient GetFileAttributesExW failure.
            result.push_back({ q.id, -1, 0 });
        }
    }

    if (!resolved.empty()) {
        std::unique_lock writeLock(index_.mutex);
        const auto& entries = index_.entries();
        for (const auto& r : resolved) {
            if (r.id >= entries.size()) continue;
            const FileEntry& cur = entries[r.id];
            if (cur.isDeleted() ||
                cur.volumeIdx != r.volumeIdx ||
                cur.nameOffset != r.nameOffset ||
                cur.nameLen != r.nameLen ||
                cur.parentId != r.parentId) {
                continue;
            }
            index_.updateMetadata(r.id, r.size, r.modified, r.flagsMask, r.flagsValue);
        }
    }

    return result;
}

bool IndexManager::buildFreshIndex(
    FileIndex& buildTarget,
    const AppSettings& localSettings,
    const ExclusionFilter& filter,
    bool publishProgress,
    bool& usedNtfs,
    bool& needsElevation
) {
    const auto fixedDrives = detectFixedDrives();
    auto findDriveInfo = [&](std::string_view letter) -> const DriveInfo* {
        for (const auto& d : fixedDrives) {
            if (d.letter == letter) return &d;
        }
        return nullptr;
    };

    std::vector<std::string> drivesToIndex = localSettings.indexedDrives;
    if (drivesToIndex.empty() && localSettings.extraFolders.empty()) {
        for (const auto& d : fixedDrives) {
            drivesToIndex.push_back(d.letter);
        }
    }

    std::unordered_set<std::string> indexedDriveSet;
    for (const auto& rawDrive : drivesToIndex) {
        if (stopFlag_.load(std::memory_order_relaxed)) return false;

        const std::string letter = normalizeDriveLetter(rawDrive);
        if (letter.empty() || !indexedDriveSet.insert(letter).second) {
            continue;
        }

        const std::string rootUtf8 = letter + "\\";
        const std::wstring rootWide = utf8ToWide(rootUtf8);

        if (publishProgress) {
            IndexStatus st;
            st.state = IndexState::Indexing;
            st.stateText = "indexing";
            st.activeVolume = letter;
            st.usedNtfs = usedNtfs;
            st.needsElevationForNtfs = needsElevation;
            st.totalItems = buildTarget.activeCount();
            st.message = "Indexing " + letter + "...";
            publishStatus(st);
        }

        VolumeInfo vol;
        vol.rootPath = rootUtf8;
        vol.driveLetter = letter;
        vol.mode = VolumeMode::Crawler;

        uint16_t volIdx = 0;
        {
            std::unique_lock lock(buildTarget.mutex);
            volIdx = buildTarget.addVolume(std::move(vol));
        }

        const DriveInfo* dInfo = findDriveInfo(letter);
        const bool isNtfsDrive = (dInfo == nullptr) ? true : dInfo->isNtfs;

        bool ntfsDone = false;
        if (isNtfsDrive) {
            const NtfsEnumStatus enumRes = NtfsEngine::enumerateVolume(
                buildTarget,
                volIdx,
                letter,
                filter,
                stopFlag_,
                publishProgress
                    ? std::function<void(size_t)>([&](size_t count) {
                        IndexStatus prog;
                        prog.state = IndexState::Indexing;
                        prog.stateText = "indexing";
                        prog.activeVolume = letter;
                        prog.usedNtfs = true;
                        prog.totalItems = buildTarget.activeCount() + count;
                        prog.message = "Scanning NTFS MFT on " + letter + "...";
                        publishStatus(prog);
                    })
                    : std::function<void(size_t)>{}
            );

            if (enumRes == NtfsEnumStatus::Ok) {
                ntfsDone = true;
                usedNtfs = true;
            } else if (enumRes == NtfsEnumStatus::Cancelled) {
                return false;
            } else if (enumRes == NtfsEnumStatus::AccessDenied) {
                needsElevation = true;
            }
        }

        if (!ntfsDone) {
            CrawlerEngine::crawlVolume(
                buildTarget,
                volIdx,
                rootWide,
                filter,
                stopFlag_,
                publishProgress
                    ? std::function<void(size_t)>([&](size_t) {
                        IndexStatus prog;
                        prog.state = IndexState::Indexing;
                        prog.stateText = "indexing";
                        prog.activeVolume = letter;
                        prog.usedNtfs = usedNtfs;
                        prog.needsElevationForNtfs = needsElevation;
                        prog.totalItems = buildTarget.activeCount();
                        prog.message = "Crawling " + letter + "...";
                        publishStatus(prog);
                    })
                    : std::function<void(size_t)>{}
            );
            if (stopFlag_.load(std::memory_order_relaxed)) return false;
        }
    }

    // Extra folders (avoid duplicating folders already inside an indexed drive)
    for (const auto& folder : localSettings.extraFolders) {
        if (stopFlag_.load(std::memory_order_relaxed)) return false;
        const std::string norm = normalizeFolderUtf8(folder);
        if (norm.empty()) continue;

        const std::string drive = normalizeDriveLetter(norm);
        if (!drive.empty() && indexedDriveSet.count(drive) > 0) {
            continue;
        }

        const std::wstring wideFolder = utf8ToWide(norm);
        const DWORD attrs = GetFileAttributesW(toLongPath(wideFolder).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            continue;
        }

        VolumeInfo vol;
        vol.rootPath = norm;
        vol.driveLetter = drive;
        vol.mode = VolumeMode::Crawler;

        uint16_t volIdx = 0;
        {
            std::unique_lock lock(buildTarget.mutex);
            volIdx = buildTarget.addVolume(std::move(vol));
        }

        CrawlerEngine::crawlVolume(
            buildTarget,
            volIdx,
            wideFolder,
            filter,
            stopFlag_,
            publishProgress
                ? std::function<void(size_t)>([&](size_t) {
                    IndexStatus prog;
                    prog.state = IndexState::Indexing;
                    prog.stateText = "indexing";
                    prog.activeVolume = drive.empty() ? norm : drive;
                    prog.usedNtfs = usedNtfs;
                    prog.needsElevationForNtfs = needsElevation;
                    prog.totalItems = buildTarget.activeCount();
                    prog.message = "Crawling " + norm + "...";
                    publishStatus(prog);
                })
                : std::function<void(size_t)>{}
        );
        if (stopFlag_.load(std::memory_order_relaxed)) return false;
    }

    return !stopFlag_.load(std::memory_order_relaxed);
}

void IndexManager::workerMain(bool forceFreshBuild) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    bool freshBuild = forceFreshBuild;

    for (;;) {
        if (stopFlag_.load(std::memory_order_relaxed)) {
            return;
        }

        AppSettings localSettings;
        {
            std::lock_guard lk(settingsMutex_);
            localSettings = settings_;
        }
        ExclusionFilter filter(localSettings);

        const auto tStart = std::chrono::steady_clock::now();
        bool loadedFromCache = false;
        bool hasCrawlerVolume = false;
        bool usedNtfs = false;
        bool needsElevation = false;

        if (!freshBuild) {
            IndexStatus st;
            st.state = IndexState::LoadingCache;
            st.stateText = "loading";
            st.message = "Loading cached index...";
            publishStatus(st);

            if (loadIndexCache(index_, localSettings, cachePath_)) {
                bool cacheUsable = true;
                std::shared_lock lock(index_.mutex);
                for (const auto& vol : index_.volumes()) {
                    if (vol.mode == VolumeMode::NTFS) {
                        usedNtfs = true;
                        if (!NtfsEngine::verifyJournalContinuity(vol.driveLetter, vol.usnJournalId, vol.nextUsn)) {
                            cacheUsable = false;
                            break;
                        }
                    } else {
                        hasCrawlerVolume = true;
                    }
                }
                if (cacheUsable && index_.activeCount() > 0) {
                    loadedFromCache = true;
                }
            }
        }

        if (!loadedFromCache) {
            usedNtfs = false;
            needsElevation = false;

            bool hasExistingIndex = false;
            {
                std::shared_lock lock(index_.mutex);
                hasExistingIndex = (index_.activeCount() > 0);
            }
            FileIndex stagingIndex;
            FileIndex& buildTarget = hasExistingIndex ? stagingIndex : index_;
            if (!hasExistingIndex) {
                std::unique_lock lock(index_.mutex);
                index_.clear();
            }

            if (!buildFreshIndex(buildTarget, localSettings, filter, true, usedNtfs, needsElevation)) {
                return;
            }

            {
                std::unique_lock lock(buildTarget.mutex);
                buildTarget.rebuildDirPathCaches();
            }

            if (hasExistingIndex && !stopFlag_.load(std::memory_order_relaxed)) {
                std::unique_lock lock(index_.mutex);
                index_.adoptFrom(std::move(stagingIndex));
            }

            if (!stopFlag_.load(std::memory_order_relaxed)) {
                saveIndexCache(index_, localSettings, cachePath_);
            }
        } else if (hasCrawlerVolume) {
            // Publish Ready immediately with cached index so user can search instantaneously
            {
                const auto tCached = std::chrono::steady_clock::now();
                const double cachedMs = std::chrono::duration<double, std::milli>(tCached - tStart).count();
                size_t hydCount = 0;
                size_t totFileCount = 0;
                countHydrationProgress(index_, hydCount, totFileCount);

                IndexStatus readyCached;
                readyCached.state = IndexState::Ready;
                readyCached.stateText = "ready";
                readyCached.totalItems = index_.activeCount();
                readyCached.hydratedItems = hydCount;
                readyCached.totalFileItems = totFileCount;
                readyCached.metadataHydrating = false;
                readyCached.usedNtfs = usedNtfs;
                readyCached.needsElevationForNtfs = needsElevation;
                readyCached.elapsedMs = cachedMs;
                readyCached.message = "Indexed " + std::to_string(readyCached.totalItems) + " items";
                publishStatus(readyCached);
            }

            // Reconcile offline Crawler changes in background stagingIndex before starting live watchers
            FileIndex stagingIndex;
            bool recUsedNtfs = false;
            bool recNeedsElev = false;
            if (!buildFreshIndex(stagingIndex, localSettings, filter, false, recUsedNtfs, recNeedsElev)) {
                return;
            }
            {
                std::unique_lock lock(stagingIndex.mutex);
                stagingIndex.rebuildDirPathCaches();
            }
            if (stopFlag_.load(std::memory_order_relaxed)) {
                return;
            }
            {
                std::unique_lock lock(index_.mutex);
                index_.adoptFrom(std::move(stagingIndex));
            }
            usedNtfs = recUsedNtfs;
            needsElevation = recNeedsElev;
            if (!stopFlag_.load(std::memory_order_relaxed)) {
                saveIndexCache(index_, localSettings, cachePath_);
            }
        }

        const auto tEnd = std::chrono::steady_clock::now();
        const double readyElapsedMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

        size_t initHydrated = 0;
        size_t initTotalFiles = 0;
        countHydrationProgress(index_, initHydrated, initTotalFiles);

        auto buildReadyStatus = [&](size_t hyd, size_t tot, bool hydrating) {
            IndexStatus st;
            st.state = IndexState::Ready;
            st.stateText = "ready";
            st.totalItems = index_.activeCount();
            st.hydratedItems = hyd;
            st.totalFileItems = tot;
            st.metadataHydrating = hydrating;
            st.usedNtfs = usedNtfs;
            st.needsElevationForNtfs = needsElevation;
            st.elapsedMs = readyElapsedMs;
            st.message = "Indexed " + std::to_string(st.totalItems) + " items";
            return st;
        };

        publishStatus(buildReadyStatus(initHydrated, initTotalFiles, false));

        // Start live filesystem watchers per volume
        std::vector<VolumeInfo> volsSnapshot;
        {
            std::shared_lock lock(index_.mutex);
            volsSnapshot = index_.volumes();
        }
        uint64_t lastSavedEpoch = index_.epoch();

        std::atomic<bool> gapOrOverflow{false};
        HANDLE watchStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE gapEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        std::vector<std::thread> watcherThreads;
        watcherThreads.reserve(volsSnapshot.size());

        for (const auto& vol : volsSnapshot) {
            if (vol.mode == VolumeMode::NTFS) {
                watcherThreads.emplace_back([this, vol, filter, watchStop, gapEvent, &gapOrOverflow]() {
                    NtfsEngine::watchVolume(
                        index_,
                        vol.idx,
                        vol.driveLetter,
                        filter,
                        watchStop,
                        [gapEvent, &gapOrOverflow]() {
                            gapOrOverflow.store(true);
                            if (gapEvent) SetEvent(gapEvent);
                        }
                    );
                });
            } else {
                watcherThreads.emplace_back([this, vol, filter, watchStop, gapEvent, &gapOrOverflow]() {
                    DirWatcher::watchDirectory(
                        index_,
                        vol.idx,
                        utf8ToWide(vol.rootPath),
                        filter,
                        watchStop,
                        [gapEvent, &gapOrOverflow]() {
                            gapOrOverflow.store(true);
                            if (gapEvent) SetEvent(gapEvent);
                        }
                    );
                });
            }
        }

        // Fast directory-batched metadata hydration + maintenance + stop/gap watch loop
        bool dirtiedByWatchOrHydrate = false;
        bool prevDoHydrate = false;
        bool allHydrated = false;
        bool wasHydrating = false;
        bool needsQueueRefresh = true;

        size_t knownEntryCount = 0;
        {
            std::shared_lock lock(index_.mutex);
            knownEntryCount = index_.entries().size();
        }

        std::vector<HydrateDirJob> pendingJobs;
        std::vector<uint32_t> jobEntryIds;
        std::vector<uint32_t> orphanIds;
        size_t jobCursor = 0;

        auto lastHydrationPublish = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        auto lastCompactCheck = std::chrono::steady_clock::now();
        auto lastSaveTime = std::chrono::steady_clock::now();

        while (!stopFlag_.load(std::memory_order_relaxed) && !gapOrOverflow.load(std::memory_order_relaxed)) {
            {
                std::lock_guard lk(settingsMutex_);
                localSettings = settings_;
            }

            const bool doHydrate = !localSettings.lazyMetadataInNtfs || localSettings.backgroundMetadataHydration;
            if (!prevDoHydrate && doHydrate) {
                allHydrated = false;
                needsQueueRefresh = true;
                pendingJobs.clear();
                jobEntryIds.clear();
                orphanIds.clear();
                jobCursor = 0;
            }
            prevDoHydrate = doHydrate;

            const auto now = std::chrono::steady_clock::now();

            // Periodic compaction when dead ratio >= 25%
            if (now - lastCompactCheck >= std::chrono::seconds(30)) {
                lastCompactCheck = now;
                bool shouldCompact = false;
                {
                    std::shared_lock lock(index_.mutex);
                    const size_t totalEntries = index_.entries().size();
                    const size_t curActive = index_.activeCount();
                    shouldCompact = (totalEntries >= 1000) &&
                        (totalEntries > curActive) &&
                        (static_cast<double>(totalEntries - curActive) >= static_cast<double>(totalEntries) * 0.25);
                }
                if (shouldCompact) {
                    const uint64_t epochBeforeCompact = index_.epoch();
                    {
                        std::unique_lock lock(index_.mutex);
                        index_.compactIfNeeded(0.25);
                    }
                    if (index_.epoch() != epochBeforeCompact) {
                        dirtiedByWatchOrHydrate = true;
                        pendingJobs.clear();
                        jobEntryIds.clear();
                        orphanIds.clear();
                        jobCursor = 0;
                        needsQueueRefresh = true;
                        std::shared_lock lock(index_.mutex);
                        knownEntryCount = index_.entries().size();
                    }
                }
            }

            // Periodic ~10-minute index cache checkpoint if epoch changed
            if (now - lastSaveTime >= std::chrono::minutes(10)) {
                lastSaveTime = now;
                const uint64_t curEpoch = index_.epoch();
                if (curEpoch != lastSavedEpoch && index_.activeCount() > 0) {
                    if (saveIndexCache(index_, localSettings, cachePath_)) {
                        lastSavedEpoch = curEpoch;
                    }
                }
            }

            if (doHydrate) {
                if (allHydrated) {
                    size_t curEntryCount = 0;
                    {
                        std::shared_lock lock(index_.mutex);
                        curEntryCount = index_.entries().size();
                    }
                    if (curEntryCount != knownEntryCount) {
                        allHydrated = false;
                        needsQueueRefresh = true;
                    }
                }

                if (!allHydrated && needsQueueRefresh) {
                    size_t qHydrated = 0;
                    size_t qTotalActive = 0;
                    buildHydrationQueue(
                        index_,
                        pendingJobs,
                        jobEntryIds,
                        orphanIds,
                        knownEntryCount,
                        qHydrated,
                        qTotalActive
                    );
                    jobCursor = 0;
                    needsQueueRefresh = false;

                    if (!orphanIds.empty() && !stopFlag_.load(std::memory_order_relaxed)) {
                        std::unique_lock writeLock(index_.mutex);
                        for (uint32_t oid : orphanIds) {
                            if (index_.updateMetadata(oid, -1, 0, EntryFlags::HasMeta, EntryFlags::HasMeta)) {
                                dirtiedByWatchOrHydrate = true;
                            }
                        }
                        orphanIds.clear();
                    }

                    if (pendingJobs.empty()) {
                        allHydrated = true;
                        pendingJobs.clear();
                        jobEntryIds.clear();
                        if (wasHydrating) {
                            wasHydrating = false;
                            size_t hyd = 0;
                            size_t tot = 0;
                            countHydrationProgress(index_, hyd, tot);
                            publishStatus(buildReadyStatus(hyd, tot, false));
                            lastHydrationPublish = now;
                        }
                    } else if (!wasHydrating) {
                        wasHydrating = true;
                        publishStatus(buildReadyStatus(qHydrated, qTotalActive, true));
                        lastHydrationPublish = now;
                    }
                }

                if (!allHydrated && jobCursor < pendingJobs.size()) {
                    const int hydratePriority = localSettings.lazyMetadataInNtfs
                        ? THREAD_PRIORITY_LOWEST
                        : THREAD_PRIORITY_BELOW_NORMAL;
                    SetThreadPriority(GetCurrentThread(), hydratePriority);

                    std::vector<HydrateDirJob> batchJobs;
                    size_t approxFiles = 0;
                    while (jobCursor < pendingJobs.size() &&
                           batchJobs.size() < 8 &&
                           (batchJobs.empty() || approxFiles < 512)) {
                        approxFiles += pendingJobs[jobCursor].count;
                        batchJobs.push_back(pendingJobs[jobCursor]);
                        ++jobCursor;
                    }

                    struct DirWork {
                        std::wstring dirWide;
                        std::vector<HydrateTarget> targets;
                    };
                    std::vector<DirWork> dirWorks;
                    dirWorks.reserve(batchJobs.size());

                    {
                        std::shared_lock lock(index_.mutex);
                        const auto& entries = index_.entries();
                        const auto& volumes = index_.volumes();
                        for (const auto& job : batchJobs) {
                            std::string dirFullUtf8;
                            if (job.parentId == UINT32_MAX) {
                                if (job.volumeIdx < volumes.size()) {
                                    dirFullUtf8 = volumes[job.volumeIdx].rootPath;
                                }
                            } else if (job.parentId < entries.size() &&
                                       !entries[job.parentId].isDeleted() &&
                                       entries[job.parentId].isDir()) {
                                dirFullUtf8 = std::string(index_.getDirFullPath(job.parentId));
                            }

                            DirWork dw;
                            if (!dirFullUtf8.empty()) {
                                dw.dirWide = utf8ToWide(dirFullUtf8);
                            }
                            dw.targets.reserve(job.count);
                            const uint32_t endOff = job.offset + job.count;
                            for (uint32_t k = job.offset; k < endOff && k < jobEntryIds.size(); ++k) {
                                const uint32_t eid = jobEntryIds[k];
                                if (eid < entries.size() &&
                                    !entries[eid].isDeleted() &&
                                    !entries[eid].hasMeta() &&
                                    entries[eid].parentId == job.parentId &&
                                    entries[eid].volumeIdx == job.volumeIdx) {
                                    HydrateTarget t;
                                    t.id = eid;
                                    t.lowerName = std::string(index_.getLowerName(eid));
                                    t.isDir = entries[eid].isDir();
                                    dw.targets.push_back(std::move(t));
                                }
                            }
                            if (!dw.targets.empty()) {
                                dirWorks.push_back(std::move(dw));
                            }
                        }
                    }

                    std::vector<HydrateTarget> batchUpdates;
                    batchUpdates.reserve(approxFiles);
                    bool stoppedMidBatch = false;

                    for (auto& dw : dirWorks) {
                        if (stopFlag_.load(std::memory_order_relaxed)) {
                            stoppedMidBatch = true;
                            break;
                        }
                        if (dw.targets.size() > 1) {
                            std::sort(dw.targets.begin(), dw.targets.end(),
                                [](const HydrateTarget& a, const HydrateTarget& b) {
                                    return a.lowerName < b.lowerName;
                                });
                        }
                        bool dirEnumSucceeded = false;
                        if (!dw.dirWide.empty()) {
                            const std::wstring pattern = buildDirWildcardPattern(dw.dirWide);
                            WIN32_FIND_DATAW fd{};
                            HANDLE hFind = FindFirstFileExW(
                                pattern.c_str(),
                                FindExInfoBasic,
                                &fd,
                                FindExSearchNameMatch,
                                nullptr,
                                FIND_FIRST_EX_LARGE_FETCH
                            );
                            if (hFind != INVALID_HANDLE_VALUE) {
                                do {
                                    if (stopFlag_.load(std::memory_order_relaxed)) {
                                        stoppedMidBatch = true;
                                        break;
                                    }
                                    if (fd.cFileName[0] == L'.' &&
                                        (fd.cFileName[1] == L'\0' ||
                                         (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                                        continue;
                                    }
                                    const std::string childLower = toLowerUtf8(wideToUtf8(fd.cFileName));
                                    auto it = std::lower_bound(
                                        dw.targets.begin(),
                                        dw.targets.end(),
                                        childLower,
                                        [](const HydrateTarget& t, const std::string& key) {
                                            return t.lowerName < key;
                                        });
                                    while (it != dw.targets.end() && it->lowerName == childLower) {
                                        it->matched = true;
                                        it->fileSize = it->isDir
                                            ? -1
                                            : static_cast<int64_t>(
                                                (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
                                        it->mtime =
                                            (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                            fd.ftLastWriteTime.dwLowDateTime;
                                        it->flagsMask = EntryFlags::HasMeta | EntryFlags::IsHidden | EntryFlags::IsSystem;
                                        it->flagsValue = EntryFlags::HasMeta;
                                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) {
                                            it->flagsValue |= EntryFlags::IsHidden;
                                        }
                                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) {
                                            it->flagsValue |= EntryFlags::IsSystem;
                                        }
                                        ++it;
                                    }
                                } while (FindNextFileW(hFind, &fd));
                                const DWORD findErr = GetLastError();
                                FindClose(hFind);
                                if (!stoppedMidBatch && findErr == ERROR_NO_MORE_FILES) {
                                    dirEnumSucceeded = true;
                                }
                            }
                        }
                        if (stoppedMidBatch) {
                            break;
                        }
                        for (auto& t : dw.targets) {
                            // Do not mark EntryFlags::HasMeta when directory enumeration failed transiently.
                            if (dirEnumSucceeded || t.matched) {
                                batchUpdates.push_back(std::move(t));
                            }
                        }
                    }

                    if (!stoppedMidBatch && !batchUpdates.empty()) {
                        std::unique_lock writeLock(index_.mutex);
                        for (const auto& u : batchUpdates) {
                            if (index_.updateMetadata(u.id, u.fileSize, u.mtime, u.flagsMask, u.flagsValue)) {
                                dirtiedByWatchOrHydrate = true;
                            }
                        }
                    }

                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

                    if (stoppedMidBatch || stopFlag_.load(std::memory_order_relaxed)) {
                        break;
                    }

                    if (jobCursor >= pendingJobs.size()) {
                        size_t curEntryCount = 0;
                        {
                            std::shared_lock lock(index_.mutex);
                            curEntryCount = index_.entries().size();
                        }
                        if (curEntryCount != knownEntryCount) {
                            needsQueueRefresh = true;
                        } else {
                            allHydrated = true;
                            pendingJobs.clear();
                            jobEntryIds.clear();
                            if (wasHydrating) {
                                wasHydrating = false;
                                size_t hyd = 0;
                                size_t tot = 0;
                                countHydrationProgress(index_, hyd, tot);
                                publishStatus(buildReadyStatus(hyd, tot, false));
                                lastHydrationPublish = std::chrono::steady_clock::now();
                            }
                        }
                    } else if (wasHydrating) {
                        const auto afterTick = std::chrono::steady_clock::now();
                        if (afterTick - lastHydrationPublish >= std::chrono::seconds(2)) {
                            size_t hyd = 0;
                            size_t tot = 0;
                            countHydrationProgress(index_, hyd, tot);
                            publishStatus(buildReadyStatus(hyd, tot, true));
                            lastHydrationPublish = afterTick;
                        }
                    }
                }
            } else if (wasHydrating) {
                wasHydrating = false;
                size_t hyd = 0;
                size_t tot = 0;
                countHydrationProgress(index_, hyd, tot);
                publishStatus(buildReadyStatus(hyd, tot, false));
                lastHydrationPublish = now;
            }

            DWORD waitMs = 5000;
            if (doHydrate && !allHydrated) {
                waitMs = !localSettings.lazyMetadataInNtfs ? 10 : 40;
            }

            HANDLE waitHandles[3]{};
            DWORD waitCount = 0;
            int stopIdx = -1;
            int gapIdx = -1;
            int wakeIdx = -1;
            if (stopEvent_) {
                stopIdx = static_cast<int>(waitCount);
                waitHandles[waitCount++] = stopEvent_;
            }
            if (gapEvent) {
                gapIdx = static_cast<int>(waitCount);
                waitHandles[waitCount++] = gapEvent;
            }
            if (wakeEvent_) {
                wakeIdx = static_cast<int>(waitCount);
                waitHandles[waitCount++] = wakeEvent_;
            }
            if (waitCount > 0) {
                const DWORD waitRes = WaitForMultipleObjects(waitCount, waitHandles, FALSE, waitMs);
                if (stopIdx >= 0 && waitRes == WAIT_OBJECT_0 + static_cast<DWORD>(stopIdx)) {
                    break;
                }
                if (gapIdx >= 0 && waitRes == WAIT_OBJECT_0 + static_cast<DWORD>(gapIdx)) {
                    break;
                }
                if (wakeIdx >= 0 && waitRes == WAIT_OBJECT_0 + static_cast<DWORD>(wakeIdx)) {
                    ResetEvent(wakeEvent_);
                }
            }
        }

        if (watchStop) {
            SetEvent(watchStop);
        }
        for (auto& wt : watcherThreads) {
            if (wt.joinable()) wt.join();
        }
        if (watchStop) {
            CloseHandle(watchStop);
        }
        if (gapEvent) {
            CloseHandle(gapEvent);
        }

        if (stopFlag_.load(std::memory_order_relaxed)) {
            const bool indexModifiedWhileWatching = (index_.epoch() != lastSavedEpoch);
            if (index_.activeCount() > 0 && (dirtiedByWatchOrHydrate || indexModifiedWhileWatching)) {
                saveIndexCache(index_, localSettings, cachePath_);
            }
            return;
        }

        if (gapOrOverflow.load(std::memory_order_relaxed)) {
            if (stopEvent_ != nullptr) {
                if (WaitForSingleObject(stopEvent_, 1500) == WAIT_OBJECT_0) {
                    return;
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            }
            if (stopFlag_.load(std::memory_order_relaxed)) {
                return;
            }
            freshBuild = true;
            continue;
        }

        return;
    }
}

} // namespace searcher
