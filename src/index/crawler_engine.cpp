#include "index/crawler_engine.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace searcher {

namespace {

constexpr uint32_t kMaxCrawlDepth = 128;

struct CrawlTask {
    uint32_t parentDirId = UINT32_MAX;
    std::wstring dirWidePath;
    std::string dirLowerUtf8;
    uint32_t depth = 0;
};

struct DiscoveredChild {
    std::string nameUtf8;
    std::string lowerNameUtf8;
    std::wstring widePath;
    std::string lowerPath;
    uint8_t flags = 0;
    uint64_t fileRefNum = 0;
    int64_t fileSize = -1;
    uint64_t lastWriteTime = 0;
    bool isDir = false;
};

uint64_t queryChildFrn(const std::wstring& widePath) {
    const std::wstring lp = toLongPath(widePath);
    HANDLE h = CreateFileW(
        lp.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr
    );
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(h, &info);
    CloseHandle(h);
    if (!ok) {
        return 0;
    }
    return (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
}

bool isSkippedReparsePoint(const WIN32_FIND_DATAW& fd) {
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        return false;
    }
    // CRITICAL: Only skip mount points (junctions) and symlinks;
    // do NOT skip OneDrive cloud reparse tags (IO_REPARSE_TAG_CLOUD*).
    return fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT ||
           fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
}

std::wstring buildSearchPattern(std::wstring_view dirPath) {
    std::wstring longDir = toLongPath(dirPath);
    if (!longDir.empty() && longDir.back() != L'\\') {
        longDir.push_back(L'\\');
    }
    longDir.push_back(L'*');
    return longDir;
}

std::wstring joinWide(std::wstring_view dirPath, std::wstring_view name) {
    std::wstring out(dirPath);
    if (!out.empty() && out.back() != L'\\') {
        out.push_back(L'\\');
    }
    out.append(name);
    return out;
}

std::string joinLowerUtf8(std::string_view dirLower, std::string_view nameLower) {
    std::string out;
    if (!dirLower.empty() && dirLower.back() == '\\') {
        out.reserve(dirLower.size() + nameLower.size());
        out.append(dirLower);
        out.append(nameLower);
    } else {
        out.reserve(dirLower.size() + 1 + nameLower.size());
        out.append(dirLower);
        out.push_back('\\');
        out.append(nameLower);
    }
    return out;
}

bool runCrawl(
    FileIndex& index,
    uint16_t volumeIdx,
    uint32_t startParentDirId,
    const std::wstring& startDirWidePath,
    const ExclusionFilter& filter,
    std::atomic<bool>& cancelFlag,
    std::function<void(size_t)> progressCb,
    unsigned int threadCount,
    HANDLE stopEvent = nullptr,
    bool deduplicateExisting = false,
    bool populateFrn = false
) {
    auto isCancelled = [&]() -> bool {
        return cancelFlag.load(std::memory_order_relaxed) ||
               (stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0);
    };
    std::wstring normStartWide = startDirWidePath;
    for (wchar_t& ch : normStartWide) {
        if (ch == L'/') ch = L'\\';
    }
    while (normStartWide.size() > 3 && normStartWide.back() == L'\\') {
        normStartWide.pop_back();
    }
    std::string startLowerUtf8 = toLowerUtf8(wideToUtf8(normStartWide));

    std::mutex qMutex;
    std::condition_variable qCv;
    std::deque<CrawlTask> queue;
    size_t activeWorkers = 0;
    bool done = false;
    std::atomic<size_t> totalDiscovered{0};
    std::atomic<size_t> lastReported{0};

    queue.push_back({ startParentDirId, std::move(normStartWide), std::move(startLowerUtf8), 0 });

    const unsigned int numThreads = std::max(1u, threadCount);

    auto workerFn = [&]() {
        if (numThreads > 1u) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        }
        std::vector<DiscoveredChild> batch;
        batch.reserve(128);

        for (;;) {
            CrawlTask task;
            {
                std::unique_lock lk(qMutex);
                qCv.wait(lk, [&]() {
                    return done || isCancelled() || !queue.empty();
                });

                if (isCancelled()) {
                    done = true;
                    qCv.notify_all();
                    return;
                }
                if (queue.empty() && done) {
                    return;
                }
                task = std::move(queue.front());
                queue.pop_front();
                ++activeWorkers;
            }

            batch.clear();
            const std::wstring pattern = buildSearchPattern(task.dirWidePath);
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
                    if (isCancelled()) {
                        break;
                    }
                    if (fd.cFileName[0] == L'.' &&
                        (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                        continue;
                    }
                    if (isSkippedReparsePoint(fd)) {
                        continue;
                    }

                    const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    std::string nameUtf8 = wideToUtf8(fd.cFileName);
                    std::string lowerName = toLowerUtf8(nameUtf8);

                    if (isDir && filter.isExcludedDirName(lowerName)) {
                        continue;
                    }

                    std::string childLower = joinLowerUtf8(task.dirLowerUtf8, lowerName);
                    if (filter.isExcludedPath(childLower)) {
                        continue;
                    }

                    uint8_t flags = EntryFlags::HasMeta;
                    if (isDir) flags |= EntryFlags::IsDir;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) flags |= EntryFlags::IsHidden;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) flags |= EntryFlags::IsSystem;

                    const int64_t size = isDir
                        ? -1
                        : static_cast<int64_t>(
                            (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
                    const uint64_t mtime =
                        (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                        fd.ftLastWriteTime.dwLowDateTime;

                    const bool needSubDir = isDir && task.depth + 1 < kMaxCrawlDepth;
                    std::wstring childWide;
                    if (populateFrn || needSubDir) {
                        childWide = joinWide(task.dirWidePath, fd.cFileName);
                    }

                    DiscoveredChild child;
                    child.nameUtf8 = std::move(nameUtf8);
                    child.lowerNameUtf8 = std::move(lowerName);
                    if (populateFrn) {
                        child.fileRefNum = queryChildFrn(childWide);
                    }
                    if (needSubDir) {
                        child.widePath = std::move(childWide);
                        child.lowerPath = std::move(childLower);
                    } else if (deduplicateExisting) {
                        child.lowerPath = std::move(childLower);
                    }
                    child.flags = flags;
                    child.fileSize = size;
                    child.lastWriteTime = mtime;
                    child.isDir = isDir;
                    batch.push_back(std::move(child));
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }

            std::vector<CrawlTask> subTasks;
            if (!batch.empty() && !isCancelled()) {
                if (batch.size() > 1) {
                    std::sort(batch.begin(), batch.end(), [](const DiscoveredChild& a, const DiscoveredChild& b) {
                        return a.lowerNameUtf8 < b.lowerNameUtf8;
                    });
                }
                std::unique_lock idxLock(index.mutex);
                for (auto& c : batch) {
                    uint32_t entryId = UINT32_MAX;
                    bool inserted = false;
                    if (deduplicateExisting) {
                        if (auto existing = index.findByPathLower(c.lowerPath); existing.has_value()) {
                            entryId = *existing;
                        }
                    }
                    if (entryId == UINT32_MAX) {
                        entryId = index.addEntry(
                            task.parentDirId,
                            volumeIdx,
                            c.nameUtf8,
                            c.flags,
                            c.fileRefNum,
                            c.fileSize,
                            c.lastWriteTime
                        );
                        inserted = true;
                    }
                    if (c.isDir && !c.widePath.empty()) {
                        if (inserted || (entryId < index.entries().size() && index.entries()[entryId].isDir())) {
                            subTasks.push_back({ entryId, std::move(c.widePath), std::move(c.lowerPath), task.depth + 1 });
                        }
                    }
                }
                const size_t total = totalDiscovered.fetch_add(batch.size(), std::memory_order_relaxed) + batch.size();
                if (progressCb) {
                    size_t prev = lastReported.load(std::memory_order_relaxed);
                    if (total - prev >= 5000 && lastReported.compare_exchange_strong(prev, total)) {
                        idxLock.unlock();
                        progressCb(total);
                    }
                }
            }

            {
                std::lock_guard lk(qMutex);
                for (auto& st : subTasks) {
                    queue.push_back(std::move(st));
                }
                --activeWorkers;
                if (queue.empty() && activeWorkers == 0) {
                    done = true;
                }
            }
            qCv.notify_all();
        }
    };

    if (numThreads == 1u) {
        workerFn();
    } else {
        std::vector<std::thread> workers;
        workers.reserve(numThreads);
        for (unsigned int i = 0; i < numThreads; ++i) {
            workers.emplace_back(workerFn);
        }
        for (auto& t : workers) {
            if (t.joinable()) t.join();
        }
    }

    return !isCancelled();
}

} // namespace

bool CrawlerEngine::crawlVolume(
    FileIndex& index,
    uint16_t volumeIdx,
    const std::wstring& rootWidePath,
    const ExclusionFilter& filter,
    std::atomic<bool>& cancelFlag,
    std::function<void(size_t discoveredCount)> progressCb
) {
    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int threads = (hw <= 2u) ? 1u : std::clamp(hw / 2u, 2u, 4u);
    return runCrawl(
        index,
        volumeIdx,
        UINT32_MAX,
        rootWidePath,
        filter,
        cancelFlag,
        std::move(progressCb),
        threads
    );
}

bool CrawlerEngine::crawlSubtree(
    FileIndex& index,
    uint16_t volumeIdx,
    uint32_t parentDirId,
    const std::wstring& dirWidePath,
    const ExclusionFilter& filter,
    std::atomic<bool>& cancelFlag,
    HANDLE stopEvent,
    bool populateFrn
) {
    return runCrawl(
        index,
        volumeIdx,
        parentDirId,
        dirWidePath,
        filter,
        cancelFlag,
        nullptr,
        1u,
        stopEvent,
        true,
        populateFrn
    );
}

} // namespace searcher
