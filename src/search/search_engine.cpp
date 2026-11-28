#include "search/search_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace searcher {

namespace {

void joinInto(std::string& dst, std::string_view parent, std::string_view child) {
    dst.clear();
    if (parent.empty()) {
        dst.assign(child);
        return;
    }
    dst.reserve(parent.size() + 1 + child.size());
    dst.append(parent);
    if (parent.back() != '\\') {
        dst.push_back('\\');
    }
    dst.append(child);
}

size_t countUtf16Units(std::string_view utf8) noexcept {
    size_t units = 0;
    size_t i = 0;
    const size_t n = utf8.size();
    while (i < n) {
        const unsigned char b = static_cast<unsigned char>(utf8[i]);
        if (b < 0x80U) {
            ++i;
            ++units;
        } else if ((b & 0xE0U) == 0xC0U && i + 1 < n) {
            i += 2;
            ++units;
        } else if ((b & 0xF0U) == 0xE0U && i + 2 < n) {
            i += 3;
            ++units;
        } else if ((b & 0xF8U) == 0xF0U && i + 3 < n) {
            i += 4;
            units += 2;
        } else {
            ++i;
            ++units;
        }
    }
    return units;
}

ParsedQuery mergeQueries(const ParsedQuery& userQ, const ParsedQuery& chipQ, bool& outImpossible) {
    outImpossible = false;
    ParsedQuery merged;

    if (userQ.typeFilter != TypeFilter::All && chipQ.typeFilter != TypeFilter::All &&
        userQ.typeFilter != chipQ.typeFilter) {
        outImpossible = true;
        return merged;
    }
    merged.typeFilter =
        (userQ.typeFilter != TypeFilter::All) ? userQ.typeFilter : chipQ.typeFilter;
    merged.excludeFolders = userQ.excludeFolders || chipQ.excludeFolders;
    merged.excludeFiles = userQ.excludeFiles || chipQ.excludeFiles;

    if (merged.excludeFolders && merged.excludeFiles) {
        outImpossible = true;
        return merged;
    }
    if ((merged.typeFilter == TypeFilter::Folders && merged.excludeFolders) ||
        (merged.typeFilter == TypeFilter::Files && merged.excludeFiles)) {
        outImpossible = true;
        return merged;
    }
    if (merged.typeFilter == TypeFilter::All) {
        if (merged.excludeFolders) {
            merged.typeFilter = TypeFilter::Files;
        } else if (merged.excludeFiles) {
            merged.typeFilter = TypeFilter::Folders;
        }
    }

    if (!userQ.driveFilter.empty() && !chipQ.driveFilter.empty() &&
        userQ.driveFilter != chipQ.driveFilter) {
        outImpossible = true;
        return merged;
    }
    merged.driveFilter = !userQ.driveFilter.empty() ? userQ.driveFilter : chipQ.driveFilter;

    auto appendUniqueStr = [](std::vector<std::string>& dst, const std::vector<std::string>& src) {
        for (const auto& s : src) {
            if (std::find(dst.begin(), dst.end(), s) == dst.end()) {
                dst.push_back(s);
            }
        }
    };
    appendUniqueStr(merged.excludedDrives, userQ.excludedDrives);
    appendUniqueStr(merged.excludedDrives, chipQ.excludedDrives);

    if (!merged.driveFilter.empty() &&
        std::find(merged.excludedDrives.begin(), merged.excludedDrives.end(),
                  merged.driveFilter) != merged.excludedDrives.end()) {
        outImpossible = true;
        return merged;
    }

    auto appendUniqueExts = [](std::vector<std::string>& dstExts,
                               std::vector<uint16_t>& dstHashes,
                               const std::vector<std::string>& srcExts,
                               const std::vector<uint16_t>& srcHashes) {
        for (size_t i = 0; i < srcExts.size(); ++i) {
            if (std::find(dstExts.begin(), dstExts.end(), srcExts[i]) == dstExts.end()) {
                dstExts.push_back(srcExts[i]);
                dstHashes.push_back(srcHashes[i]);
            }
        }
    };
    appendUniqueExts(merged.excludedExtensions, merged.excludedExtHashes,
                     userQ.excludedExtensions, userQ.excludedExtHashes);
    appendUniqueExts(merged.excludedExtensions, merged.excludedExtHashes,
                     chipQ.excludedExtensions, chipQ.excludedExtHashes);

    if (userQ.extensions.empty()) {
        merged.extensions = chipQ.extensions;
        merged.extHashes = chipQ.extHashes;
    } else if (chipQ.extensions.empty()) {
        merged.extensions = userQ.extensions;
        merged.extHashes = userQ.extHashes;
    } else {
        for (size_t i = 0; i < userQ.extensions.size(); ++i) {
            if (std::find(chipQ.extensions.begin(), chipQ.extensions.end(),
                          userQ.extensions[i]) != chipQ.extensions.end()) {
                merged.extensions.push_back(userQ.extensions[i]);
                merged.extHashes.push_back(userQ.extHashes[i]);
            }
        }
        if (merged.extensions.empty()) {
            outImpossible = true;
            return merged;
        }
    }

    if (!merged.extensions.empty() && !merged.excludedExtensions.empty()) {
        std::vector<std::string> filteredExts;
        std::vector<uint16_t> filteredHashes;
        filteredExts.reserve(merged.extensions.size());
        filteredHashes.reserve(merged.extHashes.size());
        for (size_t i = 0; i < merged.extensions.size(); ++i) {
            if (std::find(merged.excludedExtensions.begin(),
                          merged.excludedExtensions.end(),
                          merged.extensions[i]) == merged.excludedExtensions.end()) {
                filteredExts.push_back(std::move(merged.extensions[i]));
                filteredHashes.push_back(merged.extHashes[i]);
            }
        }
        merged.extensions = std::move(filteredExts);
        merged.extHashes = std::move(filteredHashes);
        if (merged.extensions.empty()) {
            outImpossible = true;
            return merged;
        }
    }

    merged.terms.reserve(userQ.terms.size() + chipQ.terms.size());
    merged.terms.insert(merged.terms.end(), userQ.terms.begin(), userQ.terms.end());
    merged.terms.insert(merged.terms.end(), chipQ.terms.begin(), chipQ.terms.end());

    merged.negatedTerms.reserve(userQ.negatedTerms.size() + chipQ.negatedTerms.size());
    merged.negatedTerms.insert(merged.negatedTerms.end(), userQ.negatedTerms.begin(),
                               userQ.negatedTerms.end());
    merged.negatedTerms.insert(merged.negatedTerms.end(), chipQ.negatedTerms.begin(),
                               chipQ.negatedTerms.end());

    merged.pathFilters.reserve(userQ.pathFilters.size() + chipQ.pathFilters.size());
    merged.pathFilters.insert(merged.pathFilters.end(), userQ.pathFilters.begin(),
                              userQ.pathFilters.end());
    merged.pathFilters.insert(merged.pathFilters.end(), chipQ.pathFilters.begin(),
                              chipQ.pathFilters.end());

    appendUniqueStr(merged.excludedPathFilters, userQ.excludedPathFilters);
    appendUniqueStr(merged.excludedPathFilters, chipQ.excludedPathFilters);

    auto combineMin = [](std::optional<int64_t> a, std::optional<int64_t> b) -> std::optional<int64_t> {
        if (a && b) return (std::max)(*a, *b);
        return a ? a : b;
    };
    auto combineMax = [](std::optional<int64_t> a, std::optional<int64_t> b) -> std::optional<int64_t> {
        if (a && b) return (std::min)(*a, *b);
        return a ? a : b;
    };
    auto combineMinU = [](std::optional<uint64_t> a, std::optional<uint64_t> b) -> std::optional<uint64_t> {
        if (a && b) return (std::max)(*a, *b);
        return a ? a : b;
    };
    auto combineMaxU = [](std::optional<uint64_t> a, std::optional<uint64_t> b) -> std::optional<uint64_t> {
        if (a && b) return (std::min)(*a, *b);
        return a ? a : b;
    };

    merged.minSize = combineMin(userQ.minSize, chipQ.minSize);
    merged.maxSize = combineMax(userQ.maxSize, chipQ.maxSize);
    if (merged.minSize && merged.maxSize && *merged.minSize > *merged.maxSize) {
        outImpossible = true;
        return merged;
    }

    merged.minModified = combineMinU(userQ.minModified, chipQ.minModified);
    merged.maxModified = combineMaxU(userQ.maxModified, chipQ.maxModified);
    if (merged.minModified && merged.maxModified && *merged.minModified > *merged.maxModified) {
        outImpossible = true;
        return merged;
    }

    return merged;
}

bool shouldMatchPathWildcardWithLeadingSubdirScore(std::string_view fullPath,
                                                   const QueryTerm& term) noexcept {
    if (!term.isPathQuery || !term.hasWildcard || term.lower.empty()) {
        return false;
    }
    if (term.lower.front() == '*') {
        return false;
    }
    if (term.lower.size() >= 2 && term.lower[1] == ':') {
        return false;
    }
    size_t pos = fullPath.find('\\');
    while (pos != std::string_view::npos) {
        if (wildcardMatch(fullPath.substr(pos + 1), term.lower)) {
            return true;
        }
        pos = fullPath.find('\\', pos + 1);
    }
    return false;
}

bool shouldMatchPathWildcardWithLeadingSubdir(std::string_view fullPath,
                                              const QueryTerm& term,
                                              MatchResult& outRes) {
    if (shouldMatchPathWildcardWithLeadingSubdirScore(fullPath, term)) {
        outRes.matched = true;
        outRes.score = 300;
        return true;
    }
    return false;
}

struct Candidate {
    uint32_t id = 0;
    int score = 0;
    bool isDir = false;
};

bool passesNonTermFilters(
    const FileIndex& index,
    const FileEntry& e,
    uint32_t id,
    const AppSettings& cfg,
    const ParsedQuery& q,
    const std::vector<uint8_t>& allowedVolume,
    const std::vector<uint8_t>& blockedVolume,
    const std::vector<std::string>& negatedPathNorm,
    bool hasExtFilter,
    bool hasExcludedExtFilter,
    bool hasExcludedDrive,
    bool hasSizeFilter,
    bool hasDateFilter,
    std::string& scratchLowerFullPath) {
    if (e.isDeleted()) {
        return false;
    }
    if (!cfg.showHiddenFiles && e.isHidden()) {
        return false;
    }
    if (!cfg.showSystemFiles && e.isSystem()) {
        return false;
    }

    const bool isDir = e.isDir();
    if (q.typeFilter == TypeFilter::Folders && !isDir) {
        return false;
    }
    if (q.typeFilter == TypeFilter::Files && isDir) {
        return false;
    }
    if (q.excludeFolders && isDir) {
        return false;
    }
    if (q.excludeFiles && !isDir) {
        return false;
    }

    if (!q.driveFilter.empty()) {
        if (e.volumeIdx >= allowedVolume.size() || !allowedVolume[e.volumeIdx]) {
            return false;
        }
    }
    if (hasExcludedDrive) {
        if (e.volumeIdx < blockedVolume.size() && blockedVolume[e.volumeIdx]) {
            return false;
        }
    }

    if (hasExtFilter) {
        if (isDir || e.extHash == 0) {
            return false;
        }
        bool hashHit = false;
        for (uint16_t h : q.extHashes) {
            if (e.extHash == h) {
                hashHit = true;
                break;
            }
        }
        if (!hashHit) {
            return false;
        }
        const std::string_view lowerExt = index.getLowerExt(id);
        bool exactExtHit = false;
        for (const auto& allowedExt : q.extensions) {
            if (lowerExt == allowedExt) {
                exactExtHit = true;
                break;
            }
        }
        if (!exactExtHit) {
            return false;
        }
    }

    if (hasExcludedExtFilter && !isDir && e.extHash != 0) {
        bool hashHit = false;
        for (uint16_t h : q.excludedExtHashes) {
            if (e.extHash == h) {
                hashHit = true;
                break;
            }
        }
        if (hashHit) {
            const std::string_view lowerExt = index.getLowerExt(id);
            for (const auto& badExt : q.excludedExtensions) {
                if (lowerExt == badExt) {
                    return false;
                }
            }
        }
    }

    if (hasSizeFilter) {
        if (isDir || e.fileSize < 0) {
            return false;
        }
        if (q.minSize && e.fileSize < *q.minSize) {
            return false;
        }
        if (q.maxSize && e.fileSize > *q.maxSize) {
            return false;
        }
    }

    if (hasDateFilter) {
        if (e.lastWriteTime == 0) {
            return false;
        }
        if (q.minModified && e.lastWriteTime < *q.minModified) {
            return false;
        }
        if (q.maxModified && e.lastWriteTime > *q.maxModified) {
            return false;
        }
    }

    const std::string_view lowerName = index.getLowerName(id);
    bool builtFull = false;
    auto ensureFull = [&]() -> const std::string& {
        if (!builtFull) {
            joinInto(scratchLowerFullPath, index.getParentLowerPath(id), lowerName);
            builtFull = true;
        }
        return scratchLowerFullPath;
    };

    if (!q.negatedTerms.empty()) {
        for (size_t nIdx = 0; nIdx < q.negatedTerms.size(); ++nIdx) {
            if (lowerName.find(q.negatedTerms[nIdx]) != std::string_view::npos) {
                return false;
            }
            if (ensureFull().find(negatedPathNorm[nIdx]) != std::string::npos) {
                return false;
            }
        }
    }

    if (!q.pathFilters.empty()) {
        const std::string& full = ensureFull();
        for (const auto& pf : q.pathFilters) {
            if (full.find(pf) == std::string::npos) {
                return false;
            }
        }
    }

    if (!q.excludedPathFilters.empty()) {
        const std::string& full = ensureFull();
        for (const auto& epf : q.excludedPathFilters) {
            if (full.find(epf) != std::string::npos) {
                return false;
            }
        }
    }

    return true;
}

}  // namespace

SearchEngine::SearchEngine(FileIndex& index, FrecencyStore& frecency)
    : index_(index), frecency_(frecency) {
    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int totalScanThreads = std::clamp(hw == 0 ? 2u : hw, 2u, 6u);
    const unsigned int helperCount = totalScanThreads > 1 ? (totalScanThreads - 1) : 0;
    poolThreads_.reserve(helperCount);
    for (unsigned int i = 0; i < helperCount; ++i) {
        poolThreads_.emplace_back(&SearchEngine::poolLoop, this, static_cast<size_t>(i + 1));
    }
    worker_ = std::thread(&SearchEngine::workerLoop, this);
}

SearchEngine::~SearchEngine() {
    stop();
}

void SearchEngine::updateSettings(const AppSettings& settings) {
    std::lock_guard<std::mutex> lock(settingsMutex_);
    settings_ = settings;
}

void SearchEngine::stop() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        stopping_.store(true, std::memory_order_release);
        generation_.fetch_add(1, std::memory_order_release);
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }

    {
        std::lock_guard<std::mutex> lock(poolMutex_);
        poolStop_ = true;
    }
    poolStartCv_.notify_all();
    for (auto& t : poolThreads_) {
        if (t.joinable()) {
            t.join();
        }
    }
    poolThreads_.clear();
}

void SearchEngine::poolLoop(size_t workerIdx) {
    uint64_t seenEpoch = 0;
    for (;;) {
        std::function<void(size_t, size_t)> task;
        size_t totalWorkers = 1;
        {
            std::unique_lock<std::mutex> lock(poolMutex_);
            poolStartCv_.wait(lock, [&]() {
                return poolStop_ || poolTaskEpoch_ != seenEpoch;
            });
            if (poolStop_) {
                return;
            }
            seenEpoch = poolTaskEpoch_;
            task = poolTask_;
            totalWorkers = 1 + poolThreads_.size();
        }
        if (task) {
            task(workerIdx, totalWorkers);
        }
        {
            std::lock_guard<std::mutex> lock(poolMutex_);
            if (poolActiveCount_ > 0) {
                --poolActiveCount_;
            }
            if (poolActiveCount_ == 0) {
                poolDoneCv_.notify_all();
            }
        }
    }
}

template <typename Fn>
void SearchEngine::runParallel(Fn&& fn) {
    if (poolThreads_.empty() || stopping_.load(std::memory_order_acquire)) {
        fn(size_t{0}, size_t{1});
        return;
    }
    std::lock_guard<std::mutex> dispatchLock(poolDispatchMutex_);
    const size_t totalWorkers = 1 + poolThreads_.size();
    {
        std::lock_guard<std::mutex> lock(poolMutex_);
        if (poolStop_) {
            fn(size_t{0}, size_t{1});
            return;
        }
        poolTask_ = std::ref(fn);
        poolActiveCount_ = poolThreads_.size();
        ++poolTaskEpoch_;
    }
    poolStartCv_.notify_all();

    fn(size_t{0}, totalWorkers);

    {
        std::unique_lock<std::mutex> lock(poolMutex_);
        poolDoneCv_.wait(lock, [&]() { return poolActiveCount_ == 0; });
        poolTask_ = nullptr;
    }
}

void SearchEngine::searchAsync(const SearchRequest& req,
                               std::function<void(SearchResponse)> onComplete) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_.load(std::memory_order_acquire)) {
            return;
        }
        const uint64_t nextGen = generation_.fetch_add(1, std::memory_order_acq_rel) + 1ULL;
        pendingReq_ = req;
        pendingCallback_ = std::move(onComplete);
        pendingGen_ = nextGen;
        hasPending_ = true;
    }
    cv_.notify_one();
}

void SearchEngine::workerLoop() {
    while (true) {
        SearchRequest req;
        std::function<void(SearchResponse)> cb;
        uint64_t myGen = 0;

        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            cv_.wait(lock, [this]() {
                return stopping_.load(std::memory_order_acquire) || hasPending_;
            });
            if (stopping_.load(std::memory_order_acquire)) {
                break;
            }
            req = std::move(pendingReq_);
            cb = std::move(pendingCallback_);
            myGen = pendingGen_;
            hasPending_ = false;
        }

        SearchResponse resp = searchSync(req, &generation_, myGen);

        if (stopping_.load(std::memory_order_acquire) ||
            generation_.load(std::memory_order_acquire) != myGen) {
            continue;
        }
        if (cb) {
            cb(std::move(resp));
        }
    }
}

SearchResponse SearchEngine::searchSync(const SearchRequest& req,
                                        const std::atomic<uint64_t>* cancelGen,
                                        uint64_t myGen) {
    const auto tStart = std::chrono::steady_clock::now();

    SearchResponse response;
    response.requestId = req.requestId;

    auto isCancelled = [cancelGen, myGen]() -> bool {
        return cancelGen != nullptr &&
               cancelGen->load(std::memory_order_relaxed) != myGen;
    };

    if (isCancelled()) {
        return response;
    }

    AppSettings cfg;
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        cfg = settings_;
    }

    const ParsedQuery userQ = parseQuery(req.query);
    const ParsedQuery chipQ = parseQuery(req.chipQuery);
    bool impossible = false;
    const ParsedQuery q = mergeQueries(userQ, chipQ, impossible);

    if (impossible || q.isEmpty()) {
        const auto tEnd = std::chrono::steady_clock::now();
        response.elapsedMs =
            std::chrono::duration<double, std::milli>(tEnd - tStart).count();
        return response;
    }

    int effectiveLimit = req.limit;
    if (effectiveLimit <= 0) {
        effectiveLimit = cfg.maxResults > 0 ? cfg.maxResults : 500;
    }
    if (effectiveLimit <= 0) {
        effectiveLimit = 1;
    }

    std::vector<std::string> negatedPathNorm;
    negatedPathNorm.reserve(q.negatedTerms.size());
    for (const auto& neg : q.negatedTerms) {
        std::string norm = neg;
        std::replace(norm.begin(), norm.end(), '/', '\\');
        negatedPathNorm.push_back(std::move(norm));
    }

    bool anyPathTerm = false;
    bool canBuildJoinedTerm = (q.terms.size() >= 2);
    for (const auto& t : q.terms) {
        if (t.isPathQuery) {
            anyPathTerm = true;
            canBuildJoinedTerm = false;
        }
        if (t.hasWildcard || t.isQuoted) {
            canBuildJoinedTerm = false;
        }
    }

    QueryTerm joinedTerm;
    if (canBuildJoinedTerm) {
        for (const auto& t : q.terms) {
            joinedTerm.raw += t.raw;
            joinedTerm.lower += t.lower;
        }
        if (joinedTerm.lower.size() < 4) {
            canBuildJoinedTerm = false;
        }
    }

    std::vector<PreparedTerm> preparedTerms;
    preparedTerms.reserve(q.terms.size());
    for (const auto& t : q.terms) {
        preparedTerms.push_back(prepareTerm(t));
    }
    PreparedTerm joinedPrepared;
    if (canBuildJoinedTerm) {
        joinedPrepared = prepareTerm(joinedTerm);
    }

    const bool hasSizeFilter = q.minSize.has_value() || q.maxSize.has_value();
    const bool hasDateFilter = q.minModified.has_value() || q.maxModified.has_value();
    const bool hasExtFilter = !q.extHashes.empty();
    const bool hasExcludedExtFilter = !q.excludedExtHashes.empty();
    const bool hasExcludedDrive = !q.excludedDrives.empty();
    const bool useFrecency = cfg.frecencyEnabled && (frecency_.size() > 0);
    const bool applyPathTierPenalty = !anyPathTerm && q.pathFilters.empty();

    std::shared_lock<std::shared_mutex> indexLock(index_.mutex);
    const auto& entries = index_.entries();
    const auto& volumes = index_.volumes();

    std::shared_ptr<const FrecencySnapshot> frecencySnap;
    if (useFrecency) {
        const uint64_t curEpoch = index_.epoch();
        const uint64_t curFrecVer = frecency_.version();
        const uint64_t nowSec = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
        const uint64_t curBucket = nowSec / 300ULL;

        {
            std::lock_guard<std::mutex> cacheLock(frecencyCacheMutex_);
            if (frecencyCache_ &&
                frecencyCache_->indexEpoch == curEpoch &&
                frecencyCache_->frecencyVersion == curFrecVer &&
                frecencyCache_->timeBucket == curBucket) {
                frecencySnap = frecencyCache_;
            }
        }

        if (!frecencySnap) {
            auto built = std::make_shared<FrecencySnapshot>();
            built->indexEpoch = curEpoch;
            built->frecencyVersion = curFrecVer;
            built->timeBucket = curBucket;

            const auto boosts = frecency_.snapshotBoosts();
            if (!boosts.empty()) {
                built->sorted.reserve(boosts.size());
                for (const auto& [pathLower, boost] : boosts) {
                    if (auto hitId = index_.findByPathLower(pathLower); hitId.has_value()) {
                        built->sorted.emplace_back(*hitId, boost);
                    }
                }
                if (!built->sorted.empty()) {
                    if (built->sorted.size() > 32) {
                        built->map.reserve(built->sorted.size() * 2);
                        for (const auto& [fid, b] : built->sorted) {
                            built->map[fid] = b;
                        }
                        built->sorted.clear();
                        built->sorted.shrink_to_fit();
                    } else {
                        std::sort(built->sorted.begin(), built->sorted.end(),
                                  [](const auto& a, const auto& b) { return a.first < b.first; });
                    }
                }
            }

            std::shared_ptr<const FrecencySnapshot> constBuilt = std::move(built);
            {
                std::lock_guard<std::mutex> cacheLock(frecencyCacheMutex_);
                frecencyCache_ = constBuilt;
            }
            frecencySnap = std::move(constBuilt);
        }
    }
    const bool hasFrecencyBoosts =
        frecencySnap && (!frecencySnap->map.empty() || !frecencySnap->sorted.empty());
    auto lookupFrecencyBoost = [&](uint32_t id) noexcept -> int {
        if (!hasFrecencyBoosts) return 0;
        if (!frecencySnap->map.empty()) {
            auto it = frecencySnap->map.find(id);
            return (it != frecencySnap->map.end()) ? it->second : 0;
        }
        for (const auto& [fid, b] : frecencySnap->sorted) {
            if (fid == id) return b;
            if (fid > id) break;
        }
        return 0;
    };

    auto volumeDriveLower = [](const VolumeInfo& v) noexcept -> char {
        if (!v.driveLetter.empty()) {
            return static_cast<char>(
                std::tolower(static_cast<unsigned char>(v.driveLetter[0])));
        }
        if (!v.rootPathLower.empty()) {
            return v.rootPathLower[0];
        }
        return '\0';
    };

    std::vector<uint8_t> allowedVolume(volumes.size(), 1);
    if (!q.driveFilter.empty()) {
        const char targetDrive = q.driveFilter[0];
        for (size_t v = 0; v < volumes.size(); ++v) {
            const char d = volumeDriveLower(volumes[v]);
            allowedVolume[v] = (d != '\0' && d == targetDrive) ? 1 : 0;
        }
    }

    std::vector<uint8_t> blockedVolume(volumes.size(), 0);
    if (hasExcludedDrive) {
        for (size_t v = 0; v < volumes.size(); ++v) {
            const char d = volumeDriveLower(volumes[v]);
            if (d != '\0') {
                for (const auto& ed : q.excludedDrives) {
                    if (!ed.empty() && ed[0] == d) {
                        blockedVolume[v] = 1;
                        break;
                    }
                }
            }
        }
    }

    struct MatchedFolder {
        uint32_t id = 0;
        int baseScore = 0;
    };

    struct WorkerBuckets {
        std::vector<Candidate> direct;
        std::vector<Candidate> weakFallback;
        std::vector<Candidate> fuzzy;
        std::vector<MatchedFolder> exactFolders;
    };

    const uint32_t totalEntries = static_cast<uint32_t>(entries.size());
    const bool useParallel = (totalEntries >= 16384U && !poolThreads_.empty());
    const size_t maxWorkers = useParallel ? (1 + poolThreads_.size()) : 1;
    std::vector<WorkerBuckets> buckets(maxWorkers);

    auto applyFinalAdjustments = [&](uint32_t id, int baseScore, bool isDir, bool isDirectMatch) noexcept -> int {
        int finalScore = baseScore;
        if (applyPathTierPenalty) {
            const uint8_t tier = index_.getParentPathTier(id);
            const int penalty = (tier == 2) ? 280 : ((tier == 1) ? 100 : 0);
            if (penalty > 0) {
                if (q.terms.empty()) {
                    finalScore -= penalty;
                } else {
                    finalScore = (std::max)(isDirectMatch ? 10 : 1, finalScore - penalty);
                }
            }
        }
        if (cfg.foldersFirst && isDir) {
            finalScore += 35;
        }
        if (hasFrecencyBoosts) {
            finalScore += lookupFrecencyBoost(id);
        }
        return finalScore;
    };

    // Pass 1: Direct-only scan (zero heap allocations)
    auto runDirectPass = [&](size_t workerIdx, size_t totalWorkers) {
        WorkerBuckets& out = buckets[workerIdx];
        const uint32_t chunkSize = (totalEntries + static_cast<uint32_t>(totalWorkers) - 1U) /
                                   static_cast<uint32_t>(totalWorkers);
        const uint32_t beginIdx = static_cast<uint32_t>(workerIdx) * chunkSize;
        const uint32_t endIdx = (std::min)(totalEntries, beginIdx + chunkSize);
        if (beginIdx >= endIdx) {
            return;
        }

        std::string scratchLowerFullPath;
        std::string scratchOrigFullPath;
        scratchLowerFullPath.reserve(260);
        scratchOrigFullPath.reserve(260);

        const bool multiWord = (preparedTerms.size() >= 2);
        const bool allNonPathTerms = !anyPathTerm;

        for (uint32_t i = beginIdx; i < endIdx; ++i) {
            if ((i & 1023U) == 0 && isCancelled()) {
                return;
            }

            const FileEntry& e = entries[i];
            if (!passesNonTermFilters(index_, e, i, cfg, q, allowedVolume, blockedVolume,
                                      negatedPathNorm, hasExtFilter, hasExcludedExtFilter,
                                      hasExcludedDrive, hasSizeFilter, hasDateFilter,
                                      scratchLowerFullPath)) {
                continue;
            }

            const bool isDir = e.isDir();
            if (preparedTerms.empty()) {
                const int finalScore = applyFinalAdjustments(i, 0, isDir, true);
                out.direct.push_back(Candidate{i, finalScore, isDir});
                continue;
            }

            const std::string_view lowerName = index_.getLowerName(i);
            const std::string_view origName = index_.getName(i);
            const std::string_view parentLower = index_.getParentLowerPath(i);

            bool builtLowerFull = false;
            auto ensureLowerFull = [&]() -> const std::string& {
                if (!builtLowerFull) {
                    joinInto(scratchLowerFullPath, parentLower, lowerName);
                    builtLowerFull = true;
                }
                return scratchLowerFullPath;
            };
            bool builtOrigFull = false;
            auto ensureOrigFull = [&]() -> const std::string& {
                if (!builtOrigFull) {
                    joinInto(scratchOrigFullPath, index_.getParentPath(i), origName);
                    builtOrigFull = true;
                }
                return scratchOrigFullPath;
            };

            bool allTermsMatched = true;
            bool allTermsDirect = true;
            int termsScore = 0;
            int termDirectScores[16]{};
            bool anyNameBoundaryHit = false;

            for (size_t ti = 0; ti < preparedTerms.size(); ++ti) {
                const auto& pt = preparedTerms[ti];
                const auto& term = *pt.term;
                int score = 0;
                bool termDirect = false;

                if (term.isPathQuery) {
                    const std::string& fullLow = ensureLowerFull();
                    const std::string& fullOrig = ensureOrigFull();
                    score = matchNameDirectScore(fullLow, fullOrig, pt);
                    if (score == 0 && shouldMatchPathWildcardWithLeadingSubdirScore(fullLow, term)) {
                        score = 300;
                    }
                    termDirect = (score >= 250);
                } else if (cfg.matchFullPathByDefault) {
                    score = matchNameDirectScore(lowerName, origName, pt);
                    if (score > 0 && (!multiWord || term.lower.size() > 4 || score >= 370 ||
                                      term.hasWildcard || term.isQuoted)) {
                        termDirect = (score >= 250);
                    } else {
                        const std::string& fullLow = ensureLowerFull();
                        const std::string& fullOrig = ensureOrigFull();
                        const int pathScore = matchNameDirectScore(fullLow, fullOrig, pt);
                        if (pathScore > 0) {
                            score = (std::max)(25, pathScore / 2);
                            termDirect = (score >= 185);
                        } else {
                            score = 0;
                        }
                    }
                } else {
                    score = matchNameDirectScore(lowerName, origName, pt);
                    if (score > 0) {
                        const bool shortMultiWordNoise =
                            multiWord && !term.hasWildcard && !term.isQuoted &&
                            term.lower.size() <= 4 && score >= 250 && score < 370;
                        termDirect = (score >= 250) && !shortMultiWordNoise;
                        if (score >= 370) {
                            anyNameBoundaryHit = true;
                        }
                    }
                }

                if (ti < 16) {
                    termDirectScores[ti] = termDirect ? score : 0;
                }

                if (score == 0) {
                    allTermsMatched = false;
                    allTermsDirect = false;
                    if (!multiWord || !allNonPathTerms) {
                        break;
                    }
                } else {
                    if (!termDirect) {
                        allTermsDirect = false;
                    }
                    termsScore += score;
                }
            }

            int baseScore = 0;
            bool isDirectMatch = false;
            bool matchedViaJoined = false;
            bool adjacentChain = false;

            if (allTermsMatched && allTermsDirect) {
                baseScore = termsScore;
                isDirectMatch = true;

                if (multiWord && allNonPathTerms) {
                    size_t scanPos = 0;
                    adjacentChain = true;
                    for (size_t ti = 0; ti < q.terms.size(); ++ti) {
                        const auto& t = q.terms[ti];
                        if (t.hasWildcard || t.lower.empty()) {
                            adjacentChain = false;
                            break;
                        }
                        if (ti == 0) {
                            const size_t p = lowerName.find(t.lower);
                            if (p == std::string_view::npos) {
                                adjacentChain = false;
                                break;
                            }
                            scanPos = p + t.lower.size();
                        } else {
                            while (scanPos < lowerName.size()) {
                                const char ch = lowerName[scanPos];
                                if (ch == ' ' || ch == '_' || ch == '-' || ch == '.' || ch == '\'') {
                                    ++scanPos;
                                } else {
                                    break;
                                }
                            }
                            if (!lowerName.substr(scanPos).starts_with(t.lower)) {
                                adjacentChain = false;
                                break;
                            }
                            scanPos += t.lower.size();
                        }
                    }
                    if (adjacentChain) {
                        baseScore += 80;
                    }
                }
            } else {
                bool recoveredDirect = false;
                if (canBuildJoinedTerm) {
                    const int jScore = matchNameDirectScore(lowerName, origName, joinedPrepared);
                    if (jScore >= 370) {
                        baseScore = jScore;
                        isDirectMatch = true;
                        recoveredDirect = true;
                        matchedViaJoined = true;
                    }
                }

                if (!recoveredDirect && multiWord && allNonPathTerms &&
                    !cfg.matchFullPathByDefault && anyNameBoundaryHit && !parentLower.empty()) {
                    const std::string_view parentOrig = index_.getParentPath(i);
                    bool parentSplitOk = true;
                    int splitScore = 0;
                    for (size_t ti = 0; ti < preparedTerms.size(); ++ti) {
                        if (ti < 16 && termDirectScores[ti] >= 370) {
                            splitScore += termDirectScores[ti];
                        } else {
                            const int pScore = matchNameDirectScore(parentLower, parentOrig, preparedTerms[ti]);
                            if (pScore >= 370) {
                                splitScore += (std::max)(150, pScore / 2);
                            } else {
                                parentSplitOk = false;
                                break;
                            }
                        }
                    }
                    if (parentSplitOk) {
                        baseScore = splitScore;
                        isDirectMatch = true;
                        recoveredDirect = true;
                    }
                }

                if (!recoveredDirect) {
                    if (!allTermsMatched) {
                        continue;
                    }
                    baseScore = termsScore;
                    isDirectMatch = false;
                }
            }

            if (isDirectMatch && isDir && !anyPathTerm &&
                (q.terms.size() == 1 ? (baseScore >= 1000)
                                     : (matchedViaJoined || (adjacentChain && baseScore >= 950)))) {
                if (out.exactFolders.size() < 8) {
                    out.exactFolders.push_back(MatchedFolder{i, baseScore});
                }
            }

            const int finalScore = applyFinalAdjustments(i, baseScore, isDir, isDirectMatch);
            if (isDirectMatch) {
                out.direct.push_back(Candidate{i, finalScore, isDir});
            } else {
                out.weakFallback.push_back(Candidate{i, finalScore, isDir});
            }
        }
    };

    if (useParallel) {
        runParallel(runDirectPass);
    } else {
        runDirectPass(0, 1);
    }

    if (isCancelled()) {
        return response;
    }

    std::vector<Candidate> directCandidates;
    std::vector<Candidate> fuzzyCandidates;
    std::vector<MatchedFolder> exactMatchedFolders;

    size_t totalDirect = 0;
    size_t totalWeak = 0;
    for (const auto& b : buckets) {
        totalDirect += b.direct.size();
        totalWeak += b.weakFallback.size();
    }
    directCandidates.reserve(totalDirect);
    for (auto& b : buckets) {
        directCandidates.insert(directCandidates.end(), b.direct.begin(), b.direct.end());
        for (const auto& mf : b.exactFolders) {
            if (exactMatchedFolders.size() < 8) {
                exactMatchedFolders.push_back(mf);
            }
        }
    }

    // Pass 2 (Fuzzy/Typo Fallback): only if 0 direct matches exist
    if (directCandidates.empty()) {
        fuzzyCandidates.reserve(totalWeak);
        for (const auto& b : buckets) {
            fuzzyCandidates.insert(fuzzyCandidates.end(), b.weakFallback.begin(), b.weakFallback.end());
        }

        if (cfg.fuzzyEnabled && !preparedTerms.empty()) {
            auto runFuzzyPass = [&](size_t workerIdx, size_t totalWorkers) {
                WorkerBuckets& out = buckets[workerIdx];
                const uint32_t chunkSize = (totalEntries + static_cast<uint32_t>(totalWorkers) - 1U) /
                                           static_cast<uint32_t>(totalWorkers);
                const uint32_t beginIdx = static_cast<uint32_t>(workerIdx) * chunkSize;
                const uint32_t endIdx = (std::min)(totalEntries, beginIdx + chunkSize);
                if (beginIdx >= endIdx) {
                    return;
                }

                std::string scratchLowerFullPath;
                std::string scratchOrigFullPath;
                scratchLowerFullPath.reserve(260);
                scratchOrigFullPath.reserve(260);
                FuzzyScratch fuzzyScratch;
                const bool multiWord = (preparedTerms.size() >= 2);

                for (uint32_t i = beginIdx; i < endIdx; ++i) {
                    if ((i & 255U) == 0 && isCancelled()) {
                        return;
                    }

                    const FileEntry& e = entries[i];
                    if (!passesNonTermFilters(index_, e, i, cfg, q, allowedVolume, blockedVolume,
                                              negatedPathNorm, hasExtFilter, hasExcludedExtFilter,
                                              hasExcludedDrive, hasSizeFilter, hasDateFilter,
                                              scratchLowerFullPath)) {
                        continue;
                    }

                    const bool isDir = e.isDir();
                    const std::string_view lowerName = index_.getLowerName(i);
                    const std::string_view origName = index_.getName(i);
                    const std::string_view parentLower = index_.getParentLowerPath(i);

                    bool builtLowerFull = false;
                    auto ensureLowerFull = [&]() -> const std::string& {
                        if (!builtLowerFull) {
                            joinInto(scratchLowerFullPath, parentLower, lowerName);
                            builtLowerFull = true;
                        }
                        return scratchLowerFullPath;
                    };
                    bool builtOrigFull = false;
                    auto ensureOrigFull = [&]() -> const std::string& {
                        if (!builtOrigFull) {
                            joinInto(scratchOrigFullPath, index_.getParentPath(i), origName);
                            builtOrigFull = true;
                        }
                        return scratchOrigFullPath;
                    };

                    bool allMatched = true;
                    bool usedFuzzy = false;
                    int termsScore = 0;

                    for (size_t ti = 0; ti < preparedTerms.size(); ++ti) {
                        const auto& pt = preparedTerms[ti];
                        const auto& term = *pt.term;
                        int score = 0;

                        if (term.isPathQuery) {
                            const std::string& fullLow = ensureLowerFull();
                            const std::string& fullOrig = ensureOrigFull();
                            score = matchNameDirectScore(fullLow, fullOrig, pt);
                            if (score == 0 && shouldMatchPathWildcardWithLeadingSubdirScore(fullLow, term)) {
                                score = 300;
                            }
                            if (score == 0) {
                                score = matchNameFuzzyScore(fullLow, fullOrig, pt, fuzzyScratch);
                                if (score > 0) {
                                    usedFuzzy = true;
                                }
                            }
                        } else if (cfg.matchFullPathByDefault) {
                            score = matchNameDirectScore(lowerName, origName, pt);
                            if (score == 0) {
                                const int fs = matchNameFuzzyScore(lowerName, origName, pt, fuzzyScratch);
                                if (fs > 0) {
                                    score = fs;
                                    usedFuzzy = true;
                                }
                            }
                            if (!(score > 0 && (!multiWord || term.lower.size() > 4 || score >= 370 ||
                                                term.hasWildcard || term.isQuoted))) {
                                const std::string& fullLow = ensureLowerFull();
                                const std::string& fullOrig = ensureOrigFull();
                                int ps = matchNameDirectScore(fullLow, fullOrig, pt);
                                if (ps == 0) {
                                    const int pfs = matchNameFuzzyScore(fullLow, fullOrig, pt, fuzzyScratch);
                                    if (pfs > 0) {
                                        ps = pfs;
                                        usedFuzzy = true;
                                    }
                                }
                                score = (ps > 0) ? (std::max)(25, ps / 2) : 0;
                            }
                        } else {
                            score = matchNameDirectScore(lowerName, origName, pt);
                            if (score == 0) {
                                score = matchNameFuzzyScore(lowerName, origName, pt, fuzzyScratch);
                                if (score > 0) {
                                    usedFuzzy = true;
                                }
                            }
                        }

                        if (score == 0) {
                            allMatched = false;
                            break;
                        }
                        termsScore += score;
                    }

                    if (!allMatched || !usedFuzzy) {
                        continue;
                    }

                    const int finalScore = applyFinalAdjustments(i, termsScore, isDir, false);
                    out.fuzzy.push_back(Candidate{i, finalScore, isDir});
                }
            };

            if (useParallel) {
                runParallel(runFuzzyPass);
            } else {
                runFuzzyPass(0, 1);
            }

            if (isCancelled()) {
                return response;
            }

            size_t totalFuzzy = fuzzyCandidates.size();
            for (const auto& b : buckets) {
                totalFuzzy += b.fuzzy.size();
            }
            fuzzyCandidates.reserve(totalFuzzy);
            for (const auto& b : buckets) {
                fuzzyCandidates.insert(fuzzyCandidates.end(), b.fuzzy.begin(), b.fuzzy.end());
            }
        }
    }

    // Two-tier filter: if we found direct matches, never dilute them with fuzzy/typo fallback noise.
    std::vector<Candidate>& candidates =
        !directCandidates.empty() ? directCandidates : fuzzyCandidates;

    // Single pass to include direct children of exact matched folders
    if (!exactMatchedFolders.empty() && !q.terms.empty() && !anyPathTerm &&
        candidates.size() < 60 && q.extensions.empty()) {
        std::vector<uint32_t> existingIds;
        existingIds.reserve(candidates.size());
        for (const auto& c : candidates) {
            existingIds.push_back(c.id);
        }
        std::sort(existingIds.begin(), existingIds.end());

        auto hasId = [&](uint32_t id) {
            return std::binary_search(existingIds.begin(), existingIds.end(), id);
        };

        std::string scratchLowerFullPath;
        scratchLowerFullPath.reserve(260);
        std::vector<size_t> addedPerFolder(exactMatchedFolders.size(), 0);
        size_t foldersRemaining = exactMatchedFolders.size();

        for (uint32_t i = 0; i < totalEntries && foldersRemaining > 0; ++i) {
            if ((i & 1023U) == 0 && isCancelled()) {
                return response;
            }
            const FileEntry& e = entries[i];
            if (e.parentId == UINT32_MAX || e.isDeleted()) {
                continue;
            }
            size_t matchedIdx = SIZE_MAX;
            for (size_t fIdx = 0; fIdx < exactMatchedFolders.size(); ++fIdx) {
                if (e.parentId == exactMatchedFolders[fIdx].id) {
                    matchedIdx = fIdx;
                    break;
                }
            }
            if (matchedIdx == SIZE_MAX || addedPerFolder[matchedIdx] >= 40) {
                continue;
            }
            if (hasId(i)) {
                continue;
            }
            if (!passesNonTermFilters(index_, e, i, cfg, q, allowedVolume, blockedVolume,
                                      negatedPathNorm, hasExtFilter, hasExcludedExtFilter,
                                      hasExcludedDrive, hasSizeFilter, hasDateFilter,
                                      scratchLowerFullPath)) {
                continue;
            }
            int childScore = 310 + (e.isDir() ? 25 : 0);
            if (hasFrecencyBoosts) {
                childScore += lookupFrecencyBoost(i);
            }
            candidates.push_back(Candidate{i, childScore, e.isDir()});
            ++addedPerFolder[matchedIdx];
            if (addedPerFolder[matchedIdx] >= 40) {
                --foldersRemaining;
            }
        }
    }

    response.totalMatches = candidates.size();
    const size_t keepCount =
        (std::min)(candidates.size(), static_cast<size_t>(effectiveLimit));

    auto cmpCandidates = [&](const Candidate& a, const Candidate& b) -> bool {
        if (req.sortBy == SortField::Relevance) {
            if (a.score != b.score) {
                return a.score > b.score;
            }
            if (cfg.foldersFirst && a.isDir != b.isDir) {
                return a.isDir && !b.isDir;
            }
            const std::string_view na = index_.getLowerName(a.id);
            const std::string_view nb = index_.getLowerName(b.id);
            if (na.size() != nb.size()) {
                return na.size() < nb.size();
            }
            if (na != nb) {
                return na < nb;
            }
            return a.id < b.id;
        }

        if (cfg.foldersFirst && a.isDir != b.isDir) {
            return a.isDir && !b.isDir;
        }

        const FileEntry& ea = entries[a.id];
        const FileEntry& eb = entries[b.id];

        switch (req.sortBy) {
        case SortField::Name: {
            const std::string_view na = index_.getLowerName(a.id);
            const std::string_view nb = index_.getLowerName(b.id);
            if (na != nb) {
                return req.sortAsc ? (na < nb) : (na > nb);
            }
            break;
        }
        case SortField::Path: {
            const std::string_view pa = index_.getParentLowerPath(a.id);
            const std::string_view pb = index_.getParentLowerPath(b.id);
            if (pa != pb) {
                return req.sortAsc ? (pa < pb) : (pa > pb);
            }
            const std::string_view na = index_.getLowerName(a.id);
            const std::string_view nb = index_.getLowerName(b.id);
            if (na != nb) {
                return req.sortAsc ? (na < nb) : (na > nb);
            }
            break;
        }
        case SortField::Size: {
            const bool va = !a.isDir && ea.fileSize >= 0;
            const bool vb = !b.isDir && eb.fileSize >= 0;
            if (va != vb) {
                return va && !vb;
            }
            if (va && ea.fileSize != eb.fileSize) {
                return req.sortAsc ? (ea.fileSize < eb.fileSize) : (ea.fileSize > eb.fileSize);
            }
            break;
        }
        case SortField::Modified: {
            const bool va = ea.lastWriteTime > 0;
            const bool vb = eb.lastWriteTime > 0;
            if (va != vb) {
                return va && !vb;
            }
            if (va && ea.lastWriteTime != eb.lastWriteTime) {
                return req.sortAsc ? (ea.lastWriteTime < eb.lastWriteTime)
                                   : (ea.lastWriteTime > eb.lastWriteTime);
            }
            break;
        }
        case SortField::Type: {
            if (a.isDir != b.isDir) {
                return req.sortAsc ? (a.isDir && !b.isDir) : (!a.isDir && b.isDir);
            }
            const std::string_view exa = index_.getLowerExt(a.id);
            const std::string_view exb = index_.getLowerExt(b.id);
            if (exa != exb) {
                return req.sortAsc ? (exa < exb) : (exa > exb);
            }
            break;
        }
        case SortField::Relevance:
            break;
        }

        if (a.score != b.score) {
            return a.score > b.score;
        }
        const std::string_view na = index_.getLowerName(a.id);
        const std::string_view nb = index_.getLowerName(b.id);
        if (na != nb) {
            return na < nb;
        }
        return a.id < b.id;
    };

    if (keepCount > 0) {
        if (keepCount < candidates.size()) {
            auto nth = candidates.begin() + static_cast<std::ptrdiff_t>(keepCount);
            std::nth_element(candidates.begin(), nth, candidates.end(), cmpCandidates);
            std::sort(candidates.begin(), nth, cmpCandidates);
        } else {
            std::sort(candidates.begin(), candidates.end(), cmpCandidates);
        }
    }

    if (isCancelled()) {
        response.hits.clear();
        response.totalMatches = 0;
        return response;
    }

    std::string scratchLowerFullPath;
    scratchLowerFullPath.reserve(260);

    response.hits.reserve(keepCount);
    for (size_t k = 0; k < keepCount; ++k) {
        const Candidate& c = candidates[k];
        const FileEntry& e = entries[c.id];

        SearchHit hit;
        hit.id = e.id;
        hit.name = std::string(index_.getName(c.id));
        hit.parentPath = std::string(index_.getParentPath(c.id));
        hit.fullPath = index_.getFullPath(c.id);
        hit.ext = std::string(index_.getLowerExt(c.id));
        hit.isDir = c.isDir;
        hit.isHidden = e.isHidden();
        hit.hasMeta = e.hasMeta();
        hit.size = e.fileSize;
        hit.modified = e.lastWriteTime;
        hit.score = c.score;

        if (!q.terms.empty()) {
            const std::string_view lowerName = index_.getLowerName(c.id);
            const std::string_view origName = hit.name;

            for (const auto& term : q.terms) {
                if (!term.isPathQuery) {
                    MatchResult mr = matchName(lowerName, origName, term, cfg.fuzzyEnabled);
                    if (mr.matched) {
                        hit.spans.insert(hit.spans.end(), mr.spans.begin(), mr.spans.end());
                    }
                } else {
                    const std::string& fullOrig = hit.fullPath;
                    joinInto(scratchLowerFullPath, index_.getParentLowerPath(c.id), lowerName);
                    MatchResult mr = matchName(scratchLowerFullPath, fullOrig, term, cfg.fuzzyEnabled);
                    if (mr.matched && !mr.spans.empty()) {
                        size_t prefixUtf16 = countUtf16Units(hit.parentPath);
                        if (!hit.parentPath.empty() && hit.parentPath.back() != '\\') {
                            prefixUtf16 += 1;
                        }
                        const size_t nameUtf16 = countUtf16Units(origName);
                        const size_t nameEndUtf16 = prefixUtf16 + nameUtf16;
                        for (const auto& sp : mr.spans) {
                            const size_t spStart = sp.start;
                            const size_t spEnd = static_cast<size_t>(sp.start) + sp.len;
                            const size_t clipStart = (std::max)(spStart, prefixUtf16);
                            const size_t clipEnd = (std::min)(spEnd, nameEndUtf16);
                            if (clipEnd > clipStart) {
                                hit.spans.push_back(MatchSpan{
                                    static_cast<uint16_t>(clipStart - prefixUtf16),
                                    static_cast<uint16_t>(clipEnd - clipStart)
                                });
                            }
                        }
                    }
                }
            }
            if (hit.spans.empty() && canBuildJoinedTerm) {
                MatchResult jm = matchName(lowerName, origName, joinedTerm, false);
                if (jm.matched && !jm.spans.empty()) {
                    hit.spans = std::move(jm.spans);
                }
            }
            coalesceSpans(hit.spans);
        }

        response.hits.push_back(std::move(hit));
    }

    const auto tEnd = std::chrono::steady_clock::now();
    response.elapsedMs =
        std::chrono::duration<double, std::milli>(tEnd - tStart).count();
    return response;
}

}  // namespace searcher
